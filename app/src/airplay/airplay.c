#include "airplay/airplay.h"

#include <arpa/inet.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <Limelight.h>

#include "airplay/airplay_server.h"
#include "airplay/dacp.h"
#include "stream/audio.h"
#include "stream/render.h"
#include "stream/video.h"
#include "xsdk/net.h"

/* Beside the .xex: the receiver's ID (6 bytes) and its Ed25519 key, so a phone that has seen it knows it again. */
#define ID_PATH "airplay.id"
#define KEY_PATH "airplay.key"
/* Sound's jitter buffer: AirPlay's packets come every 10 ms or so, over UDP. The sound delay setting adds to it. */
enum { AUDIO_PREBUFFER_MS = 50 };

/* The screen offered to senders (the settings: 1080p or 720p, 60 or 30 fps); a phone sends its screen inside it, at
 * its own shape. And the sound delay. */
static int offer_width = 1920, offer_height = 1080, offer_fps = 60, audio_delay_ms;

extern uint32_t mdnsd_ipv4_override;   /* patches/uxplay-xenon.patch (mdnsd.c) */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static AirplayView view;

/* ---- video: the sender's thread queues frames, a decode thread of ours feeds video.c ---- */

/* The network and the decoder apart: a frame that takes long to decode no longer holds up the sender's thread, so
 * frames keep being read off the connection as they come and the phone never sees the receiver stall. */
typedef struct Packet {
    struct Packet *next;
    uint64_t pts_us;   /* when the sender meant it shown, on LiGetMicroseconds' clock (before video.c's delay) */
    uint64_t arrived_us;
    unsigned generation;
    int width, height;   /* the sender's screen as last announced (0: not yet) */
    int length;
    uint8_t data[];
} Packet;

static pthread_mutex_t queue_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t queue_cond = PTHREAD_COND_INITIALIZER;

/* At most QUEUE_DEEP frames wait to be decoded. Beyond that the sender's thread waits too and stops reading the
 * connection, and the phone drops frames (its log counts them as SinkODrops). With only 2 waiting, every slow frame
 * did that: 31-38 fps in 1920x884 landscape. With 8, short heavy stretches no longer reach the phone: 40-49 fps
 * (2026-11-29). 16 and 32 only added delay (up to 0.9 and 1.2 s): the decoder, not the queue, sets the pace. */
enum { QUEUE_DEEP = 8, QUEUE_MAX = 2 };
static int queue_asked = QUEUE_DEEP;   /* the depth asked for (TEST: "apqueue=N" in the dev server's arguments) */
static int queue_max = QUEUE_DEEP;     /* this session's: QUEUE_MAX while the delay is too long */
/* The limit on the deeper queue: frames that waited longer than QUEUE_DELAY_LIMIT_US to be decoded, one after
 * another for QUEUE_DELAY_HOLD_US, mean the decoder is slower than the phone and the delay would only grow. The
 * queue then goes back to QUEUE_MAX (the frames waiting drain and the delay comes back down) and tries the deeper
 * one again after QUEUE_RETRY_US. Each time it has to fall back again, the wait doubles, up to QUEUE_RETRY_MAX_US:
 * a heavy scene costs some seconds, a session that is heavy all through a short delay now and then. */
enum {
    QUEUE_DELAY_LIMIT_US = 150000, QUEUE_DELAY_HOLD_US = 2000000,
    QUEUE_RETRY_US = 10000000, QUEUE_RETRY_MAX_US = 80000000
};
static uint64_t queue_late_since_us, queue_retry_at_us, queue_retry_wait_us = QUEUE_RETRY_US;
static uint64_t queue_delay_limit_us = QUEUE_DELAY_LIMIT_US;

/* TEST ("aplimit=600"): the wait that counts as late, in ms (0: QUEUE_DELAY_LIMIT_US). */
void airplay_set_queue_limit(int ms)
{
    queue_delay_limit_us = ms > 0 ? (uint64_t)ms * 1000 : QUEUE_DELAY_LIMIT_US;
}

void airplay_set_queue_max(int frames)
{
    queue_asked = queue_max = frames > 0 ? frames : QUEUE_DEEP;
}

/* DEBUG (dev server's "apdebug=N", ms): network and decoder apart, to tell which one makes the picture uneven.
 * Every packet is read at once and kept (no pushback, up to DEBUG_QUEUE_MAX), decoded only once it has waited N
 * ms, and shown on the phone's clock N + 300 ms late: Wi-Fi hiccups shorter than N can't show. A line a second
 * says what came off the network (frames, rate, the longest gap between two) and how many wait. Smooth: the
 * network was it. Still uneven, with the waiting frames growing: the decoder can't keep up. */
enum { DEBUG_QUEUE_MAX = 5000 };
static int debug_buffer_ms;
static struct {
    uint64_t start_us, last_us, max_gap_us, bytes;
    int frames;
} net_sec;

void airplay_set_debug_buffer(int ms)
{
    debug_buffer_ms = ms;
    video_set_pacing_fixed(ms > 0 ? ms + 300 : 0);
}
static pthread_cond_t queue_space = PTHREAD_COND_INITIALIZER;
static Packet *queue_head, *queue_tail;
static int queue_count, queue_peak;
static unsigned generation;   /* a new one each time the sender's video stops: older packets are dropped */
static bool decode_quit;
static pthread_t decode_thread;
static bool decode_thread_running;

/* The sender's clock to ours: the smallest arrival-minus-sent seen over the last 10 to 20 s (a window, so that the
 * two clocks drifting apart over a long session doesn't carry over). A frame due at its sent time plus this came
 * over the network as fast as any. */
static struct {
    bool have;
    int64_t base, window_min, previous_min;
    uint64_t window_start;
} clock_map;

