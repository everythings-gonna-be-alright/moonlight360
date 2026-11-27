#include "stream/audio.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include <opus_multistream.h>

#include "xsdk/audio.h"
#include "xsdk/thread.h"

enum {
    MAX_CHANNELS = 6,
    MAX_FRAME_SAMPLES = 960,          /* 20 ms at 48 kHz, the largest Opus frame Moonlight sends */
    QUEUE_SAMPLES = 48000,            /* 1 s of samples per channel: AirPlay's sound delay holds up to 300 ms */
    MIN_PREBUFFER = 48000 * 15 / 1000,/* never start playing with less than 15 ms queued */
    FRAMES_AHEAD = 6,                 /* 32 ms queued in the kernel's driver */
    FEEDER_HW_THREAD = 1,
};

/* Moonlight's channel order (FL, FR, C, LFE, BL, BR) to xsdk's (same for these six). */
static OpusMSDecoder *decoder;
static int channels;
static float decode_buffer[MAX_FRAME_SAMPLES * MAX_CHANNELS];

/* Single-producer (audio decode thread), single-consumer (feeder) ring of interleaved samples. */
static float queue[QUEUE_SAMPLES * MAX_CHANNELS];
static atomic_uint queue_read, queue_write;   /* in sample frames, wrapping at QUEUE_SAMPLES */
static pthread_t feeder;
static atomic_bool running;
static AudioStats stats;
/* A small jitter buffer: playback starts once two packets' worth is queued, and after running dry it waits for
 * that much again instead of playing each packet the moment it lands. With 20 ms packets (needed on the console's
 * Wi-Fi) sound arrives in 20 ms lumps, and playing straight from the queue ran dry between them. */
static unsigned prebuffer;   /* samples */
static bool primed;
static bool output_enabled = true;
static bool output_open;

void audio_set_output_enabled(bool enabled)
{
    output_enabled = enabled;
}

static unsigned queued(void)
{
    return (atomic_load(&queue_write) + QUEUE_SAMPLES - atomic_load(&queue_read)) % QUEUE_SAMPLES;
}

static void *feed(void *arg)
{
    (void)arg;
    xsdk_thread_move(FEEDER_HW_THREAD);
    while (atomic_load(&running)) {
        float *out;
        NTSTATUS st = xsdk_audio_next_frame(100, &out);
        if (st == STATUS_INVALID_HANDLE)
            break;
        if (!NT_SUCCESS(st))
            continue;
        unsigned have = queued();
        if (have > prebuffer * 3) {   /* drift or a burst: drop the backlog, keep latency low */
            atomic_store(&queue_read, (atomic_load(&queue_write) + QUEUE_SAMPLES - prebuffer) % QUEUE_SAMPLES);
            have = queued();
        }
        if (!primed && have >= prebuffer)
            primed = true;
        if (primed && have < XSDK_AUDIO_FRAME_SAMPLES) {
            primed = false;           /* ran dry: a gap you'd hear; refill before playing again */
            stats.silent_frames++;
        }
        unsigned read = atomic_load(&queue_read);
        unsigned used = primed ? XSDK_AUDIO_FRAME_SAMPLES : 0;
        for (unsigned s = 0; s < XSDK_AUDIO_FRAME_SAMPLES; s++) {
            const float *in = s < used ? &queue[((read + s) % QUEUE_SAMPLES) * MAX_CHANNELS] : NULL;
            for (int c = 0; c < XSDK_AUDIO_CHANNELS; c++)
                out[c * XSDK_AUDIO_FRAME_SAMPLES + s] = (in && c < channels) ? in[c] : 0.0f;
        }
        atomic_store(&queue_read, (read + used) % QUEUE_SAMPLES);
        xsdk_audio_queue_frame();
    }
    return NULL;
}

/* The queue emptied, the jitter buffer set (in samples at 48 kHz), and the console's output and its feeder opened. */
static int open_output(int channel_count, unsigned prebuffer_samples)
{
    channels = channel_count > MAX_CHANNELS ? MAX_CHANNELS : channel_count;
    atomic_store(&queue_read, 0);
    atomic_store(&queue_write, 0);
    memset(&stats, 0, sizeof stats);
    output_open = false;
    primed = false;
    prebuffer = prebuffer_samples;
    if (prebuffer < MIN_PREBUFFER)
        prebuffer = MIN_PREBUFFER;
    if (prebuffer > QUEUE_SAMPLES * 3 / 10)
        prebuffer = QUEUE_SAMPLES * 3 / 10;   /* 300 ms; the feeder drops what's past three times it */
    if (!output_enabled)
        return 0;
    NTSTATUS st = xsdk_audio_open(FRAMES_AHEAD);
    if (!NT_SUCCESS(st)) {
        printf("[E] audio: xsdk_audio_open: 0x%08X\n", (unsigned)st);
        return -1;
    }
    atomic_store(&running, true);
    if (pthread_create(&feeder, NULL, feed, NULL) != 0) {
        xsdk_audio_close();
        return -1;
    }
    output_open = true;
    return 0;
}

