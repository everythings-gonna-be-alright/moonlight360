#include "stream/video.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <libavcodec/avcodec.h>
#include <libavutil/buffer.h>

#include "stream/netstats.h"
#include "platform/placement.h"
#include "xsdk/kernel.h"
#include "xsdk/texture.h"
#include "xsdk/thread.h"

enum {
    /* Decoding threads: the decode thread plus 5 FFmpeg slice workers, one on each hardware thread. */
    DECODE_THREADS = 6,
    /* Slices per frame asked of the host unless the setting says otherwise: four per decoding thread. */
    DEFAULT_SLICES_PER_FRAME = 24,
    /* The decode thread's hardware thread. */
    DECODE_HW_THREAD = 2,
    /* Decode threads' priority. -2 was tried on a misread probe result and slowed decoding to ~30 ms a frame; the
     * network deaths it was meant to stop happen with the CPU idle too (2026-11-22). The kernel keeps -3..4. */
    DEFAULT_DECODE_PRIORITY = 0,
};
/* Workers on all three cores: on two (hw 2-5 only) 1080p CABAC took 91 ms a frame, on three 64 ms (decbench,
 * 2026-11-23). On core 0 they sit under the threads that must not wait: Moonlight's network threads (+2), the audio
 * feeder (+1) and the main thread (+1, main.c), so they only take what those leave. */
static const uint32_t worker_hw_threads[] = { 3, 4, 5, 0, 1 };
/* AirPlay (frame threads): the decode thread only hands frames over and waits, so it goes beside the network
 * threads (hw 1, at +1 to hand each over at once) and a worker takes each hardware thread: hw 2-5 (cores 1 and 2)
 * all decoding, and two more on core 0 under the main and network threads. */
static const uint32_t frame_worker_hw_threads[] = { 2, 3, 4, 5, 0, 1 };
enum { FRAME_FEEDER_HW_THREAD = 1, FRAME_FEEDER_PRIORITY = 1 };
static bool fast_decode;
static bool decode_enabled = true;
/* With one slice a thread, a frame takes as long as its heaviest slice, and the others' threads wait. With more
 * slices than threads, FFmpeg (patched: h264dec.c reads AVCodecContext.slices) queues the whole frame's slices and
 * each thread takes the next as it finishes one. In a real 1080p30 stream at 20 Mbit/s the console decoded a frame
 * in 31.4 ms with 24 slices against 36.9 with 6, and stopped losing frames (log, 2026-11-23 22:08). decbench's clip,
 * with its detail spread evenly, shows no gain (23.3 ms both ways). Where the host's stream has deblocking, the
 * edges between slices go unfiltered (AV_CODEC_FLAG2_FAST), so every slice more is one more such edge. */
static int slices_per_frame = DEFAULT_SLICES_PER_FRAME;
static int decode_priority = DEFAULT_DECODE_PRIORITY;
/* AirPlay: a sender's H.264 comes as one slice a frame, which slice threads can't share out. Frame threads decode
 * up to six frames at once instead, each on a hardware thread of its own, at the cost of five frames' delay. */
static bool frame_threads;

void video_set_frame_threads(bool on)
{
    frame_threads = on;
}

static int open_threads;

int video_threads(void)
{
    return open_threads;
}

void video_set_decode_priority(int priority)
{
    decode_priority = priority;
}

void video_set_decode_enabled(bool enabled)
{
    decode_enabled = enabled;
}

void video_set_fast_decode(bool fast)
{
    fast_decode = fast;
}

void video_set_slices(int slices)
{
    slices_per_frame = slices == 6 || slices == 12 || slices == 48 ? slices : DEFAULT_SLICES_PER_FRAME;
    video_callbacks.capabilities = CAPABILITY_SLICES_PER_FRAME(slices_per_frame);
}

/* Reads entropy_coding_mode_flag from an H.264 picture parameter set (NAL type 8): after the NAL header come
 * pic_parameter_set_id and seq_parameter_set_id (both ue(v)), then the flag. Returns 1 CABAC, 0 CAVLC, -1 unknown. */
static int pps_cabac(const uint8_t *nal, int size)
{
    uint8_t rbsp[16];
    int n = 0, zeros = 0;
    for (int i = 1; i < size && n < (int)sizeof rbsp; i++) {   /* skip emulation-prevention bytes */
        if (zeros >= 2 && nal[i] == 3) {
            zeros = 0;
            continue;
        }
        zeros = nal[i] == 0 ? zeros + 1 : 0;
        rbsp[n++] = nal[i];
    }
    int bit = 0;
#define READ_BIT() (bit < n * 8 ? (rbsp[bit / 8] >> (7 - bit % 8)) & 1 : -1); bit++
    for (int field = 0; field < 2; field++) {   /* two ue(v) values */
        int leading = 0;
        for (;;) {
            int b = READ_BIT();
            if (b < 0 || leading > 31)
                return -1;
            if (b)
                break;
            leading++;
        }
        bit += leading;
    }
    int flag = READ_BIT();
#undef READ_BIT
    return flag;
}