static pthread_mutex_t video_lock = PTHREAD_MUTEX_INITIALIZER;   /* decoder setup, use and teardown */
static AirplayStats last_stats;   /* under lock */
static uint32_t decoded_at_second;
static bool video_open;
static int open_width, open_height;   /* the screen size the decoder was opened for */
static int frame_number;
/* A line a second while mirroring: what came and how long decoding took, to tell a slow decoder from a slow
 * network or a broken stream. */
static struct {
    uint64_t start_us, bytes, decode_us, max_us, wait_max_us;
    int frames, idr, errors;
} sec;

static void video_close_locked(void)
{
    if (!video_open)
        return;
    video_callbacks.cleanup();
    video_set_frame_threads(false);
    render_set_fit(false);
    video_open = false;
    printf("[I] airplay: video decoder closed after %d frames\n", frame_number);
}

static bool has_idr(const uint8_t *data, int length)
{
    for (int i = 0; i + 3 < length; i++)
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            if ((data[i + 3] & 0x1F) == 5)
                return true;
            i += 2;
        }
    return false;
}

/* The picture size an IDR frame's SPS gives (FFmpeg's H.264 parser), 0 if it can't tell. The phone turning sends
 * a new SPS and IDR frame at the new size, and says so nowhere else: the decode thread reads it here. */
static void idr_size(const uint8_t *data, int length, int *width, int *height)
{
    static AVCodecParserContext *parser;
    static AVCodecContext *parser_ctx;
    *width = *height = 0;
    if (!parser) {
        parser = av_parser_init(AV_CODEC_ID_H264);
        parser_ctx = avcodec_alloc_context3(NULL);
        if (!parser || !parser_ctx)
            return;
        parser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
    }
    uint8_t *out;
    int out_size;
    av_parser_parse2(parser, parser_ctx, &out, &out_size, data, length, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    if (parser->width > 0 && parser->height > 0) {
        *width = parser->width;
        *height = parser->height;
    }
}

static void queue_clear_locked(void)
{
    while (queue_head) {
        Packet *next = queue_head->next;
        free(queue_head);
        queue_head = next;
    }
    queue_tail = NULL;
    queue_count = 0;
    queue_max = queue_asked;   /* mirroring stopped: the next session starts with the deeper queue */
    queue_late_since_us = queue_retry_at_us = 0;
    queue_retry_wait_us = QUEUE_RETRY_US;
    pthread_cond_broadcast(&queue_space);
}

static uint64_t map_time_locked(uint64_t ntp_us, uint64_t arrived_us)
{
    const int64_t delay = (int64_t)(arrived_us - ntp_us);
    if (!clock_map.have || arrived_us - clock_map.window_start >= 10000000) {
        clock_map.previous_min = clock_map.have ? clock_map.window_min : delay;
        clock_map.window_min = delay;
        clock_map.window_start = arrived_us;
        clock_map.have = true;
    }
    if (delay < clock_map.window_min)
        clock_map.window_min = delay;
    clock_map.base = clock_map.window_min < clock_map.previous_min ? clock_map.window_min : clock_map.previous_min;
    return (uint64_t)((int64_t)ntp_us + clock_map.base);
}

/* Music (on_metadata and the rest, below): what's playing, kept for the Now playing screen. */
enum { COVER_MAX_BYTES = 4 << 20, RTP_RATE = 44100, TRACK_PARTS_US = 1500000, PROGRESS_WITH_NAME_US = 400000,
       LATE_PROGRESS_US = 2000000 };
static pthread_mutex_t music_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    char title[128], artist[128], album[128];
    unsigned track;           /* counts title or artist changes: a new track */
    uint8_t *cover;           /* JPEG or PNG bytes, or NULL */
    size_t cover_size;
    unsigned cover_number;    /* counts covers: the drawing thread decodes a new one */
    uint64_t cover_us;        /* when it came */
    uint32_t start, current, end;
    uint64_t progress_us;     /* when start, current and end came */
    bool have_progress;
    uint32_t last_track_start;   /* the previous track's start, at a new name: its late place isn't the new one's */
    uint64_t track_us;           /* when the new name came */
    uint64_t audio_us;        /* the last sound packet: none for a while is a pause */
    int ct;                   /* the sound's type: 8 is mirroring's AAC-ELD, music is ALAC (2) or AAC (4) */
} music;
static atomic_bool video_allowed = true;
static atomic_bool video_refused;

static void on_video(const uint8_t *data, int length, uint64_t ntp_us)
{
    if (!atomic_load(&video_allowed)) {   /* a game is streaming: its decoder and the network are the game's */
        atomic_store(&video_refused, true);
        return;
    }
    Packet *packet = malloc(sizeof *packet + (size_t)length + AV_INPUT_BUFFER_PADDING_SIZE);   /* padded: the parser */
    if (!packet) {
        printf("[E] airplay: no memory for a %d-byte frame\n", length);
        return;
    }
    memcpy(packet->data, data, (size_t)length);
    memset(packet->data + length, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    packet->length = length;
    packet->next = NULL;
    pthread_mutex_lock(&lock);
    packet->width = view.width;
    packet->height = view.height;
    pthread_mutex_unlock(&lock);
    pthread_mutex_lock(&queue_lock);
    const unsigned my_generation = generation;
    while (queue_count >= (debug_buffer_ms > 0 ? DEBUG_QUEUE_MAX : queue_max) && !decode_quit &&
           generation == my_generation) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += 100000000L;
        until.tv_sec += until.tv_nsec / 1000000000L;
        until.tv_nsec %= 1000000000L;
        pthread_cond_timedwait(&queue_space, &queue_lock, &until);
    }
    packet->arrived_us = LiGetMicroseconds();
    if (debug_buffer_ms > 0) {   /* what came off the network, a line a second */
        const uint64_t now = packet->arrived_us;
        if (!net_sec.start_us)
            net_sec.start_us = net_sec.last_us = now;
        if (now - net_sec.last_us > net_sec.max_gap_us)
            net_sec.max_gap_us = now - net_sec.last_us;
        net_sec.last_us = now;
        net_sec.frames++;
        net_sec.bytes += (uint64_t)length;
        if (now - net_sec.start_us >= 1000000) {
            printf("[I] airplay net: %d frames in %.2f s, %llu kbit/s, longest gap %.0f ms; %d waiting to decode\n",
                   net_sec.frames, (now - net_sec.start_us) / 1e6,
                   (unsigned long long)(net_sec.bytes * 8 * 1000 / (now - net_sec.start_us)),
                   net_sec.max_gap_us / 1000.0, queue_count);
            memset(&net_sec, 0, sizeof net_sec);
            net_sec.start_us = net_sec.last_us = now;
        }
    }
    packet->pts_us = map_time_locked(ntp_us, packet->arrived_us);
    packet->generation = generation;
    if (queue_tail)
        queue_tail->next = packet;
    else
        queue_head = packet;
    queue_tail = packet;
    if (++queue_count > queue_peak)
        queue_peak = queue_count;
    pthread_cond_signal(&queue_cond);
    pthread_mutex_unlock(&queue_lock);
}

