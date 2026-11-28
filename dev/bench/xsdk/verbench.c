/*
 * verbench: two versions of the decoder on the same streams, to see what a round of work bought. One source, built
 * twice (dev/scripts/build-verbench.sh): verbench_prev.xex with the FFmpeg of an earlier version of this project
 * (v0.4.1 unless another is named), verbench.xex with the working tree's. The earlier one runs first, leaves its
 * times in verbench_prev.txt beside it and starts the other, which prints both side by side, in its log and on
 * the TV, then goes back to devlaunch.
 *
 * The streams are dev/make_detail_clips.sh's: 1080p60 with small details all over that move together, as a phone
 * mirrors it over AirPlay and as Sunshine sends it (x264 three ways, MPEG-2). Each is decoded the way the app decodes
 * it (video.c): pictures in physical memory at the app's pitches, six slice threads taking 24 slices from a queue
 * with the edges between slices unfiltered for a PC's stream, six frame threads for a phone's. Once to check the
 * picture against the PC's decode, then TIMED times for the clock.
 *
 * Only FFmpeg's public interface is used, so any version builds; what each version does with it is its own default.
 *
 * v0.4.1 came before AirPlay and its vector code isn't safe with frame threads: the phone's clip decodes to a
 * different picture each run (right with one thread; seen under QEMU and on the console, 2026-11-28). Its time for
 * that clip is of a decoder getting the picture wrong, which the table says beside it.
 */
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/times.h>
#include <time.h>

#include <libavcodec/avcodec.h>

#include "detail_sums.h"
#include "platform/devreturn.h"
#include "xsdk/gpu.h"
#include "xsdk/kernel.h"
#include "xsdk/present.h"
#include "xsdk/text.h"
#include "xsdk/thread.h"

#ifndef VERBENCH_VERSION
#define VERBENCH_VERSION "now"
#endif
#define PREV_RESULTS "verbench_prev.txt"

extern const uint8_t airplay_start[], airplay_end[], x264_lean_start[], x264_lean_end[], x264_cavlc_start[],
    x264_cavlc_end[], x264_cabac_start[], x264_cabac_end[], mpeg2_start[], mpeg2_end[];

typedef struct {
    const char *key;    /* in the results file */
    const char *name, *what;
    const uint8_t *start, *end;
    uint32_t sum;       /* of the pictures, decoded on the PC (detail_sums.h) */
    bool mpeg2;
    bool frame_threads; /* a phone's stream: one slice a frame, so whole frames go to the threads */
} Clip;
static const Clip clips[] = {
    { "airplay", "AirPlay, a phone's stream", "CABAC, 1 slice, 6 frame threads", airplay_start, airplay_end,
      SUM_AIRPLAY, false, true },
    { "x264_lean", "PC, x264 ultrafast", "CAVLC, no deblocking, 30 Mbps", x264_lean_start, x264_lean_end,
      SUM_X264_LEAN },
    { "x264_cavlc", "PC, x264 superfast, CAVLC", "deblocking, 30 Mbps", x264_cavlc_start, x264_cavlc_end,
      SUM_X264_CAVLC },
    { "x264_cabac", "PC, x264 superfast, CABAC", "deblocking, 30 Mbps", x264_cabac_start, x264_cabac_end,
      SUM_X264_CABAC },
    { "mpeg2", "PC, MPEG-2", "a slice a row, 30 Mbps", mpeg2_start, mpeg2_end, SUM_MPEG2, true },
};
enum { CLIPS = sizeof clips / sizeof clips[0], TIMED = 3, MAX_FRAMES = 256 };

typedef struct {
    bool have;
    double ms, p95;   /* a frame after the first (the clip's only I frame): the middle one of the timed passes */
    double passes[TIMED];
    uint32_t sum;
    int frames;
} Result;
static Result now[CLIPS], prev[CLIPS];
static char prev_version[32];