/* Looks for a PPS in a decode unit's Annex B data. */
static int find_cabac(const uint8_t *data, int size)
{
    for (int i = 0; i + 3 < size; i++) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1 && (data[i + 3] & 0x1F) == 8)
            return pps_cabac(data + i + 3, size - i - 3);
    }
    return -1;
}

/* Slices (NAL types 1 and 5) in a decode unit's Annex B data: what the host really sent for what was asked. */
static int count_slices(const uint8_t *data, int size)
{
    int slices = 0;
    for (int i = 0; i + 3 < size; i++) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            const int type = data[i + 3] & 0x1F;
            slices += type == 1 || type == 5;
            i += 3;
        }
    }
    return slices;
}

/* patches/ffmpeg-xenon-vmx128.patch (h264dec.h): set by the decoder when a slice header keeps the deblocking filter
 * on, and when a block is predicted from a sub-pixel position. Cleared here when a stream starts. */
extern int ff_h264_stream_deblocks, ff_h264_stream_subpel;
/* The same patch: the quantisers of the slices parsed since these were zeroed, summed and counted. Their average is
 * how coarsely the frame was coded (H.264's QP, 0 to 51), which the frame carries to render.c in its quality field
 * for the GPU's smoothing; -1 where there is none (MPEG-2). */
extern int ff_h264_slice_qp_sum, ff_h264_slice_qp_count;

static int stream_kind_now(void)
{
    return ff_h264_stream_deblocks ? STREAM_FULL : ff_h264_stream_subpel ? STREAM_NO_DEBLOCK : STREAM_LEAN;
}

static const AVCodec *codec;
static AVCodecContext *ctx;
static AVPacket *packet;
static AVFrame *frame;
static uint8_t *packet_buffer;
static int packet_capacity;
static int moved_decode_thread;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t frame_ready = PTHREAD_COND_INITIALIZER;   /* pending was set */
static AVFrame *pending;   /* newest decoded frame, handed to the renderer */
/* AirPlay (frame threads): frames decoded after pending, oldest first, each shown when due
 * (video_take_paced_frame). Up to BACKLOG_MAX frames wait (the pacing delay's limit at 60 fps); a longer backlog
 * drops its oldest. */
enum { BACKLOG_MAX = 32 };   /* the pacing delay's 400 ms at 60 fps would be 24 frames */
static AVFrame *backlog[BACKLOG_MAX];
static FrameTimes backlog_times[BACKLOG_MAX];
static int backlog_count;

/* Frame threads hand a frame out several submissions after its own: its arrival and queueing times are kept here
 * by its timestamp (AVFrame.pts), for its latency figures. Decoder thread only. */
enum { UNIT_TIMES = 32 };
static struct {
    int64_t pts;
    uint64_t receive_us, enqueue_us;
} unit_times[UNIT_TIMES];
static int unit_times_next;

/* The pacing delay: how late frames come out of the decoder, as the time they were meant shown (AVFrame.pts) to
 * decoded. Over each second, the lateness 9 frames in 10 stay within, plus a margin: the rarer late ones (a frame
 * that sat in the decoder while the phone paused sending, a long hiccup) show late, rather than holding every frame
 * back for them. It rises at once and eases down by PACE_EASE_US a refresh (60 ms a second). */
/* PACE_MAX_US: frame threads hand a frame out only once the phone has sent five more, so how late frames come
 * grows as the phone's rate falls: some 85 ms at 60 fps, 170 at 30, 250 at 20. With 150 as the most, below about
 * 35 fps every frame came past it and showed the moment it was decoded, unevenly (2026-11-26). */
enum { PACE_MIN_US = 15000, PACE_MAX_US = 400000, PACE_MARGIN_US = 10000, PACE_WINDOW_US = 1000000,
       PACE_EASE_US = 1000, PACE_SAMPLES = 256 };
static struct {
    int32_t late[PACE_SAMPLES];
    int count;
    uint64_t window_start;
    int64_t target;   /* from the last whole window; 0 until one has passed */
    int64_t delay;
} pace;

/* DEBUG (airplay.c's apdebug): a fixed pacing delay in place of the adaptive one, the steady-30 fallback off. */
static int pace_fixed_us;

void video_set_pacing_fixed(int ms)
{
    pace_fixed_us = ms * 1000;
}

/* The steady-30 fallback's state (video_take_paced_frame). */
enum { CADENCE_LOW = 55, CADENCE_BUSY_MS = 12, CADENCE_IDLE_MS = 8, CADENCE_KEEP = 4 };
static struct {
    uint64_t start_us;
    uint32_t decoded_at_start, refreshes;
    int low_seconds, high_seconds;
    bool on;
} cadence;

static int compare_int32(const void *a, const void *b)
{
    const int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
    return (x > y) - (x < y);
}
static VideoStats stats;
static FrameTimes pending_times;

/* Latency sums over the current second, on LiGetMicroseconds' clock (the one DECODE_UNIT's times use). Decode
 * thread only; the averages go into stats under lock. */