/* TEST (dev server's "aprecord=N"): N seconds of the phone's landscape stream, exactly as the decoder gets it, saved
 * as airplay_record.log for decbench's airplay mode; devlaunch uploads it with the logs. It starts at a full frame
 * (IDR) in landscape and stops early if the phone turns. */
#define RECORD_PATH "airplay_record.log"
/* Kept in memory and written once at the end: writing as it came stalled the decode thread for up to a second at a
 * time (the console's storage), and the phone, held back, sent a lighter stream than it otherwise would. */
enum { RECORD_MAX_BYTES = 96 << 20 };
static int record_seconds;
static uint8_t *record_data;
static size_t record_bytes;
static bool record_on;
static uint64_t record_end_us;
static int record_frames;
static bool record_done;

/* TEST ("apmodel=AppleTV2,1" in the dev server's arguments): the Apple TV model announced, to see whether a phone
 * sends a lighter stream to an older one (2026-11-29). */
static char test_model[32];

void airplay_set_test_model(const char *model)
{
    snprintf(test_model, sizeof test_model, "%s", model ? model : "");
}

void airplay_set_record(int seconds)
{
    record_seconds = seconds;
    if (!seconds)
        remove(RECORD_PATH);   /* a recording from an earlier run: not uploaded again and again */
}

static void record_stop(const char *why)
{
    if (!record_on)
        return;
    record_on = false;
    record_done = true;
    FILE *f = fopen(RECORD_PATH, "wb");
    const size_t written = f ? fwrite(record_data, 1, record_bytes, f) : 0;
    if (f)
        fclose(f);
    printf("[I] airplay: recorded %d frames, %u bytes, %u written to " RECORD_PATH " (%s)\n", record_frames,
           (unsigned)record_bytes, (unsigned)written, why);
    free(record_data);
    record_data = NULL;
}

static void record_packet(const Packet *packet, bool idr)
{
    if (!record_seconds || record_done)
        return;
    const uint64_t now = LiGetMicroseconds();
    if (!record_on) {
        if (!idr || packet->width < packet->height)
            return;
        record_data = malloc(RECORD_MAX_BYTES);
        if (!record_data) {
            printf("[E] airplay: no memory to record into\n");
            record_done = true;
            return;
        }
        record_on = true;
        record_bytes = 0;
        record_end_us = now + (uint64_t)record_seconds * 1000000;
        record_frames = 0;
        printf("[I] airplay: recording %d s of the %dx%d stream\n", record_seconds, packet->width, packet->height);
    }
    if (record_bytes + (size_t)packet->length > RECORD_MAX_BYTES) {
        record_stop("memory full");
        return;
    }
    memcpy(record_data + record_bytes, packet->data, (size_t)packet->length);
    record_bytes += (size_t)packet->length;
    record_frames++;
    if (now >= record_end_us)
        record_stop("done");
}