/* FFmpeg links clock(), which newlib builds on this. */
clock_t times(struct tms *buf)
{
    (void)buf;
    return (clock_t)-1;
}

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)ts.tv_nsec / 1000;
}

/* FFmpeg's threads come from pthread_create: each goes on the next hardware thread of the list, as the app places
 * them (placement.c). */
int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
static const uint32_t *worker_hw;
static int worker_count;
static atomic_int next_worker;

int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start)(void *), void *arg)
{
    int ret = __real_pthread_create(thread, attr, start, arg);
    if (ret == 0 && worker_count) {
        uint32_t hw = worker_hw[atomic_fetch_add(&next_worker, 1) % worker_count];
        xsdk_thread_place(xsdk_pthread_handle(*thread), hw);
    }
    return ret;
}

/* Pictures laid out as the app's (video.c): each plane in physical memory on 64 KB pages, rows 2304 and 1280 bytes
 * apart at 1080p, the third plane starting a page in. */
enum { LUMA_PITCH = 2304, CHROMA_PITCH = 1280, CR_OFFSET = 4096 };
static AVBufferPool *pools[3];

static void buffer_free(void *opaque, uint8_t *data)
{
    MmFreePhysicalMemory(0, data - (intptr_t)opaque);
}

static AVBufferRef *buffer_alloc(void *opaque, size_t size)
{
    const intptr_t offset = (intptr_t)opaque;
    const uint32_t rounded = ((uint32_t)size + (uint32_t)offset + 0xFFFF) & ~0xFFFFu;
    uint8_t *memory = MmAllocatePhysicalMemoryEx(0, rounded, PAGE_READWRITE | MEM_LARGE_PAGES, 0, UINT32_MAX, 4096);
    if (!memory)
        return NULL;
    AVBufferRef *buffer = av_buffer_create(memory + offset, size, buffer_free, opaque, 0);
    if (!buffer)
        MmFreePhysicalMemory(0, memory);
    return buffer;
}

static int get_buffer(AVCodecContext *c, AVFrame *f, int flags)
{
    if (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P)
        return avcodec_default_get_buffer2(c, f, flags);
    int w = f->width, h = f->height, align[AV_NUM_DATA_POINTERS];
    avcodec_align_dimensions2(c, &w, &h, align);
    for (int p = 0; p < 3; p++) {
        const int pitch = p ? CHROMA_PITCH : LUMA_PITCH;
        if (!pools[p])
            pools[p] = av_buffer_pool_init2((size_t)pitch * (size_t)(p ? (h + 1) / 2 : h),
                                            (void *)(intptr_t)(p == 2 ? CR_OFFSET : 0), buffer_alloc, NULL);
        f->buf[p] = pools[p] ? av_buffer_pool_get(pools[p]) : NULL;
        if (!f->buf[p]) {
            for (int q = 0; q < p; q++)
                av_buffer_unref(&f->buf[q]);
            return AVERROR(ENOMEM);
        }
        f->data[p] = f->buf[p]->data;
        f->linesize[p] = pitch;
    }
    f->extended_data = f->data;
    return 0;
}

/* Splits the Annex B stream into access units at each first-slice NAL (first_mb_in_slice == 0). */
static const uint8_t *next_access_unit(const uint8_t *p, const uint8_t *end, const uint8_t **au_end)
{
    const uint8_t *start = p;
    bool seen_slice = false;
    while (p + 4 < end) {
        if (p[0] == 0 && p[1] == 0 && p[2] == 1) {
            const uint8_t type = p[3] & 0x1F;
            const bool slice = type == 1 || type == 5;
            const bool first = slice && (p[4] & 0x80);   /* ue(v) 0 is a single 1 bit */
            const bool param = type == 6 || type == 7 || type == 8 || type == 9;
            if ((first || param) && seen_slice) {
                *au_end = p > start && p[-1] == 0 ? p - 1 : p;
                return start;
            }
            if (slice)
                seen_slice = true;
            p += 3;
        } else {
            p++;
        }
    }
    *au_end = end;
    return start;
}