static struct {
    uint64_t start_us;
    double host_ms, receive_ms, decode_ms;
    uint32_t frames, host_frames;
} lat;

static void record_latency(const DECODE_UNIT *unit, uint64_t decoded_us)
{
    if (unit->frameHostProcessingLatency) {
        lat.host_ms += unit->frameHostProcessingLatency / 10.0;
        lat.host_frames++;
    }
    lat.receive_ms += (double)(unit->enqueueTimeUs - unit->receiveTimeUs) / 1000.0;
    lat.decode_ms += (double)(decoded_us - unit->enqueueTimeUs) / 1000.0;
    lat.frames++;
    if (decoded_us - lat.start_us < 1000000)
        return;
    pthread_mutex_lock(&lock);
    stats.host_ms = lat.host_frames ? (float)(lat.host_ms / lat.host_frames) : -1.0f;
    stats.receive_ms = (float)(lat.receive_ms / lat.frames);
    stats.decode_latency_ms = (float)(lat.decode_ms / lat.frames);
    pthread_mutex_unlock(&lock);
    memset(&lat, 0, sizeof lat);
    lat.start_us = decoded_us;
}
static uint64_t window_start_us, window_decode_us;
static uint32_t window_frames;

static uint64_t now_us(void);

/* Arrivals, for the network graph: a ring of the last NET_HISTORY frames, under lock. Frame numbers count up by one
 * from the host; a gap is frames moonlight-common-c dropped because packets went missing. */
static struct {
    float interval_ms[NET_HISTORY];
    bool lost_before[NET_HISTORY];
    int next, count;
    int last_number;
    uint64_t last_us;
    uint32_t lost_total, window_lost, window_arrived;
    uint64_t window_start_us;
    float loss_pct, budget_ms;
} net;

/* Decode thread, for every frame that arrives (decoded or not). */
static void record_arrival(const DECODE_UNIT *unit)
{
    const uint64_t now = now_us();
    pthread_mutex_lock(&lock);
    const int gap = net.last_number ? unit->frameNumber - net.last_number - 1 : 0;
    const uint32_t lost = gap > 0 ? (uint32_t)gap : 0;
    if (net.last_us) {
        net.interval_ms[net.next] = (float)(now - net.last_us) / 1000.0f;
        net.lost_before[net.next] = lost > 0;
        net.next = (net.next + 1) % NET_HISTORY;
        if (net.count < NET_HISTORY)
            net.count++;
    }
    net.last_us = now;
    net.last_number = unit->frameNumber;
    net.lost_total += lost;
    net.window_lost += lost;
    net.window_arrived++;
    if (now - net.window_start_us >= 1000000) {
        const uint32_t all = net.window_lost + net.window_arrived;
        net.loss_pct = all ? 100.0f * (float)net.window_lost / (float)all : 0.0f;
        net.window_start_us = now;
        net.window_lost = net.window_arrived = 0;
    }
    pthread_mutex_unlock(&lock);
}

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000;
}

/* ---- frames in memory the GPU reads ----
 * FFmpeg decodes into cached physical memory, laid out as the GPU's linear R8 textures, so render.c draws a frame
 * where it lies: no 6.3 ms copy a 1080p frame (decbench, 2026-11-23). The CPU writes through its cache, so each
 * finished frame is written out to memory (dcbst) before the GPU reads it. */

/* Marks frames from these pools (AVFrame.opaque; FFmpeg keeps it, as AV_CODEC_FLAG_COPY_OPAQUE is off). */
static const char gpu_frame_tag[] = "gpu";
static AVBufferPool *plane_pools[3];
static int pool_width, pool_height;
static int plane_pitch[3];

/* Where the planes lie matters to the CPU's data cache: 64 sets of four 128-byte lines, so two addresses 8192 bytes
 * apart share a set. The decoder works on a macroblock's 16 rows in the picture it writes and the one it reads at
 * once. With rows 2048 bytes apart, the GPU's least pitch for 1920 texels, those 32 lines fall into 4 sets and push
 * each other out all the time. A quarter more pitch spreads them over 16; and the third plane starting a page into
 * its memory keeps Cb's and Cr's rows out of each other's sets. On the console (decbench tune, 2026-11-25, 1080p):
 * 3.7 to 5.4% less decoding time than at 2048 and 1024. */
enum { CR_PLANE_OFFSET = 4096 };

static int spread_pitch(int pitch, int plane)
{
    const int clashing = plane ? 1024 : 2048;
    return pitch % clashing ? pitch : pitch + 256;   /* the GPU's linear rows start every 256 bytes */
}

/* opaque: how far into its memory the plane starts. */
static void physical_free(void *opaque, uint8_t *data)
{
    MmFreePhysicalMemory(0, data - (intptr_t)opaque);
}