static void decode_packet(Packet *packet)
{
    pthread_mutex_lock(&video_lock);
    pthread_mutex_lock(&queue_lock);
    const bool current = packet->generation == generation;
    pthread_mutex_unlock(&queue_lock);
    if (!current) {   /* the sender's video stopped after this was queued */
        pthread_mutex_unlock(&video_lock);
        return;
    }
    /* The phone turned (its new size comes with a new IDR frame): the decoder again, with threads for that size. */
    const bool idr = has_idr(packet->data, packet->length);
    if (idr) {
        int w, h;
        idr_size(packet->data, packet->length, &w, &h);
        if (w) {
            packet->width = w;
            packet->height = h;
        }
    }
    if (video_open && idr && packet->width && (packet->width != open_width || packet->height != open_height)) {
        printf("[I] airplay: the sender's screen is now %dx%d: the decoder again\n", packet->width, packet->height);
        record_stop("the phone turned");
        video_close_locked();
    }
    if (!video_open) {
        const int w = packet->width ? packet->width : offer_width;
        const int h = packet->height ? packet->height : offer_height;
        open_width = packet->width;
        open_height = packet->height;
        video_set_frame_threads(true);
        render_set_fit(true);
        if (video_callbacks.setup(VIDEO_FORMAT_H264, w, h, offer_fps, NULL, 0) != 0) {
            printf("[E] airplay: video decoder setup failed\n");
            video_set_frame_threads(false);
            render_set_fit(false);
            pthread_mutex_unlock(&video_lock);
            return;
        }
        video_open = true;
        frame_number = 0;
        decoded_at_second = 0;
        memset(&sec, 0, sizeof sec);
        pthread_mutex_lock(&lock);
        view.state = AIRPLAY_MIRRORING;
        pthread_mutex_unlock(&lock);
    }
    record_packet(packet, idr);
    LENTRY entry = { .next = NULL, .data = (char *)packet->data, .length = packet->length,
                     .bufferType = BUFFER_TYPE_PICDATA };
    const uint64_t now = LiGetMicroseconds();
    DECODE_UNIT unit = {
        .frameNumber = ++frame_number,
        .frameType = idr ? FRAME_TYPE_IDR : FRAME_TYPE_PFRAME,
        .receiveTimeUs = packet->arrived_us,
        .enqueueTimeUs = now,
        .presentationTimeUs = packet->pts_us,
        .fullLength = packet->length,
        .bufferList = &entry,
    };
    const int result = video_callbacks.submitDecodeUnit(&unit);   /* errors: a sender sends an IDR frame anyway */
    const uint64_t took = LiGetMicroseconds() - now;
    if (!sec.start_us)
        sec.start_us = now;
    sec.frames++;
    sec.idr += unit.frameType == FRAME_TYPE_IDR;
    sec.errors += result != DR_OK;
    sec.bytes += (uint64_t)packet->length;
    sec.decode_us += took;
    if (took > sec.max_us)
        sec.max_us = took;
    if (now - packet->arrived_us > sec.wait_max_us)
        sec.wait_max_us = now - packet->arrived_us;
    if (result != DR_OK)
        printf("[W] airplay: frame %d (%d bytes%s) failed to decode\n", frame_number, packet->length,
               unit.frameType == FRAME_TYPE_IDR ? ", IDR" : "");
    if (now - sec.start_us >= 1000000) {
        VideoStats stats;
        video_get_stats(&stats);
        pthread_mutex_lock(&queue_lock);
        const int peak = queue_peak;
        queue_peak = queue_count;
        pthread_mutex_unlock(&queue_lock);
        const float seconds = (float)(now - sec.start_us) / 1e6f;
        pthread_mutex_lock(&lock);
        last_stats = (AirplayStats){
            .width = open_width, .height = open_height, .threads = video_threads(),
            .received_fps = (float)sec.frames / seconds,
            .decoded_fps = (float)(stats.decoded - decoded_at_second) / seconds,
            .kbit_s = (int)(sec.bytes * 8 / 1000 / (seconds > 0 ? seconds : 1)),
            .submit_avg_ms = (float)sec.decode_us / 1000.0f / (float)sec.frames,
            .submit_max_ms = (float)sec.max_us / 1000.0f,
            .queued_peak = peak, .waited_max_ms = (float)sec.wait_max_us / 1000.0f,
            .delay_ms = stats.pace_delay_ms, .dropped = stats.dropped, .valid = true,
        };
        pthread_mutex_unlock(&lock);
        decoded_at_second = stats.decoded;
        printf("[I] airplay: %d frames (%d IDR) in %.2f s, %llu kbit/s, submit %.1f ms avg %.1f max, queued up to %d "
               "(waited %.0f ms max), shown %.0f ms after sent, %d errors, %u dropped\n",
               sec.frames, sec.idr, (now - sec.start_us) / 1e6,
               (unsigned long long)(sec.bytes * 8 * 1000 / (now - sec.start_us)),
               sec.decode_us / 1000.0 / sec.frames, sec.max_us / 1000.0, peak, sec.wait_max_us / 1000.0,
               stats.pace_delay_ms, sec.errors, (unsigned)stats.dropped);
        memset(&sec, 0, sizeof sec);
    }
    pthread_mutex_unlock(&video_lock);
}

static void *decode_main(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&queue_lock);
    while (!decode_quit) {
        if (!queue_head) {
            pthread_cond_wait(&queue_cond, &queue_lock);
            continue;
        }
        if (debug_buffer_ms > 0) {   /* hold each packet until it has waited debug_buffer_ms */
            const uint64_t ready = queue_head->arrived_us + (uint64_t)debug_buffer_ms * 1000;
            const uint64_t now = LiGetMicroseconds();
            if (now < ready) {
                pthread_mutex_unlock(&queue_lock);
                uint64_t wait = ready - now;
                if (wait > 20000)
                    wait = 20000;
                struct timespec ts = { 0, (long)wait * 1000 };
                nanosleep(&ts, NULL);
                pthread_mutex_lock(&queue_lock);
                continue;
            }
        }
        Packet *packet = queue_head;
        queue_head = packet->next;
        if (!queue_head)
            queue_tail = NULL;
        queue_count--;
        if (queue_asked > QUEUE_MAX && debug_buffer_ms <= 0) {
            const uint64_t now = LiGetMicroseconds();
            if (queue_max == QUEUE_MAX) {
                if (now >= queue_retry_at_us) {
                    printf("[I] airplay: the queue up to %d frames again\n", queue_asked);
                    queue_max = queue_asked;
                    queue_late_since_us = 0;
                }
            } else if (now - packet->arrived_us <= queue_delay_limit_us) {
                queue_late_since_us = 0;
            } else if (!queue_late_since_us) {
                queue_late_since_us = now;
            } else if (now - queue_late_since_us >= QUEUE_DELAY_HOLD_US) {
                printf("[I] airplay: frames waited over %d ms to decode for %d s: the queue back to %d frames for "
                       "%d s\n", (int)(queue_delay_limit_us / 1000), QUEUE_DELAY_HOLD_US / 1000000, QUEUE_MAX,
                       (int)(queue_retry_wait_us / 1000000));
                queue_max = QUEUE_MAX;
                queue_retry_at_us = now + queue_retry_wait_us;
                if (queue_retry_wait_us < QUEUE_RETRY_MAX_US)
                    queue_retry_wait_us *= 2;
            }
        }
        pthread_cond_signal(&queue_space);
        pthread_mutex_unlock(&queue_lock);
        decode_packet(packet);
        free(packet);
        pthread_mutex_lock(&queue_lock);
    }
    pthread_mutex_unlock(&queue_lock);
    return NULL;
}

static void decode_thread_start(void)
{
    if (decode_thread_running)
        return;
    decode_quit = false;
    decode_thread_running = pthread_create(&decode_thread, NULL, decode_main, NULL) == 0;
    if (!decode_thread_running)
        printf("[E] airplay: the decode thread didn't start\n");
}