/* MPEG-2: a picture's data runs from its sequence, GOP or picture header to the next picture's. */
static const uint8_t *next_mpeg2_picture(const uint8_t *p, const uint8_t *end, const uint8_t **au_end)
{
    const uint8_t *start = p;
    bool seen_picture = false;
    for (; p + 3 < end; p++) {
        if (p[0] == 0 && p[1] == 0 && p[2] == 1) {
            const uint8_t code = p[3];
            if ((code == 0xB3 || code == 0xB8 || code == 0x00) && seen_picture) {
                *au_end = p;
                return start;
            }
            if (code == 0x00)
                seen_picture = true;
            p += 3;
        }
    }
    *au_end = end;
    return start;
}

static int compare_u32(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static int compare_double(const void *a, const void *b)
{
    const double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* One pass over a clip. Summed: the pictures' checksum (as dev/vmx_test/decode_check.c sums them), the clock not
 * read. Timed: no sums, and the time a frame from the first frame out to the last, so the I frame the clip starts
 * with (many times a P frame's bits, and the only one) is left out. */
static void decode(const Clip *clip, bool summed, double *ms, double *p95, uint32_t *sum_out, int *frames_out)
{
    static const uint32_t slice_workers[] = { 3, 4, 5, 0, 1 }, frame_workers[] = { 2, 3, 4, 5, 0, 1 };
    xsdk_thread_move(clip->frame_threads ? 1 : 2);   /* the thread that feeds the decoder (video.c) */
    worker_hw = clip->frame_threads ? frame_workers : slice_workers;
    worker_count = clip->frame_threads ? 6 : 5;
    atomic_store(&next_worker, 0);

    const AVCodec *codec = avcodec_find_decoder(clip->mpeg2 ? AV_CODEC_ID_MPEG2VIDEO : AV_CODEC_ID_H264);
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    AVFrame *frame = av_frame_alloc();
    AVPacket *pkt = av_packet_alloc();
    ctx->width = 1920;
    ctx->height = 1080;
    ctx->flags2 |= AV_CODEC_FLAG2_FAST;
    ctx->thread_count = 6;
    if (clip->frame_threads) {
        ctx->thread_type = FF_THREAD_FRAME;
    } else {
        ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx->thread_type = FF_THREAD_SLICE;
        ctx->slices = 24;
    }
    ctx->get_buffer2 = get_buffer;
    *ms = *p95 = 0;
    *sum_out = 0;
    *frames_out = 0;
    if (avcodec_open2(ctx, codec, NULL) < 0) {
        printf("%s: avcodec_open2 failed\n", clip->name);
        return;
    }
    worker_count = 0;

    static uint64_t out_us[MAX_FRAMES];
    int frames = 0;
    uint32_t sum = 2166136261u;
    const uint8_t *p = clip->start;
    for (bool flushing = false;;) {
        if (p < clip->end) {
            const uint8_t *au_end;
            const uint8_t *au = clip->mpeg2 ? next_mpeg2_picture(p, clip->end, &au_end)
                                            : next_access_unit(p, clip->end, &au_end);
            p = au_end;
            pkt->data = (uint8_t *)au;
            pkt->size = (int)(au_end - au);
        } else if (!flushing) {
            flushing = true;
        } else {
            break;
        }
        int ret = avcodec_send_packet(ctx, flushing ? NULL : pkt);
        if (ret < 0 && ret != AVERROR_EOF)
            printf("  send_packet error %d\n", ret);
        while (avcodec_receive_frame(ctx, frame) == 0) {
            if (frames < MAX_FRAMES)
                out_us[frames] = now_us();
            frames++;
            for (int pl = 0; pl < 3 && summed; pl++) {
                const int w = pl ? frame->width / 2 : frame->width, h = pl ? frame->height / 2 : frame->height;
                for (int y = 0; y < h; y++) {
                    const uint8_t *row = frame->data[pl] + y * frame->linesize[pl];
                    for (int x = 0; x < w; x++)
                        sum = (sum ^ row[x]) * 16777619u;
                }
            }
            av_frame_unref(frame);
        }
    }
    const int timed = frames < MAX_FRAMES ? frames : MAX_FRAMES;
    if (timed > 1) {
        static uint32_t gaps[MAX_FRAMES];
        for (int i = 1; i < timed; i++)
            gaps[i - 1] = (uint32_t)(out_us[i] - out_us[i - 1]);
        qsort(gaps, (size_t)(timed - 1), sizeof gaps[0], compare_u32);
        *ms = (double)(out_us[timed - 1] - out_us[0]) / 1000.0 / (timed - 1);
        *p95 = gaps[(timed - 1) * 95 / 100] / 1000.0;
    }
    *sum_out = sum;
    *frames_out = frames;
    av_packet_free(&pkt);
    av_frame_free(&frame);
    avcodec_free_context(&ctx);
    for (int pl = 0; pl < 3; pl++)
        av_buffer_pool_uninit(&pools[pl]);
}

/* ---- the TV: the clips down the side, the earlier version's time, this one's, and the change ---- */
enum {
    T_LEFT = 4, T_WIDTH = 120, T_PREV = 66, T_NOW = 86, T_CHANGE = 106,
    T_BACK = 0xFF0F1318, T_BORDER = 0xFF39434E, T_TEXT = 0xFFE6EAEE, T_DIM = 0xFF8994A0, T_FAINT = 0xFF4A545F,
    T_TITLE = 0xFFFFFFFF, T_ACCENT = 0xFFFF8A1E, T_GOOD = 0xFF4CC38A, T_BAD = 0xFFE5534B,
};
static struct {
    bool on;
    uint32_t width, height;
    int running;   /* the clip being decoded, CLIPS when all are done */
} tv;

static void put(int col, int row, uint32_t argb, const char *text)
{
    xsdk_text_draw(col * XSDK_TEXT_CELL_WIDTH, row * XSDK_TEXT_CELL_HEIGHT, 1, argb, text);
}

static void repeat(int col, int row, int cells, uint32_t argb, const char *ch)
{
    char line[128 * 3 + 1];
    const size_t n = strlen(ch);
    size_t at = 0;
    for (int i = 0; i < cells && at + n < sizeof line; i++, at += n)
        memcpy(&line[at], ch, n);
    line[at] = 0;
    put(col, row, argb, line);
}

static void time_text(char *out, size_t size, const Result *r)
{
    if (r->have)
        snprintf(out, size, "%5.1f ms %4.0f fps", r->ms, r->ms > 0 ? 1000.0 / r->ms : 0.0);
    else
        snprintf(out, size, "       -");
}

/* The whole screen, once: it stands still while a clip decodes, so drawing it costs the decoder nothing. */
static void draw(const char *status)
{
    uint32_t address;
    if (!tv.on || !NT_SUCCESS(xsdk_present_begin(&address, 2000)))
        return;
    xsdk_gpu_set_target(tv.width, tv.height);
    char text[160];
    xsdk_text_draw(T_LEFT * XSDK_TEXT_CELL_WIDTH, 1 * XSDK_TEXT_CELL_HEIGHT, 2, T_TITLE, "verbench");
    put(T_LEFT + 18, 2, T_ACCENT, "one decoder version against another: 1080p60, small details all over");
    put(T_LEFT + T_WIDTH - 27, 2, T_DIM, "build " __DATE__ " " __TIME__);

    const int top = 5, rows = CLIPS * 2 + 3;
    repeat(T_LEFT, top, T_WIDTH, T_BORDER, "─");
    put(T_LEFT + 2, top, T_ACCENT, " Streams ");
    put(T_LEFT + T_PREV, top + 1, T_DIM, prev_version[0] ? prev_version : "(no earlier run)");
    put(T_LEFT + T_NOW, top + 1, T_DIM, VERBENCH_VERSION);
    put(T_LEFT + T_CHANGE, top + 1, T_DIM, "time a frame");
    for (int i = 0; i < CLIPS; i++) {
        const int row = top + 2 + i * 2;
        const bool done = now[i].have, running = i == tv.running;
        const uint32_t colour = running ? T_ACCENT : done ? T_TEXT : T_FAINT;
        put(T_LEFT + 2, row, colour, running ? "▶" : done ? "●" : "○");
        put(T_LEFT + 4, row, colour, clips[i].name);
        put(T_LEFT + 32, row, running ? T_ACCENT : T_DIM, clips[i].what);
        time_text(text, sizeof text, &prev[i]);
        put(T_LEFT + T_PREV, row, prev[i].have ? T_TEXT : T_FAINT, text);
        if (running) {
            put(T_LEFT + T_NOW, row, T_ACCENT, "decoding\xE2\x80\xA6");
        } else if (done) {
            time_text(text, sizeof text, &now[i]);
            put(T_LEFT + T_NOW, row, T_TEXT, text);
            const bool wrong = now[i].sum != clips[i].sum;
            if (wrong) {
                put(T_LEFT + T_CHANGE, row, T_BAD, "WRONG PICTURE");
            } else if (prev[i].have && prev[i].ms > 0) {
                const double change = (now[i].ms - prev[i].ms) / prev[i].ms * 100.0;
                snprintf(text, sizeof text, "%+5.1f%%", change);
                put(T_LEFT + T_CHANGE, row, change < -1.0 ? T_GOOD : change > 1.0 ? T_BAD : T_TEXT, text);
            }
        }
    }
    repeat(T_LEFT, top + rows - 1, T_WIDTH, T_BORDER, "─");
    put(T_LEFT + 2, top + rows + 1, T_DIM, "60 fps needs 16.7 ms a frame, 30 fps 33.3. Shorter is better; the change is this version's against the "
                                           "earlier one's.");
    put(T_LEFT + 2, top + rows + 3, status ? T_ACCENT : T_DIM,
        status ? status : "The screen stands still while a stream decodes, so drawing it costs the decoder nothing.");
    put(T_LEFT + 2, top + rows + 4, T_DIM, "The results go to the Mac when the launcher is back.");
    xsdk_gpu_resolve(address, tv.width, tv.height, T_BACK);
    xsdk_present_end();
}

#ifndef VERBENCH_NEXT
/* The earlier version's results, left by its run just before this one. The file is removed once read, so a run of
 * this version alone later doesn't show times from another day. */
static void read_prev(void)
{
    FILE *f = fopen(PREV_RESULTS, "r");
    if (!f)
        return;
    char line[160], key[32];
    while (fgets(line, sizeof line, f)) {
        double ms, p95;
        unsigned sum;
        int frames;
        if (sscanf(line, "version %31s", prev_version) == 1)
            continue;
        if (sscanf(line, "%31s %lf %lf %x %d", key, &ms, &p95, &sum, &frames) != 5)
            continue;
        for (int i = 0; i < CLIPS; i++)
            if (!strcmp(key, clips[i].key))
                prev[i] = (Result){ .have = true, .ms = ms, .p95 = p95, .sum = sum, .frames = frames };
    }
    fclose(f);
    remove(PREV_RESULTS);
}
#endif

int main(void)
{
    printf("verbench, the decoder of %s: 1080p60 clips of small details, decoded as the app decodes them\n",
           VERBENCH_VERSION);
    printf("60 fps needs 16.7 ms a frame, 30 fps 33.3; times are a frame after the first (the clip's one I frame), "
           "the middle of %d passes\n", TIMED);
#ifndef VERBENCH_NEXT
    read_prev();
    if (prev_version[0])
        printf("the earlier version's times: %s, from its run just before this one\n", prev_version);
#endif
    const bool gpu = NT_SUCCESS(xsdk_gpu_open());
    const bool font = gpu && NT_SUCCESS(xsdk_text_open());
    tv.on = font && NT_SUCCESS(xsdk_present_open(XSDK_DISPLAY_720P, 2, 1, &tv.width, &tv.height));
    printf("screen: %s\n\n", tv.on ? "progress is on the TV" : "could not be opened; running without");
    fflush(stdout);

    for (int i = 0; i < CLIPS; i++) {
        tv.running = i;
        draw(NULL);
        draw(NULL);   /* both of the screen's buffers */
        Result *r = &now[i];
        double ms, p95, p95s[TIMED];
        decode(&clips[i], true, &ms, &p95, &r->sum, &r->frames);
        for (int t = 0; t < TIMED; t++) {
            uint32_t sum;
            int frames;
            decode(&clips[i], false, &r->passes[t], &p95s[t], &sum, &frames);
        }
        double sorted[TIMED];
        memcpy(sorted, r->passes, sizeof sorted);
        qsort(sorted, TIMED, sizeof sorted[0], compare_double);
        r->ms = sorted[TIMED / 2];
        for (int t = 0; t < TIMED; t++)
            if (r->passes[t] == r->ms)
                r->p95 = p95s[t];
        r->have = true;
        printf("%-26s %-32s %6.2f ms a frame (%5.1f fps), p95 %6.2f ms; passes", clips[i].name, clips[i].what, r->ms,
               r->ms > 0 ? 1000.0 / r->ms : 0.0, r->p95);
        for (int t = 0; t < TIMED; t++)
            printf(" %.2f", r->passes[t]);
        printf("; %d frames, picture %08x %s\n", r->frames, (unsigned)r->sum,
               r->sum == clips[i].sum ? "matches the Mac" : "MISMATCH");
        fflush(stdout);
    }
    tv.running = CLIPS;

#ifdef VERBENCH_NEXT
    /* The earlier version: its times for the next one to show beside its own. */
    FILE *f = fopen(PREV_RESULTS, "w");
    if (f) {
        fprintf(f, "version %s\n", VERBENCH_VERSION);
        for (int i = 0; i < CLIPS; i++)
            fprintf(f, "%s %.3f %.3f %08x %d\n", clips[i].key, now[i].ms, now[i].p95, (unsigned)now[i].sum,
                    now[i].frames);
        fclose(f);
    } else {
        printf("could not write %s: the next version will show its own times only\n", PREV_RESULTS);
    }
#else
    if (prev_version[0]) {
        printf("\n%-26s %18s %18s   %s\n", "", prev_version, VERBENCH_VERSION, "time a frame");
        for (int i = 0; i < CLIPS; i++) {
            if (!prev[i].have)
                continue;
            printf("%-26s %7.2f ms %5.1f fps %7.2f ms %5.1f fps   %+6.1f%%%s\n", clips[i].name, prev[i].ms,
                   prev[i].ms > 0 ? 1000.0 / prev[i].ms : 0.0, now[i].ms, now[i].ms > 0 ? 1000.0 / now[i].ms : 0.0,
                   prev[i].ms > 0 ? (now[i].ms - prev[i].ms) / prev[i].ms * 100.0 : 0.0,
                   prev[i].sum != now[i].sum ? "   THE TWO PICTURES DIFFER" : "");
        }
    }
#endif
    printf("\nverbench done\n");
    fflush(stdout);
#ifdef VERBENCH_NEXT
    draw("Done. The next version starts now.");
    draw("Done. The next version starts now.");
#else
    for (int left = 15; left > 0 && tv.on; left--) {   /* time to read the table */
        char status[80];
        snprintf(status, sizeof status, "Done. Back to the launcher in %d s.", left);
        draw(status);
        xsdk_thread_sleep(1000);
    }
#endif
    if (tv.on)
        xsdk_present_close();
    if (font)
        xsdk_text_close();
    if (gpu)
        xsdk_gpu_close();
#ifdef VERBENCH_NEXT
    devchain(VERBENCH_NEXT);   /* the newer version, then back to devlaunch */
#endif
    devreturn();
    return 0;
}