static AVBufferRef *physical_alloc(void *opaque, size_t size)
{
    const intptr_t offset = (intptr_t)opaque;
    const uint32_t page = 64 * 1024;
    const uint32_t rounded = ((uint32_t)size + (uint32_t)offset + page - 1) & ~(page - 1);
    uint8_t *memory = MmAllocatePhysicalMemoryEx(0, rounded, PAGE_READWRITE | MEM_LARGE_PAGES, 0, UINT32_MAX, 4096);
    if (!memory) {
        printf("[E] video: no physical memory for a %u-byte plane\n", (unsigned)rounded);
        return NULL;
    }
    AVBufferRef *buffer = av_buffer_create(memory + offset, size, physical_free, opaque, 0);
    if (!buffer)
        MmFreePhysicalMemory(0, memory);
    return buffer;
}

static void release_pools(void)
{
    for (int p = 0; p < 3; p++)
        av_buffer_pool_uninit(&plane_pools[p]);   /* buffers still out free themselves when returned */
    pool_width = pool_height = 0;
}

/* Planes as linear R8 textures of the frame's size lay them out, or with rows further apart (spread_pitch):
 * render.c makes textures of each plane's pitch over them. */
static bool make_pools(int width, int height, int coded_width, int coded_height)
{
    release_pools();
    for (int p = 0; p < 3; p++) {
        const int w = p ? (width + 1) / 2 : width, h = p ? (coded_height + 1) / 2 : coded_height;
        const int cw = p ? (coded_width + 1) / 2 : coded_width;
        XsdkTexture shown, coded;
        if (!NT_SUCCESS(xsdk_texture_init(&shown, XSDK_FORMAT_R8, (uint32_t)w, 1, 1, false)) ||
            !NT_SUCCESS(xsdk_texture_init(&coded, XSDK_FORMAT_R8, (uint32_t)cw, (uint32_t)h, 1, false)) ||
            shown.pitch != coded.pitch || coded.pitch % 16) {
            printf("[W] video: plane %d pitch %u/%u doesn't fit FFmpeg; frames get copied\n", p,
                   (unsigned)shown.pitch, (unsigned)coded.pitch);
            release_pools();
            return false;
        }
        plane_pitch[p] = spread_pitch((int)coded.pitch, p);
        plane_pools[p] = av_buffer_pool_init2((size_t)plane_pitch[p] * (size_t)h,
                                              (void *)(intptr_t)(p == 2 ? CR_PLANE_OFFSET : 0), physical_alloc, NULL);
        if (!plane_pools[p]) {
            release_pools();
            return false;
        }
    }
    pool_width = width;
    pool_height = height;
    printf("[I] video: frames decoded straight into GPU-readable memory (%dx%d, pitches %d/%d)\n", width, height,
           plane_pitch[0], plane_pitch[1]);
    return true;
}

static int get_buffer(AVCodecContext *c, AVFrame *f, int flags)
{
    if (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P)
        return avcodec_default_get_buffer2(c, f, flags);
    int coded_width = f->width, coded_height = f->height;
    int linesize_align[AV_NUM_DATA_POINTERS];
    avcodec_align_dimensions2(c, &coded_width, &coded_height, linesize_align);
    if ((f->width != pool_width || f->height != pool_height || !plane_pools[0]) &&
        !make_pools(f->width, f->height, coded_width, coded_height))
        return avcodec_default_get_buffer2(c, f, flags);
    for (int p = 0; p < 3; p++) {
        f->buf[p] = av_buffer_pool_get(plane_pools[p]);
        if (!f->buf[p]) {
            for (int q = 0; q < p; q++)
                av_buffer_unref(&f->buf[q]);
            return AVERROR(ENOMEM);
        }
        f->data[p] = f->buf[p]->data;
        f->linesize[p] = plane_pitch[p];
    }
    f->extended_data = f->data;
    f->opaque = (void *)gpu_frame_tag;
    return 0;
}

bool video_frame_in_gpu_memory(const AVFrame *f)
{
    return f->opaque == gpu_frame_tag;
}

/* Writes a decoded frame out of the CPU's cache (128-byte lines) so the GPU reads what the decoder wrote. Only on
 * the console: tests/stream builds this code for a PC, which has no GPU reading the frame. */
static void write_out(const AVFrame *f)
{
#ifndef __PPC__
    (void)f;
    return;
#endif
    if (!video_frame_in_gpu_memory(f))
        return;
    for (int p = 0; p < 3; p++) {
        const int rows = p ? (f->height + 1) / 2 : f->height;
        const uintptr_t start = (uintptr_t)f->data[p] & ~(uintptr_t)127;
        const uintptr_t end = (uintptr_t)f->data[p] + (uintptr_t)f->linesize[p] * (uintptr_t)rows;
        for (uintptr_t a = start; a < end; a += 128)
            __asm__ volatile("dcbst 0,%0" : : "r"(a) : "memory");
    }
    __asm__ volatile("sync" : : : "memory");
}