static void decode_thread_stop(void)
{
    if (!decode_thread_running)
        return;
    pthread_mutex_lock(&queue_lock);
    decode_quit = true;
    queue_clear_locked();
    pthread_cond_signal(&queue_cond);
    pthread_mutex_unlock(&queue_lock);
    pthread_join(decode_thread, NULL);
    decode_thread_running = false;
}

static void on_video_size(int width, int height)
{
    printf("[I] airplay: the sender's screen comes at %dx%d\n", width, height);
    pthread_mutex_lock(&lock);
    view.width = width;
    view.height = height;
    pthread_mutex_unlock(&lock);
}

static void on_video_stopped(void)
{
    pthread_mutex_lock(&queue_lock);   /* what's queued is of the stopped video: dropped, and anything in flight */
    generation++;
    queue_clear_locked();
    clock_map.have = false;
    pthread_mutex_unlock(&queue_lock);
    pthread_mutex_lock(&video_lock);
    video_close_locked();
    record_stop("mirroring ended");
    pthread_mutex_unlock(&video_lock);
    pthread_mutex_lock(&lock);
    if (view.state == AIRPLAY_MIRRORING)
        view.state = AIRPLAY_CONNECTED;
    pthread_mutex_unlock(&lock);
}

/* ---- audio: AAC-ELD (mirroring), AAC-LC or ALAC, decoded to float and resampled by audio.c ---- */

static pthread_mutex_t audio_lock = PTHREAD_MUTEX_INITIALIZER;
static AVCodecContext *audio_ctx;
static AVPacket *audio_packet;
static AVFrame *audio_frame;
static bool audio_out_open;
static float pending_volume = 1.0f;
static float interleaved[4096 * 2];

static void audio_close_locked(void)
{
    avcodec_free_context(&audio_ctx);
    av_packet_free(&audio_packet);
    av_frame_free(&audio_frame);
    if (audio_out_open)
        audio_pcm_close();
    audio_out_open = false;
}

/* The decoder for AirPlay's audio type ct, with the codec configuration UxPlay's GStreamer pipeline gives it. */
static void on_audio_format(int ct, int samples_per_frame)
{
    pthread_mutex_lock(&audio_lock);
    audio_close_locked();
    /* AudioSpecificConfig: AAC-ELD, 44.1 kHz, stereo, 480-sample frames; AAC-LC, 44.1 kHz, stereo. ALAC's magic
     * cookie: 352-sample frames, 16 bits, stereo, 44.1 kHz. */
    static const uint8_t eld[] = { 0xF8, 0xE8, 0x50, 0x00 };
    static const uint8_t lc[] = { 0x12, 0x10 };
    static const uint8_t alac[] = { 0x00, 0x00, 0x00, 0x24, 'a', 'l', 'a', 'c', 0x00, 0x00, 0x00, 0x00,
                                    0x00, 0x00, 0x01, 0x60, 0x00, 0x10, 0x28, 0x0A, 0x0E, 0x02, 0x00, 0xFF,
                                    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xAC, 0x44 };
    const uint8_t *config = ct == 8 ? eld : ct == 2 ? alac : lc;
    const int config_size = ct == 8 ? sizeof eld : ct == 2 ? sizeof alac : sizeof lc;
    const AVCodec *codec = avcodec_find_decoder(ct == 2 ? AV_CODEC_ID_ALAC : AV_CODEC_ID_AAC);
    audio_ctx = codec ? avcodec_alloc_context3(codec) : NULL;
    audio_packet = av_packet_alloc();
    audio_frame = av_frame_alloc();
    if (!audio_ctx || !audio_packet || !audio_frame) {
        printf("[E] airplay: no decoder for audio type %d\n", ct);
        audio_close_locked();
        pthread_mutex_unlock(&audio_lock);
        return;
    }
    audio_ctx->sample_rate = 44100;
    av_channel_layout_default(&audio_ctx->ch_layout, 2);
    audio_ctx->extradata = av_mallocz((size_t)config_size + AV_INPUT_BUFFER_PADDING_SIZE);
    memcpy(audio_ctx->extradata, config, (size_t)config_size);
    audio_ctx->extradata_size = config_size;
    if (avcodec_open2(audio_ctx, codec, NULL) < 0) {
        printf("[E] airplay: opening the %s decoder failed\n", ct == 2 ? "ALAC" : "AAC");
        audio_close_locked();
        pthread_mutex_unlock(&audio_lock);
        return;
    }
    audio_out_open = audio_pcm_open(2, AUDIO_PREBUFFER_MS + audio_delay_ms) == 0;
    if (audio_out_open)
        audio_pcm_set_volume(pending_volume);
    pthread_mutex_lock(&music_lock);
    music.ct = ct;
    pthread_mutex_unlock(&music_lock);
    printf("[I] airplay: audio %s, %d samples a frame%s\n", ct == 8 ? "AAC-ELD" : ct == 2 ? "ALAC" : "AAC-LC",
           samples_per_frame, audio_out_open ? "" : " (the console's audio output is busy: trying again)");
    pthread_mutex_unlock(&audio_lock);
}

