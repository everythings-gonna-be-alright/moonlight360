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

/* Two sources share the console's one output, mixed by the feeder: the game's sound (Moonlight's Opus) and a
 * phone's (AirPlay: mirroring's sound, or music, which may go on during a game). Each has its own queue, a
 * single-producer (its decode thread), single-consumer (the feeder) ring of interleaved samples, and its own jitter
 * buffer: playback starts once prebuffer samples are queued, and after running dry it waits for that much again
 * instead of playing each packet the moment it lands. With 20 ms packets (needed on the console's Wi-Fi) Moonlight's
 * sound arrives in 20 ms lumps, and playing straight from the queue ran dry between them. */
typedef struct {
    float samples[QUEUE_SAMPLES * MAX_CHANNELS];
    atomic_uint read, write;   /* in sample frames, wrapping at QUEUE_SAMPLES */
    atomic_bool on;            /* its source is open: the feeder plays it */
    int channels;
    unsigned prebuffer;        /* samples */
    bool primed;               /* the feeder's */
} Queue;

static Queue game, phone;
static pthread_mutex_t output_lock = PTHREAD_MUTEX_INITIALIZER;   /* opening and closing, from either source */

/* Moonlight's channel order (FL, FR, C, LFE, BL, BR) to xsdk's (same for these six). */
static OpusMSDecoder *decoder;
static float decode_buffer[MAX_FRAME_SAMPLES * MAX_CHANNELS];

static pthread_t feeder;
static atomic_bool running;
static AudioStats stats;
static bool output_enabled = true;
static bool output_open;

void audio_set_output_enabled(bool enabled)
{
    output_enabled = enabled;
}

static unsigned queued(const Queue *q)
{
    return (atomic_load(&q->write) + QUEUE_SAMPLES - atomic_load(&q->read)) % QUEUE_SAMPLES;
}

/* Adds q's next output frame to out (silence where it has none); true if it ran dry. */
static bool mix(Queue *q, float *out)
{
    if (!atomic_load(&q->on))
        return false;
    unsigned have = queued(q);
    if (have > q->prebuffer * 3) {   /* drift or a burst: drop the backlog, keep latency low */
        atomic_store(&q->read, (atomic_load(&q->write) + QUEUE_SAMPLES - q->prebuffer) % QUEUE_SAMPLES);
        have = queued(q);
    }
    if (!q->primed && have >= q->prebuffer)
        q->primed = true;
    bool dry = false;
    if (q->primed && have < XSDK_AUDIO_FRAME_SAMPLES) {
        q->primed = false;           /* ran dry: a gap you'd hear; refill before playing again */
        dry = true;
    }
    if (!q->primed)
        return dry;
    const unsigned read = atomic_load(&q->read);
    /* The phone's stereo plays on the front pair, as a 2-channel source does. */
    for (unsigned s = 0; s < XSDK_AUDIO_FRAME_SAMPLES; s++) {
        const float *in = &q->samples[((read + s) % QUEUE_SAMPLES) * MAX_CHANNELS];
        for (int c = 0; c < q->channels && c < XSDK_AUDIO_CHANNELS; c++)
            out[c * XSDK_AUDIO_FRAME_SAMPLES + s] += in[c];
    }
    atomic_store(&q->read, (read + XSDK_AUDIO_FRAME_SAMPLES) % QUEUE_SAMPLES);
    return false;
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
        memset(out, 0, sizeof(float) * XSDK_AUDIO_CHANNELS * XSDK_AUDIO_FRAME_SAMPLES);
        if (mix(&game, out))
            stats.silent_frames++;
        mix(&phone, out);
        xsdk_audio_queue_frame();
    }
    return NULL;
}

/* q emptied, its jitter buffer set (in samples at 48 kHz), and the console's output and its feeder opened if the
 * other source hasn't opened them. */