static void close_output(void)
{
    atomic_store(&running, false);
    if (output_open) {
        xsdk_audio_close();
        pthread_join(feeder, NULL);
        output_open = false;
    }
}

static int init(int audio_configuration, const POPUS_MULTISTREAM_CONFIGURATION opus, void *context, int flags)
{
    int err;
    decoder = opus_multistream_decoder_create(opus->sampleRate, opus->channelCount, opus->streams,
                                              opus->coupledStreams, opus->mapping, &err);
    if (!decoder) {
        printf("[E] audio: opus decoder: %d\n", err);
        return -1;
    }
    if (open_output(opus->channelCount, (unsigned)opus->samplesPerFrame * 2) != 0) {
        opus_multistream_decoder_destroy(decoder);
        decoder = NULL;
        return -1;
    }
    if (!output_enabled)
        printf("[I] audio: %d channels, %d Hz; OUTPUT OFF (test): decoded, never played\n", opus->channelCount,
               opus->sampleRate);
    else
        printf("[I] audio: %d channels, %d Hz, %d-sample packets, %u ms jitter buffer\n", opus->channelCount,
               opus->sampleRate, opus->samplesPerFrame, prebuffer * 1000 / 48000);
    return 0;
}

static void cleanup(void)
{
    close_output();
    if (decoder)
        opus_multistream_decoder_destroy(decoder);
    decoder = NULL;
}

/* ---- PCM from elsewhere (AirPlay): resampled to 48 kHz, as the console plays ---- */

static struct {
    double step;          /* input samples per output sample */
    double phase;         /* where the next output sample falls, past prev */
    float prev[MAX_CHANNELS];
    int rate;
    float volume;
} pcm;

int audio_pcm_open(int channel_count, int prebuffer_ms)
{
    memset(&pcm, 0, sizeof pcm);
    pcm.volume = 1.0f;
    if (open_output(channel_count, (unsigned)(48 * prebuffer_ms)) != 0)
        return -1;
    printf("[I] audio: PCM, %d channels, %u ms jitter buffer\n", channels, prebuffer * 1000 / 48000);
    return 0;
}

void audio_pcm_close(void)
{
    close_output();
}

void audio_pcm_set_volume(float volume)
{
    pcm.volume = volume < 0.0f ? 0.0f : volume > 1.0f ? 1.0f : volume;
}

/* Linear interpolation between neighbouring input samples: enough for 44.1 to 48 kHz. */
void audio_pcm_push(const float *in, int frames, int rate)
{
    if (!output_open || frames <= 0 || rate <= 0)
        return;
    if (rate != pcm.rate) {
        pcm.rate = rate;
        pcm.step = (double)rate / 48000.0;
        pcm.phase = 0.0;
    }
    unsigned write = atomic_load(&queue_write);
    /* Output samples fall at prev + phase; prev is the input sample before this call's first one (index -1). */
    while (pcm.phase < (double)frames - 1.0 + 1.0) {
        const int i = (int)pcm.phase;          /* 0: between prev and in[0]; k: between in[k-1] and in[k] */
        const float t = (float)(pcm.phase - i);
        if (i >= frames)
            break;
        if (queued() >= QUEUE_SAMPLES - 1) {
            stats.overflows++;
            break;
        }
        float *out = &queue[write * MAX_CHANNELS];
        for (int c = 0; c < channels; c++) {
            const float a = i == 0 ? pcm.prev[c] : in[(i - 1) * channels + c];
            const float b = in[i * channels + c];
            out[c] = (a + (b - a) * t) * pcm.volume;
        }
        write = (write + 1) % QUEUE_SAMPLES;
        atomic_store(&queue_write, write);
        pcm.phase += pcm.step;
    }
    pcm.phase -= (double)frames;
    if (pcm.phase < 0.0)
        pcm.phase = 0.0;
    for (int c = 0; c < channels; c++)
        pcm.prev[c] = in[(frames - 1) * channels + c];
}

static void decode_and_play(char *data, int length)
{
    int samples = opus_multistream_decode_float(decoder, (const unsigned char *)data, length, decode_buffer,
                                                MAX_FRAME_SAMPLES, 0);
    if (samples <= 0 || !output_open)
        return;
    unsigned write = atomic_load(&queue_write);
    for (int s = 0; s < samples; s++) {
        if (queued() >= QUEUE_SAMPLES - 1) {
            stats.overflows += samples - s;
            break;
        }
        memcpy(&queue[write * MAX_CHANNELS], &decode_buffer[s * channels], channels * sizeof(float));
        write = (write + 1) % QUEUE_SAMPLES;
        atomic_store(&queue_write, write);
    }
}

void audio_get_stats(AudioStats *out)
{
    *out = stats;
}

AUDIO_RENDERER_CALLBACKS audio_callbacks = {
    .init = init,
    .cleanup = cleanup,
    .decodeAndPlaySample = decode_and_play,
    .capabilities = CAPABILITY_DIRECT_SUBMIT,
};