static void on_audio(const uint8_t *data, int length, uint64_t ntp_us)
{
    pthread_mutex_lock(&audio_lock);
    /* The output may not have opened at the format: the menu's sounds give it up a frame after a phone connects
     * (main.c). Try again every 25 packets, about a quarter of a second. */
    static int retry;
    if (audio_ctx && !audio_out_open && ++retry % 25 == 0) {
        audio_out_open = audio_pcm_open(2, AUDIO_PREBUFFER_MS + audio_delay_ms) == 0;
        if (audio_out_open) {
            audio_pcm_set_volume(pending_volume);
            printf("[I] airplay: the console's audio output opened\n");
        }
    }
    if (!audio_ctx || !audio_out_open) {
        pthread_mutex_unlock(&audio_lock);
        return;
    }
    pthread_mutex_lock(&music_lock);
    music.audio_us = LiGetMicroseconds();
    pthread_mutex_unlock(&music_lock);
    audio_packet->data = (uint8_t *)data;
    audio_packet->size = length;
    if (avcodec_send_packet(audio_ctx, audio_packet) == 0) {
        while (avcodec_receive_frame(audio_ctx, audio_frame) == 0) {
            const int channels = audio_frame->ch_layout.nb_channels < 2 ? 1 : 2;
            int n = audio_frame->nb_samples > 4096 ? 4096 : audio_frame->nb_samples;
            for (int s = 0; s < n; s++)
                for (int c = 0; c < 2; c++) {
                    const int src = c < channels ? c : 0;
                    float v;
                    switch (audio_frame->format) {
                    case AV_SAMPLE_FMT_FLTP: v = ((const float *)audio_frame->data[src])[s]; break;
                    case AV_SAMPLE_FMT_S16P: v = ((const int16_t *)audio_frame->data[src])[s] / 32768.0f; break;
                    case AV_SAMPLE_FMT_S32P: v = ((const int32_t *)audio_frame->data[src])[s] / 2147483648.0f; break;
                    case AV_SAMPLE_FMT_S16: v = ((const int16_t *)audio_frame->data[0])[s * channels + src] / 32768.0f; break;
                    default: v = 0.0f; break;
                    }
                    interleaved[s * 2 + c] = v;
                }
            audio_pcm_push(interleaved, n, audio_frame->sample_rate ? audio_frame->sample_rate : 44100);
        }
    }
    pthread_mutex_unlock(&audio_lock);
}

static void on_volume(float volume)
{
    pthread_mutex_lock(&audio_lock);
    pending_volume = volume;
    if (audio_out_open)
        audio_pcm_set_volume(volume);
    pthread_mutex_unlock(&audio_lock);
}

/* ---- music: what's playing (AirPlay audio, the phone as a remote speaker's source) ---- */


/* A DMAP item's text, at most size - 1 bytes of it. */
static void dmap_text(char *out, size_t size, const uint8_t *data, uint32_t length)
{
    const size_t n = length < size - 1 ? length : size - 1;
    memcpy(out, data, n);
    out[n] = 0;
}

/* DMAP-tagged details: items of a four-letter tag, a 32-bit big-endian length and that much data; "mlit" holds
 * the track's (minm title, asar artist, asal album). */
static void dmap_parse(const uint8_t *data, int length, char *title, char *artist, char *album, size_t size)
{
    int at = 0;
    while (at + 8 <= length) {
        const uint8_t *tag = data + at;
        const uint32_t n = (uint32_t)data[at + 4] << 24 | (uint32_t)data[at + 5] << 16 | (uint32_t)data[at + 6] << 8 |
                           data[at + 7];
        if (n > (uint32_t)(length - at - 8))
            break;
        const uint8_t *body = data + at + 8;
        if (!memcmp(tag, "mlit", 4))
            dmap_parse(body, (int)n, title, artist, album, size);
        else if (!memcmp(tag, "minm", 4))
            dmap_text(title, size, body, n);
        else if (!memcmp(tag, "asar", 4))
            dmap_text(artist, size, body, n);
        else if (!memcmp(tag, "asal", 4))
            dmap_text(album, size, body, n);
        at += 8 + (int)n;
    }
}

static void on_metadata(const uint8_t *data, int length)
{
    if (!data || length <= 0)
        return;
    char title[128] = "", artist[128] = "", album[128] = "";
    dmap_parse(data, length, title, artist, album, sizeof title);
    pthread_mutex_lock(&music_lock);
    const bool new_track = strcmp(title, music.title) != 0 || strcmp(artist, music.artist) != 0;
    if (new_track) {
        music.track++;
        /* A new track: the phone sends its name first, its place and cover a moment later (or just before).
         * Its place counts for it only if it came after the name or at most PROGRESS_WITH_NAME_US before (the two
         * sent together): skipping quickly, the last track's came a second earlier and showed under the new name
         * (2026-11-29). The cover is kept for TRACK_PARTS_US: it comes rarely, and a phone sends it a little apart. */
        const uint64_t now = LiGetMicroseconds();
        music.last_track_start = music.have_progress ? music.start : 0;
        music.track_us = now;
        if (!music.progress_us || now - music.progress_us > PROGRESS_WITH_NAME_US)
            music.have_progress = false;
        if (music.cover && now - music.cover_us > TRACK_PARTS_US) {
            free(music.cover);
            music.cover = NULL;
            music.cover_size = 0;
            music.cover_number++;
        }
    }
    snprintf(music.title, sizeof music.title, "%s", title);
    snprintf(music.artist, sizeof music.artist, "%s", artist);
    snprintf(music.album, sizeof music.album, "%s", album);
    pthread_mutex_unlock(&music_lock);
    if (new_track)   /* the phone sends the same details again every second or so: logged once a track */
        printf("[I] airplay: now playing \"%s\" by \"%s\"\n", title, artist);
}

static void on_coverart(const uint8_t *data, int length)
{
    uint8_t *copy = NULL;
    if (data && length > 0 && length <= COVER_MAX_BYTES && (copy = malloc((size_t)length)) != NULL)
        memcpy(copy, data, (size_t)length);
    pthread_mutex_lock(&music_lock);
    free(music.cover);
    music.cover = copy;
    music.cover_size = copy ? (size_t)length : 0;
    music.cover_number++;
    music.cover_us = LiGetMicroseconds();
    pthread_mutex_unlock(&music_lock);
}

static void on_progress(uint32_t start, uint32_t current, uint32_t end)
{
    pthread_mutex_lock(&music_lock);
    /* The last track's place, come late (just after the new name, skipping fast): not the new track's. */
    if (music.last_track_start && start == music.last_track_start &&
        LiGetMicroseconds() - music.track_us < LATE_PROGRESS_US) {
        pthread_mutex_unlock(&music_lock);
        return;
    }
    music.start = start;
    music.current = current;
    music.end = end;
    music.progress_us = LiGetMicroseconds();
    music.have_progress = true;
    pthread_mutex_unlock(&music_lock);
}