static int source_open(Queue *q, int channel_count, unsigned prebuffer_samples)
{
    pthread_mutex_lock(&output_lock);
    atomic_store(&q->on, false);
    q->channels = channel_count > MAX_CHANNELS ? MAX_CHANNELS : channel_count;
    atomic_store(&q->read, 0);
    atomic_store(&q->write, 0);
    q->primed = false;
    q->prebuffer = prebuffer_samples;
    if (q->prebuffer < MIN_PREBUFFER)
        q->prebuffer = MIN_PREBUFFER;
    if (q->prebuffer > QUEUE_SAMPLES * 3 / 10)
        q->prebuffer = QUEUE_SAMPLES * 3 / 10;   /* 300 ms; the feeder drops what's past three times it */
    if (q == &game)
        memset(&stats, 0, sizeof stats);
    if (output_enabled && !output_open) {
        NTSTATUS st = xsdk_audio_open(FRAMES_AHEAD);
        if (!NT_SUCCESS(st)) {
            printf("[E] audio: xsdk_audio_open: 0x%08X\n", (unsigned)st);
            pthread_mutex_unlock(&output_lock);
            return -1;
        }
        atomic_store(&running, true);
        if (pthread_create(&feeder, NULL, feed, NULL) != 0) {
            xsdk_audio_close();
            pthread_mutex_unlock(&output_lock);
            return -1;
        }
        output_open = true;
    }
    atomic_store(&q->on, true);
    pthread_mutex_unlock(&output_lock);
    return 0;
}

/* q stops playing; the output closes once neither source uses it. */
static void source_close(Queue *q)
{
    pthread_mutex_lock(&output_lock);
    atomic_store(&q->on, false);
    if (output_open && !atomic_load(&game.on) && !atomic_load(&phone.on)) {
        atomic_store(&running, false);
        xsdk_audio_close();
        pthread_join(feeder, NULL);
        output_open = false;
    }
    pthread_mutex_unlock(&output_lock);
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
    if (source_open(&game, opus->channelCount, (unsigned)opus->samplesPerFrame * 2) != 0) {
        opus_multistream_decoder_destroy(decoder);
        decoder = NULL;
        return -1;
    }
    if (!output_enabled)
        printf("[I] audio: %d channels, %d Hz; OUTPUT OFF (test): decoded, never played\n", opus->channelCount,
               opus->sampleRate);
    else
        printf("[I] audio: %d channels, %d Hz, %d-sample packets, %u ms jitter buffer%s\n", opus->channelCount,
               opus->sampleRate, opus->samplesPerFrame, game.prebuffer * 1000 / 48000,
               atomic_load(&phone.on) ? ", mixed with the phone's" : "");
    return 0;
}

static void cleanup(void)
{
    source_close(&game);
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
    if (source_open(&phone, channel_count, (unsigned)(48 * prebuffer_ms)) != 0)
        return -1;
    printf("[I] audio: PCM, %d channels, %u ms jitter buffer%s\n", phone.channels, phone.prebuffer * 1000 / 48000,
           atomic_load(&game.on) ? ", mixed with the game's" : "");
    return 0;
}

void audio_pcm_close(void)
{
    source_close(&phone);
}

void audio_pcm_set_volume(float volume)
{
    pcm.volume = volume < 0.0f ? 0.0f : volume > 1.0f ? 1.0f : volume;
}

/* Linear interpolation between neighbouring input samples: enough for 44.1 to 48 kHz. */
void audio_pcm_push(const float *in, int frames, int rate)
{
    if (!atomic_load(&phone.on) || !output_open || frames <= 0 || rate <= 0)
        return;
    const int channels = phone.channels;
    if (rate != pcm.rate) {
        pcm.rate = rate;
        pcm.step = (double)rate / 48000.0;
        pcm.phase = 0.0;
    }
    unsigned write = atomic_load(&phone.write);
    /* Output samples fall at prev + phase; prev is the input sample before this call's first one (index -1). */
    while (pcm.phase < (double)frames) {
        const int i = (int)pcm.phase;          /* 0: between prev and in[0]; k: between in[k-1] and in[k] */
        const float t = (float)(pcm.phase - i);
        if (i >= frames)
            break;
        if (queued(&phone) >= QUEUE_SAMPLES - 1)
            break;
        float *out = &phone.samples[write * MAX_CHANNELS];
        for (int c = 0; c < channels; c++) {
            const float a = i == 0 ? pcm.prev[c] : in[(i - 1) * channels + c];
            const float b = in[i * channels + c];
            out[c] = (a + (b - a) * t) * pcm.volume;
        }
        write = (write + 1) % QUEUE_SAMPLES;
        atomic_store(&phone.write, write);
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
    if (samples <= 0 || !output_open || !atomic_load(&game.on))
        return;
    const int channels = game.channels;
    unsigned write = atomic_load(&game.write);
    for (int s = 0; s < samples; s++) {
        if (queued(&game) >= QUEUE_SAMPLES - 1) {
            stats.overflows += samples - s;
            break;
        }
        memcpy(&game.samples[write * MAX_CHANNELS], &decode_buffer[s * channels], channels * sizeof(float));
        write = (write + 1) % QUEUE_SAMPLES;
        atomic_store(&game.write, write);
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