static int setup(int video_format, int width, int height, int redraw_rate, void *context, int dr_flags)
{
    /* MPEG-2 is a Sunshine extension (patches/moonlight-common-c-legacy-codecs.patch): no deblocking filter, simpler
     * motion and bitstream than H.264, at more bits for the same picture. */
    const bool mpeg2 = (video_format & VIDEO_FORMAT_MASK_MPEG2) != 0;
    if (!mpeg2 && !(video_format & VIDEO_FORMAT_MASK_H264)) {
        printf("[E] video: unsupported format 0x%x\n", video_format);
        return -1;
    }
    codec = avcodec_find_decoder(mpeg2 ? AV_CODEC_ID_MPEG2VIDEO : AV_CODEC_ID_H264);
    ctx = codec ? avcodec_alloc_context3(codec) : NULL;
    packet = av_packet_alloc();
    frame = av_frame_alloc();
    if (!ctx || !packet || !frame)
        return -1;
    ctx->width = width;
    ctx->height = height;
    ctx->flags2 |= AV_CODEC_FLAG2_FAST;
    /* Frame threads hold back a frame each but one (6: about 85 ms at 60 fps), so only as many as the picture
     * needs: a phone's portrait screen (half a million pixels or less) takes 3, a 1280x720 one 4, more 6. */
    const int pixels = width * height;
    const int threads = !frame_threads ? DECODE_THREADS : pixels <= 600000 ? 3 : DECODE_THREADS;
    ctx->thread_count = threads;
    open_threads = threads;
    if (frame_threads) {
        ctx->thread_type = FF_THREAD_FRAME;   /* LOW_DELAY would turn frame threads off */
    } else {
        ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx->thread_type = FF_THREAD_SLICE;
        ctx->slices = slices_per_frame;   /* above the thread count: the threads take slices from a queue */
    }
    ctx->get_buffer2 = get_buffer;
    if (!mpeg2 && fast_decode)   /* MPEG-2 has no deblocking filter to skip */
        ctx->skip_loop_filter = AVDISCARD_ALL;

    /* FFmpeg creates its slice workers inside avcodec_open2: place them on the other cores. */
    placement_set_worker_priority(decode_priority);
    if (frame_threads)
        placement_set_workers(frame_worker_hw_threads, threads);
    else
        placement_set_workers(worker_hw_threads, sizeof worker_hw_threads / sizeof worker_hw_threads[0]);
    int ret = avcodec_open2(ctx, codec, NULL);
    placement_set_workers(NULL, 0);
    placement_set_worker_priority(0);
    if (ret < 0) {
        printf("[E] video: avcodec_open2 failed: %d\n", ret);
        return -1;
    }
    memset(&stats, 0, sizeof stats);
    memset(&pace, 0, sizeof pace);
    memset(&cadence, 0, sizeof cadence);
    stats.cabac = -1;
    stats.mpeg2 = mpeg2;
    stats.stream_kind = STREAM_UNKNOWN;
    ff_h264_stream_deblocks = ff_h264_stream_subpel = 0;
    stats.host_ms = -1.0f;
    memset(&lat, 0, sizeof lat);
    lat.start_us = LiGetMicroseconds();
    stats.fast_decode = !mpeg2 && fast_decode;
    window_start_us = now_us();
    window_decode_us = 0;
    window_frames = 0;
    pthread_mutex_lock(&lock);
    memset(&net, 0, sizeof net);
    net.window_start_us = window_start_us;
    net.budget_ms = redraw_rate > 0 ? 1000.0f / (float)redraw_rate : 0.0f;
    pthread_mutex_unlock(&lock);
    moved_decode_thread = 0;
    if (frame_threads) {
        char hws[32] = "";
        for (int i = 0; i < threads; i++)
            snprintf(hws + strlen(hws), sizeof hws - strlen(hws), i ? ",%u" : "%u",
                     (unsigned)frame_worker_hw_threads[i]);
        printf("[I] video: frame workers on hw %s at priority %d; the decode thread on hw %d at %d\n", hws,
               decode_priority, FRAME_FEEDER_HW_THREAD, FRAME_FEEDER_PRIORITY);
    }
    printf("[I] video: %s %dx%d@%d, %d decode %s threads at priority %d, %d slices asked, deblocking %s%s\n",
           mpeg2 ? "MPEG-2" : "H.264", width, height, redraw_rate, threads, frame_threads ? "frame" : "slice",
           decode_priority, slices_per_frame,
           mpeg2 ? "not in this codec" : fast_decode ? "skipped (Skip deblocking)" : "on",
           decode_enabled ? "" : "; DECODING OFF (network test)");
    return 0;
}

static void cleanup(void)
{
    pthread_mutex_lock(&lock);
    av_frame_free(&pending);
    while (backlog_count)
        av_frame_free(&backlog[--backlog_count]);
    pthread_mutex_unlock(&lock);
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&ctx);
    release_pools();
    av_free(packet_buffer);
    packet_buffer = NULL;
    packet_capacity = 0;
}