static void on_flush(void)
{
    pthread_mutex_lock(&music_lock);
    music.audio_us = 0;   /* paused (or a jump in the track): the position stops until sound comes again */
    pthread_mutex_unlock(&music_lock);
}

static void music_clear(void)
{
    pthread_mutex_lock(&music_lock);
    free(music.cover);
    const unsigned track = music.track + 1, cover = music.cover_number + 1;
    memset(&music, 0, sizeof music);
    music.track = track;
    music.cover_number = cover;
    pthread_mutex_unlock(&music_lock);
}

void airplay_get_music(AirplayMusic *out)
{
    memset(out, 0, sizeof *out);
    pthread_mutex_lock(&lock);
    const bool connected = view.state == AIRPLAY_CONNECTED;
    snprintf(out->sender, sizeof out->sender, "%s", view.sender);
    pthread_mutex_unlock(&lock);
    const uint64_t now = LiGetMicroseconds();
    pthread_mutex_lock(&music_lock);
    out->on = connected && music.ct && music.ct != 8;
    out->playing = music.audio_us && now - music.audio_us < 1000000;
    snprintf(out->title, sizeof out->title, "%s", music.title);
    snprintf(out->artist, sizeof out->artist, "%s", music.artist);
    snprintf(out->album, sizeof out->album, "%s", music.album);
    out->track = music.track;
    out->cover_number = music.cover_number;
    out->has_cover = music.cover != NULL;
    if (music.have_progress && music.end > music.start) {
        out->duration_s = (float)(music.end - music.start) / RTP_RATE;
        float at = (float)(music.current - music.start) / RTP_RATE;
        if (out->playing)
            at += (float)(now - music.progress_us) / 1e6f;
        out->position_s = at < 0.0f ? 0.0f : at > out->duration_s ? out->duration_s : at;
    }
    pthread_mutex_unlock(&music_lock);
}

uint8_t *airplay_copy_cover(unsigned *number, size_t *size)
{
    uint8_t *copy = NULL;
    pthread_mutex_lock(&music_lock);
    *number = music.cover_number;
    *size = 0;
    if (music.cover && (copy = malloc(music.cover_size)) != NULL) {
        memcpy(copy, music.cover, music.cover_size);
        *size = music.cover_size;
    }
    pthread_mutex_unlock(&music_lock);
    return copy;
}

/* ---- photos: a picture the phone shows on the TV (PUT /photo), until it stops (POST /stop) or goes ---- */

enum { PHOTO_MAX_BYTES = 16 << 20 };
static struct {
    uint8_t *data;
    size_t size;
    unsigned number;          /* counts photos */
    bool showing;
} photo;

static void on_photo(const uint8_t *data, int length)
{
    if (!data || length <= 0 || length > PHOTO_MAX_BYTES)
        return;
    uint8_t *copy = malloc((size_t)length);
    if (!copy)
        return;
    memcpy(copy, data, (size_t)length);
    pthread_mutex_lock(&music_lock);
    free(photo.data);
    photo.data = copy;
    photo.size = (size_t)length;
    photo.number++;
    photo.showing = true;
    pthread_mutex_unlock(&music_lock);
    printf("[I] airplay: a photo, %d bytes\n", length);
}

static void on_photo_stop(void)
{
    pthread_mutex_lock(&music_lock);
    if (photo.showing)
        printf("[I] airplay: the phone stopped showing photos\n");
    photo.showing = false;
    pthread_mutex_unlock(&music_lock);
}

static void photo_clear(void)
{
    pthread_mutex_lock(&music_lock);
    free(photo.data);
    photo.data = NULL;
    photo.size = 0;
    photo.showing = false;
    photo.number++;
    pthread_mutex_unlock(&music_lock);
}

bool airplay_photo_showing(unsigned *number)
{
    pthread_mutex_lock(&music_lock);
    const bool on = photo.showing && photo.data;
    *number = photo.number;
    pthread_mutex_unlock(&music_lock);
    return on;
}

uint8_t *airplay_copy_photo(unsigned *number, size_t *size)
{
    uint8_t *copy = NULL;
    pthread_mutex_lock(&music_lock);
    *number = photo.number;
    *size = 0;
    if (photo.data && (copy = malloc(photo.size)) != NULL) {
        memcpy(copy, photo.data, photo.size);
        *size = photo.size;
    }
    pthread_mutex_unlock(&music_lock);
    return copy;
}

void airplay_hide_photo(void)
{
    on_photo_stop();
}

static void on_remote(const char *address, const char *dacp_id, const char *active_remote)
{
    dacp_set_remote(address, dacp_id, active_remote);
}

void airplay_set_video_allowed(bool allowed)
{
    atomic_store(&video_allowed, allowed);
}

bool airplay_take_video_refused(void)
{
    return atomic_exchange(&video_refused, false);
}

/* ---- the connection ---- */

static void on_connected(const char *name, const char *model)
{
    printf("[I] airplay: %s (%s) connected\n", name, model);
    pthread_mutex_lock(&lock);
    snprintf(view.sender, sizeof view.sender, "%s", name[0] ? name : model);
    snprintf(view.model, sizeof view.model, "%s", model);
    if (view.state == AIRPLAY_READY)
        view.state = AIRPLAY_CONNECTED;
    pthread_mutex_unlock(&lock);
}