static int submit(PDECODE_UNIT unit)
{
    if (!moved_decode_thread) {
        const int hw = frame_threads ? FRAME_FEEDER_HW_THREAD : DECODE_HW_THREAD;
        const int priority = frame_threads ? FRAME_FEEDER_PRIORITY : decode_priority;
        placement_move_self((uint32_t)hw);
        /* The decode thread was created as a network thread (+2): it must not outrank the system either. */
        NTSTATUS st = xsdk_thread_set_priority(XSDK_CURRENT_THREAD, priority, NULL);
        printf("[I] video: decode thread on hw %d at priority %d (0x%08X)\n", hw, priority, (unsigned)st);
        moved_decode_thread = 1;
    }
    record_arrival(unit);
    if (!decode_enabled) {
        /* Network test: count what arrives, decode nothing. */
        pthread_mutex_lock(&lock);
        stats.decoded++;
        pthread_mutex_unlock(&lock);
        return DR_OK;
    }
    int needed = unit->fullLength + AV_INPUT_BUFFER_PADDING_SIZE;
    if (needed > packet_capacity) {
        av_free(packet_buffer);
        packet_capacity = needed + needed / 2;
        packet_buffer = av_malloc(packet_capacity);
        if (!packet_buffer) {
            packet_capacity = 0;
            return DR_NEED_IDR;
        }
    }
    int length = 0;
    for (PLENTRY entry = unit->bufferList; entry; entry = entry->next) {
        memcpy(packet_buffer + length, entry->data, entry->length);
        length += entry->length;
    }
    memset(packet_buffer + length, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    if (!stats.mpeg2 && stats.cabac < 0 && unit->frameType == FRAME_TYPE_IDR) {
        int cabac = find_cabac(packet_buffer, length);
        if (cabac >= 0) {
            pthread_mutex_lock(&lock);
            stats.cabac = cabac;
            pthread_mutex_unlock(&lock);
            printf("[I] video: host stream uses %s, %d slices in its first frame (%d asked)\n",
                   cabac ? "CABAC" : "CAVLC", count_slices(packet_buffer, length), slices_per_frame);
        }
    }
    packet->data = packet_buffer;
    packet->size = length;
    packet->pts = frame_threads ? (int64_t)unit->presentationTimeUs : AV_NOPTS_VALUE;   /* pacing: video_take_paced_frame */
    if (frame_threads) {
        unit_times[unit_times_next].pts = packet->pts;
        unit_times[unit_times_next].receive_us = unit->receiveTimeUs;
        unit_times[unit_times_next].enqueue_us = unit->enqueueTimeUs;
        unit_times_next = (unit_times_next + 1) % UNIT_TIMES;
    }

    uint64_t start = now_us();
    ff_h264_slice_qp_sum = ff_h264_slice_qp_count = 0;
    int ret = avcodec_send_packet(ctx, packet);
    if (ret < 0) {
        stats.errors++;
        return DR_NEED_IDR;
    }
    while ((ret = avcodec_receive_frame(ctx, frame)) == 0) {
        write_out(frame);
        AVFrame *out = av_frame_clone(frame);
        av_frame_unref(frame);
        if (!out)
            continue;
        out->quality = !stats.mpeg2 && ff_h264_slice_qp_count
                           ? (ff_h264_slice_qp_sum + ff_h264_slice_qp_count / 2) / ff_h264_slice_qp_count : -1;
        /* The unit this frame came from: the one just submitted, or with frame threads, its times by timestamp. */
        DECODE_UNIT source = *unit;
        if (frame_threads && out->pts != AV_NOPTS_VALUE)
            for (int i = 0; i < UNIT_TIMES; i++)
                if (unit_times[i].pts == out->pts) {
                    source.receiveTimeUs = unit_times[i].receive_us;
                    source.enqueueTimeUs = unit_times[i].enqueue_us;
                    source.frameHostProcessingLatency = 0;
                    break;
                }
        const uint64_t decoded_us = LiGetMicroseconds();
        const FrameTimes times = {
            .decoded_us = decoded_us,
            .host_ms = source.frameHostProcessingLatency ? source.frameHostProcessingLatency / 10.0f : -1.0f,
            .receive_ms = (float)(source.enqueueTimeUs - source.receiveTimeUs) / 1000.0f,
            .decode_ms = (float)(decoded_us - source.enqueueTimeUs) / 1000.0f,
        };
        pthread_mutex_lock(&lock);
        if (frame_threads && out->pts != AV_NOPTS_VALUE) {
            const uint64_t now = LiGetMicroseconds();
            const int64_t late = (int64_t)(now - (uint64_t)out->pts);
            if (!pace.window_start)
                pace.window_start = now;
            if (now - pace.window_start >= PACE_WINDOW_US && pace.count) {
                qsort(pace.late, (size_t)pace.count, sizeof pace.late[0], compare_int32);
                pace.target = pace.late[pace.count * 9 / 10];
                pace.count = 0;
                pace.window_start = now;
            }
            if (pace.count < PACE_SAMPLES)
                pace.late[pace.count++] = late > INT32_MAX ? INT32_MAX : late < -INT32_MAX ? -INT32_MAX : (int32_t)late;
        }
        if (pending && frame_threads) {
            if (backlog_count == BACKLOG_MAX) {   /* too far behind: the oldest goes */
                av_frame_free(&pending);
                pending = backlog[0];
                pending_times = backlog_times[0];
                memmove(backlog, backlog + 1, sizeof backlog[0] * (BACKLOG_MAX - 1));
                memmove(backlog_times, backlog_times + 1, sizeof backlog_times[0] * (BACKLOG_MAX - 1));
                backlog_count--;
                stats.dropped++;
            }
            backlog_times[backlog_count] = times;
            backlog[backlog_count++] = out;
        } else {
            if (pending) {
                av_frame_free(&pending);
                stats.dropped++;
            }
            pending = out;
            pending_times = times;
        }
        stats.decoded++;
        pthread_cond_broadcast(&frame_ready);
        pthread_mutex_unlock(&lock);
        record_latency(&source, decoded_us);
        window_frames++;
    }
    window_decode_us += now_us() - start;

    uint64_t now = now_us();
    if (now - window_start_us >= 1000000) {
        pthread_mutex_lock(&lock);
        stats.decode_ms_avg = window_frames ? window_decode_us / 1000.0f / window_frames : 0;
        const int kind = stats.mpeg2 || !window_frames ? stats.stream_kind : stream_kind_now();
        const bool kind_changed = kind != stats.stream_kind;
        stats.stream_kind = kind;
        pthread_mutex_unlock(&lock);
        if (kind_changed)
            printf("[I] video: the host's stream %s\n",
                   kind == STREAM_LEAN ? "is lean: no deblocking filter, whole-pixel motion only so far"
                   : kind == STREAM_NO_DEBLOCK ? "has no deblocking filter, but moves blocks by fractions of a pixel"
                                               : "uses the deblocking filter (not a lean stream)");
        window_start_us = now;
        window_decode_us = 0;
        window_frames = 0;
    }
    if (ret != AVERROR(EAGAIN) && ret != AVERROR_EOF) {
        stats.errors++;
        return DR_NEED_IDR;
    }
    return DR_OK;
}

bool video_wait_frame(uint32_t timeout_us)
{
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += (long)timeout_us * 1000L;
    deadline.tv_sec += deadline.tv_nsec / 1000000000L;
    deadline.tv_nsec %= 1000000000L;
    pthread_mutex_lock(&lock);
    while (!pending)
        if (pthread_cond_timedwait(&frame_ready, &lock, &deadline) != 0)
            break;
    const bool ready = pending != NULL;
    pthread_mutex_unlock(&lock);
    return ready;
}

/* A steady 30 when the decoder can't keep up. A phone's detailed screen comes at 18-24 Mbit/s, more than this
 * decoder takes at 60 fps at any picture size (it spends the bits on whatever pixels it is given: 720p no better,
 * 2026-11-26). Frames then come out at 40-55 a second, unevenly, and timing them to the phone's clock only stretched
 * and squeezed the delay (190 to 400 ms, back and forth): the picture twitched. Below CADENCE_LOW decoded a second
 * for two seconds, the newest frame is shown every second refresh instead, at no delay; at CADENCE_HIGH or more for
 * three, timing by the phone's clock again. */
/* (CADENCE_LOW, CADENCE_HIGH and its state are with the pacing's, above.) */

/* The oldest waiting frame (the next in order), after dropping the oldest beyond CADENCE_KEEP waiting: the frame
 * threads hand frames over in bursts, and with a few in hand every second refresh has one (taking only the newest
 * left some with none, 2026-11-26). */
static AVFrame *take_oldest_locked(FrameTimes *times)
{
    while (pending && backlog_count >= CADENCE_KEEP) {
        av_frame_free(&pending);
        stats.dropped++;
        pending = backlog[0];
        pending_times = backlog_times[0];
        memmove(backlog, backlog + 1, sizeof backlog[0] * (BACKLOG_MAX - 1));
        memmove(backlog_times, backlog_times + 1, sizeof backlog_times[0] * (BACKLOG_MAX - 1));
        backlog_count--;
    }
    AVFrame *out = pending;
    if (times && out)
        *times = pending_times;
    pending = NULL;
    if (backlog_count) {
        pending = backlog[0];
        pending_times = backlog_times[0];
        memmove(backlog, backlog + 1, sizeof backlog[0] * (BACKLOG_MAX - 1));
        memmove(backlog_times, backlog_times + 1, sizeof backlog_times[0] * (BACKLOG_MAX - 1));
        backlog_count--;
    }
    return out;
}

struct AVFrame *video_take_paced_frame(uint64_t now_us, FrameTimes *times)
{
    pthread_mutex_lock(&lock);
    if (!cadence.start_us) {
        cadence.start_us = now_us;
        cadence.decoded_at_start = stats.decoded;
    } else if (now_us - cadence.start_us >= 1000000) {
        /* The decoder is the bottleneck only while it is busy (handing it a frame waits for a free thread): a phone
         * sending fewer frames, a still screen, leaves it idle and isn't a reason (that once locked the mode on). */
        const double rate = (double)(stats.decoded - cadence.decoded_at_start) * 1e6 / (double)(now_us - cadence.start_us);
        const float busy_ms = stats.decode_ms_avg;
        cadence.low_seconds = rate < CADENCE_LOW && busy_ms > CADENCE_BUSY_MS ? cadence.low_seconds + 1 : 0;
        cadence.high_seconds = busy_ms < CADENCE_IDLE_MS ? cadence.high_seconds + 1 : 0;
        if (!cadence.on && cadence.low_seconds >= 2 && !pace_fixed_us) {
            cadence.on = true;
            printf("[I] video: decoding %.0f fps, busy %.1f ms a frame: a steady 30 on the TV\n", rate, busy_ms);
        } else if (cadence.on && cadence.high_seconds >= 3) {
            cadence.on = false;
            printf("[I] video: decoder idle again (%.1f ms a frame): frames by the phone's clock\n", busy_ms);
        }
        cadence.start_us = now_us;
        cadence.decoded_at_start = stats.decoded;
    }
    cadence.refreshes++;
    if (cadence.on) {
        stats.pace_delay_ms = 0;
        AVFrame *out = (cadence.refreshes & 1) ? NULL : take_oldest_locked(times);
        pthread_mutex_unlock(&lock);
        return out;
    }
    int64_t target = pace.target + PACE_MARGIN_US;
    target = target < PACE_MIN_US ? PACE_MIN_US : target > PACE_MAX_US ? PACE_MAX_US : target;
    if (pace_fixed_us)
        target = pace.delay = pace_fixed_us;
    if (!pace.delay || target > pace.delay)
        pace.delay = target;
    else if (pace.delay - target > PACE_EASE_US)
        pace.delay -= PACE_EASE_US;
    else
        pace.delay = target;
    stats.pace_delay_ms = (float)pace.delay / 1000.0f;
    /* The oldest due frame, one a refresh: a decoder that can't keep up (1080p landscape) hands frames over in
     * clumps, and showing only each clump's newest would skip the rest. Only when more than PACE_CATCH_UP are due
     * at once (far behind) do the oldest go. */
    enum { PACE_CATCH_UP = 6 };   /* a later frame shows less than a skipped one (3 dropped about one a second) */
    int due = 0;
    if (pending && (pending->pts == AV_NOPTS_VALUE || (int64_t)(now_us - (uint64_t)pending->pts) >= pace.delay)) {
        due = 1;
        for (int i = 0; i < backlog_count; i++)
            if (backlog[i]->pts == AV_NOPTS_VALUE || (int64_t)(now_us - (uint64_t)backlog[i]->pts) >= pace.delay)
                due++;
    }
    int take = due > PACE_CATCH_UP ? due - PACE_CATCH_UP + 1 : due ? 1 : 0;
    AVFrame *out = NULL;
    while (take-- > 0) {
        if (out) {
            av_frame_free(&out);
            stats.dropped++;
        }
        out = pending;
        if (times)
            *times = pending_times;
        pending = NULL;
        if (backlog_count) {
            pending = backlog[0];
            pending_times = backlog_times[0];
            memmove(backlog, backlog + 1, sizeof backlog[0] * (BACKLOG_MAX - 1));
            memmove(backlog_times, backlog_times + 1, sizeof backlog_times[0] * (BACKLOG_MAX - 1));
            backlog_count--;
        }
    }
    pthread_mutex_unlock(&lock);
    return out;
}

struct AVFrame *video_take_frame(FrameTimes *times)
{
    pthread_mutex_lock(&lock);
    AVFrame *out = pending;
    if (times)
        *times = pending_times;
    pending = NULL;
    if (backlog_count) {   /* AirPlay: the next waiting frame, for the next refresh */
        pending = backlog[0];
        pending_times = backlog_times[0];
        memmove(backlog, backlog + 1, sizeof backlog[0] * (BACKLOG_MAX - 1));
        memmove(backlog_times, backlog_times + 1, sizeof backlog_times[0] * (BACKLOG_MAX - 1));
        backlog_count--;
    }
    pthread_mutex_unlock(&lock);
    return out;
}

void video_get_stats(VideoStats *out)
{
    pthread_mutex_lock(&lock);
    *out = stats;
    pthread_mutex_unlock(&lock);
}

void video_get_net_stats(NetStats *out)
{
    pthread_mutex_lock(&lock);
    out->lost_frames = net.lost_total;
    out->loss_pct = net.loss_pct;
    out->budget_ms = net.budget_ms;
    out->count = net.count;
    const int first = (net.next - net.count + NET_HISTORY) % NET_HISTORY;
    for (int i = 0; i < net.count; i++) {
        out->interval_ms[i] = net.interval_ms[(first + i) % NET_HISTORY];
        out->lost_before[i] = net.lost_before[(first + i) % NET_HISTORY];
    }
    pthread_mutex_unlock(&lock);
}

DECODER_RENDERER_CALLBACKS video_callbacks = {
    .setup = setup,
    .cleanup = cleanup,
    .submitDecodeUnit = submit,
    .capabilities = CAPABILITY_SLICES_PER_FRAME(DEFAULT_SLICES_PER_FRAME),
};