static void on_disconnected(void)
{
    printf("[I] airplay: the sender disconnected\n");
    on_video_stopped();
    music_clear();
    photo_clear();
    dacp_clear();
    pthread_mutex_lock(&audio_lock);
    audio_close_locked();
    pthread_mutex_unlock(&audio_lock);
    pthread_mutex_lock(&lock);
    memset(&last_stats, 0, sizeof last_stats);
    view.sender[0] = 0;
    view.model[0] = 0;
    view.width = view.height = 0;
    if (view.state == AIRPLAY_CONNECTED || view.state == AIRPLAY_MIRRORING)
        view.state = AIRPLAY_READY;
    pthread_mutex_unlock(&lock);
}

static void on_log(int level, const char *message)
{
    /* UxPlay's levels are syslog's: 3 error, 4 warning, 6 info, 7 debug. */
    if (level <= 6)
        printf("[%c] uxplay: %s\n", level <= 3 ? 'E' : level == 4 ? 'W' : 'I', message);
}

/* xsdk has no gethostname; UxPlay's mDNS responder names the console's address "<host>.local" with it. */
int gethostname(char *name, size_t length)
{
    snprintf(name, length, "Moonlight-360");
    return 0;
}

/* The receiver's ID: made once, kept beside the .xex. A locally administered unicast MAC-style address. */
static void load_id(uint8_t id[6])
{
    FILE *f = fopen(ID_PATH, "rb");
    if (f) {
        const size_t got = fread(id, 1, 6, f);
        fclose(f);
        if (got == 6)
            return;
    }
    if (getentropy(id, 6) != 0)
        memcpy(id, "\x02\x36\x30\x00\x00\x01", 6);
    id[0] = (uint8_t)((id[0] & 0xFC) | 0x02);
    f = fopen(ID_PATH, "wb");
    if (f) {
        fwrite(id, 1, 6, f);
        fclose(f);
    }
}

void airplay_start(const Config *settings)
{
    if (airplay_server_running())
        return;
    /* A phone fits its screen inside the offer: 1440x1080 keeps portrait at 1080 lines and brings landscape to 1440
     * wide (about 0.95 million pixels, which the console decodes at 60 fps). */
    Config picture = *settings;
    config_airplay_picture(&picture);
    offer_width = picture.airplay_width;
    offer_height = picture.airplay_height;
    offer_fps = settings->airplay_fps == 30 ? 30 : 60;
    audio_delay_ms = settings->airplay_delay_ms;
    static char name[sizeof settings->airplay_name];
    snprintf(name, sizeof name, "%s", settings->airplay_name[0] ? settings->airplay_name : "Moonlight 360");
    struct in_addr address = { 0 };
    const bool have_address = xsdk_net_address(&address) == 0;
    mdnsd_ipv4_override = have_address ? address.s_addr : 0;
    pthread_mutex_lock(&lock);
    memset(&view, 0, sizeof view);
    snprintf(view.name, sizeof view.name, "%s", name);
    if (have_address)
        inet_ntop(AF_INET, &address, view.address, sizeof view.address);
    pthread_mutex_unlock(&lock);

    AirplayConfig config = { .name = name, .key_file = KEY_PATH, .width = offer_width, .height = offer_height,
                             .fps = offer_fps, .model = test_model };
    load_id(config.mac);
    const AirplayHooks hooks = {
        .connected = on_connected, .disconnected = on_disconnected, .video_size = on_video_size,
        .video = on_video, .video_stopped = on_video_stopped, .audio_format = on_audio_format, .audio = on_audio,
        .volume = on_volume, .log = on_log, .metadata = on_metadata, .coverart = on_coverart,
        .progress = on_progress, .flush = on_flush, .remote = on_remote, .photo = on_photo,
        .photo_stop = on_photo_stop,
    };
    decode_thread_start();
    const int error = airplay_server_start(&config, &hooks);
    pthread_mutex_lock(&lock);
    if (error) {
        view.state = AIRPLAY_FAILED;
        snprintf(view.text, sizeof view.text, "The AirPlay receiver couldn't start (error %d).", error);
    } else {
        view.state = AIRPLAY_READY;
    }
    pthread_mutex_unlock(&lock);
    printf("[I] airplay: %s, at %s\n", error ? "failed to start" : "ready", view.address[0] ? view.address : "?");
}

void airplay_stop(void)
{
    if (!airplay_server_running() && view.state == AIRPLAY_OFF)
        return;
    airplay_server_stop();
    on_disconnected();
    decode_thread_stop();
    pthread_mutex_lock(&lock);
    view.state = AIRPLAY_OFF;
    pthread_mutex_unlock(&lock);
    printf("[I] airplay: stopped\n");
}

void airplay_disconnect(void)
{
    static Config settings;   /* what it last started with */
    settings.airplay_width = offer_width;
    settings.airplay_height = offer_height;
    settings.airplay_fps = offer_fps;
    settings.airplay_delay_ms = audio_delay_ms;
    pthread_mutex_lock(&lock);
    snprintf(settings.airplay_name, sizeof settings.airplay_name, "%s", view.name);
    pthread_mutex_unlock(&lock);
    airplay_stop();
    airplay_start(&settings);
}

void airplay_get_stats(AirplayStats *out)
{
    pthread_mutex_lock(&lock);
    *out = last_stats;
    pthread_mutex_unlock(&lock);
}

void airplay_get_view(AirplayView *out)
{
    /* Never video_lock here: the drawing thread calls this, and the sender's thread holds it while decoding. */
    pthread_mutex_lock(&lock);
    *out = view;
    pthread_mutex_unlock(&lock);
    if (out->state == AIRPLAY_MIRRORING) {
        VideoStats stats;
        video_get_stats(&stats);
        out->decode_ms = stats.decode_ms_avg;
    }
}

bool airplay_connected(void)
{
    pthread_mutex_lock(&lock);
    const bool on = view.state == AIRPLAY_CONNECTED || view.state == AIRPLAY_MIRRORING;
    pthread_mutex_unlock(&lock);
    return on;
}

bool airplay_mirroring(void)
{
    pthread_mutex_lock(&lock);
    const bool on = view.state == AIRPLAY_MIRRORING;
    pthread_mutex_unlock(&lock);
    return on;
}
