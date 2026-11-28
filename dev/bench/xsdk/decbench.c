/*
 * decbench: how fast the console decodes 1080p streams shaped like Apollo/Sunshine's (High profile, P frames only,
 * 1 reference, 6 slices) at three bitrates, CABAC and CAVLC, deblocking on and skipped, each checked against FFmpeg
 * on the Mac. Also times copying a decoded frame into GPU textures. Runs headless, logs to decbench.log, and returns
 * to devlaunch when started from it.
 */
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/times.h>
#include <time.h>

#include <libavcodec/avcodec.h>
#include <libavutil/adler32.h>

#include "platform/devreturn.h"
#include "xsdk/gpu.h"
#include "xsdk/kernel.h"
#include "xsdk/present.h"
#include "xsdk/text.h"
#include "xsdk/texture.h"
#include "xsdk/thread.h"

extern const uint8_t cabac22_start[], cabac22_end[], cavlc22_start[], cavlc22_end[], cabac12_start[], cabac12_end[],
    cavlc12_start[], cavlc12_end[], cavlc5_start[], cavlc5_end[];
#ifdef DECBENCH_VMX
extern const uint8_t cavlc12s24_start[], cavlc12s24_end[], lean12s6_start[], lean12s6_end[], lean12s24_start[],
    lean12s24_end[], lean22s24_start[], lean22s24_end[], nvlean12s24_start[], nvlean12s24_end[], mpeg2_13_start[],
    mpeg2_13_end[], mpeg2_26_start[], mpeg2_26_end[], mid12s24_start[], mid12s24_end[], mid22s24_start[],
    mid22s24_end[], mpeg2_5_start[], mpeg2_5_end[];
#endif

/* The clips: one scene, 60 frames of 1080p30 with 6 slices, at three bitrates; each one's checksums decoded by FFmpeg
 * on the Mac (dev/bench/data, from dev/make_clips.sh). 1080p60 at 25 Mbit/s carries as many bits a frame as 1080p30
 * at 12.5, so the middle clips are a 1080p60 stream's frames.
 * Three checksums a clip, as deblocking has three ways to go: exact (edges between slices filtered too, which FFmpeg
 * does on one thread after the slices), fast (AV_CODEC_FLAG2_FAST, as the app decodes: each slice's thread filters
 * its own, edges between slices left alone), and skipped. */
typedef struct {
    const char *name;
    const uint8_t *start, *end;
    uint32_t checksum_exact, checksum_fast, checksum_skip;
    bool mpeg2;   /* an MPEG-2 elementary stream, not H.264 */
} Clip;
static const Clip clips[] = {
    { "CABAC 22.5 Mbps", cabac22_start, cabac22_end, 0xaf395430, 0x5bbf430a, 0xecfa8111 },
    { "CABAC 11.6 Mbps", cabac12_start, cabac12_end, 0x5e91c24b, 0xee883940, 0xf8b09897 },
    { "CAVLC 22.6 Mbps", cavlc22_start, cavlc22_end, 0x3aae36b1, 0x85c512ce, 0x736ed62b },
    { "CAVLC 11.5 Mbps", cavlc12_start, cavlc12_end, 0x4eebed01, 0x776728a2, 0xf22cd854 },
    { "CAVLC  5.4 Mbps", cavlc5_start, cavlc5_end, 0x6c9dec95, 0x22973151, 0xc5d3c8e0 },
#ifdef DECBENCH_VMX
    /* Streams that leave the console less to do (make_clips.sh). The 11.5 Mbit/s stream in 24 slices; then "lean"
     * streams, with no in-loop deblocking and whole-pixel motion: x264's ultrafast preset (Sunshine's software
     * encoder at "ultrafast"), and the 11.5 stream with only those two changes. A stream without deblocking
     * decodes to the same picture all three ways. */
    { "CAVLC 11.5, 24 slices", cavlc12s24_start, cavlc12s24_end, 0xddb90327, 0x347aa6d4, 0xf941aa8f },
    { "lean 11.4, 6 slices", lean12s6_start, lean12s6_end, 0x7ea19658, 0x7ea19658, 0x7ea19658 },
    { "lean 11.5, 24 slices", lean12s24_start, lean12s24_end, 0xb147096c, 0xb147096c, 0xb147096c },
    { "lean 22.6, 24 slices", lean22s24_start, lean22s24_end, 0x4387bf0a, 0x4387bf0a, 0x4387bf0a },
    { "nvlean 11.4, 24 slices", nvlean12s24_start, nvlean12s24_end, 0xbf867a24, 0xbf867a24, 0xbf867a24 },
    /* MPEG-2 as Sunshine's software encoder sends it (mpeg2_mode = 2): no deblocking, half-pixel motion, a slice
     * a macroblock row. */
    { "MPEG-2 13.4 Mbps", mpeg2_13_start, mpeg2_13_end, 0x34de5e07, 0x34de5e07, 0x34de5e07, true },
    { "MPEG-2 25.9 Mbps", mpeg2_26_start, mpeg2_26_end, 0xa85b4c17, 0xa85b4c17, 0xa85b4c17, true },
    /* "mid": x264's superfast preset with its fastdecode tune, 24 slices: no deblocking like the lean streams, but
     * sub-pixel motion and intra 4x4 and 8x8 blocks (Sunshine's software encoder at sw_preset = superfast,
     * sw_tune = fastdecode,zerolatency). */
    { "mid 11.4, 24 slices", mid12s24_start, mid12s24_end, 0x795e95e9, 0x795e95e9, 0x795e95e9 },
    { "mid 22.4, 24 slices", mid22s24_start, mid22s24_end, 0xcc3d2faa, 0xcc3d2faa, 0xcc3d2faa },
    /* MPEG-2 at the bits a frame of a 10 Mbit/s stream at 60 fps. */
    { "MPEG-2  5.6 Mbps", mpeg2_5_start, mpeg2_5_end, 0xf057eec0, 0xf057eec0, 0xf057eec0, true },
#endif
};

typedef struct {
    const char *name;
    int clip;
    int threads;
    bool skip_deblock;
    bool parse_only;   /* every macroblock parsed, none reconstructed: what reading the bitstream alone costs */
    bool no_mc;        /* everything but motion compensation: the difference is what a GPU MC pass takes over */
    uint32_t main_hw;
    uint32_t workers[6];
    int worker_count;
    bool chroma_c;     /* chroma prediction and deblocking in C, as before ppc/h264_xenon_vmx.h: the "before" timing */
    bool exact;        /* no AV_CODEC_FLAG2_FAST: edges between slices deblocked too, on one thread after the slices */
    int queue;         /* AVCodecContext.slices: with a frame's slice count, the threads take slices from one queue;
                          0 is FFmpeg's own way, a batch of as many slices as threads at a time */
    bool prof;         /* the decoder times its own parts (ff_xenon_prof), printed after the pass's line */
    bool large_pages;  /* malloc's big blocks (frames, the decoder's larger tables) on 64 KB pages, not 4 KB */
    int pitch, chroma_pitch;   /* pictures in physical memory with these row pitches, as the app lays them out for the
                                  GPU (2048 and 1024 at 1080p); 0: FFmpeg's own buffers, rows 1920 and 960 apart */
    int cr_offset;     /* with pitch: the third plane starts this many bytes into its memory */
    int tune;          /* ff_xenon_tune: the decoder's experiments, by bit (h264dec.h) */
    bool frame_threads;   /* threads decode whole frames, as for AirPlay (the phone sends one slice a frame) */
    bool waits;        /* frame threads: what the workers' time goes on (pthread_frame.c's counters) */
    bool plain;        /* no checksums: with frame threads the workers decode on while this thread sums a picture, so
                          taking that time off the clock (as avg does) flatters the pass; plain's avg is wall-clock */
} Pass;

/* "airplay" in the dev server's arguments: a phone's stream recorded by the app (aprecord=N), read from
 * airplay_record.log beside the .xex. Its checksums are compared with the first pass's, there being none from the
 * Mac. At most RECORDED_FRAMES of it, to keep each pass short. */
#define RECORDED -1
enum { RECORDED_FRAMES = 900 };
static Clip recorded = { "iPhone recording" };
static uint32_t recorded_checksum;

/* All passes as the app decodes now: 6 slice threads on the three cores. */
#define ALL_HW 6, false, false, false, 2, { 3, 4, 5, 0, 1 }, 5
#define ALL_HW_SKIP 6, true, false, false, 2, { 3, 4, 5, 0, 1 }, 5
#define ALL_HW_NO_MC 6, true, false, true, 2, { 3, 4, 5, 0, 1 }, 5
#define ALL_HW_PARSE 6, true, true, false, 2, { 3, 4, 5, 0, 1 }, 5
/* A clip's passes; with the AltiVec build, the first two again with chroma in C, for a before and after. */
#ifdef DECBENCH_VMX
#define CLIP(n) \
    { "deblock, chroma in C", n, ALL_HW, true }, { "deblock", n, ALL_HW }, \
    { "skip deblock, chroma in C", n, ALL_HW_SKIP, true }, { "skip deblock", n, ALL_HW_SKIP }, \
    { "no MC", n, ALL_HW_NO_MC }, { "PARSE ONLY", n, ALL_HW_PARSE }
#else
#define CLIP(n) \
    { "deblock", n, ALL_HW }, { "skip deblock", n, ALL_HW_SKIP }, { "no MC", n, ALL_HW_NO_MC }, \
    { "PARSE ONLY", n, ALL_HW_PARSE }
#endif
static const Pass passes[] = {
    CLIP(0), CLIP(1), CLIP(2), CLIP(3), CLIP(4),
#ifdef DECBENCH_VMX
    /* What deblocking costs when FFmpeg filters after the slices, on one thread (the app doesn't: it sets FAST). */
    { "deblock exact (1 thread)", 3, ALL_HW, .exact = true },
    /* 24 slices: six at a time as FFmpeg does it, then from a queue. */
    { "deblock, batches of 6", 5, ALL_HW }, { "deblock, queue", 5, ALL_HW, .queue = 24 },
    { "skip deblock, queue", 5, ALL_HW_SKIP, .queue = 24 },
    /* Lean streams: nothing skipped, the picture is the encoder's own. */
    { "all of it", 6, ALL_HW },
    { "all of it, queue", 7, ALL_HW, .queue = 24 }, { "no MC, queue", 7, ALL_HW_NO_MC, .queue = 24 },
    { "PARSE ONLY, queue", 7, ALL_HW_PARSE, .queue = 24 },
    { "all of it, queue", 8, ALL_HW, .queue = 24 },
    { "all of it, queue", 9, ALL_HW, .queue = 24 },
    /* MPEG-2: its 68 rows in 6 runs, one a thread, then in 24 runs from a queue. */
    { "all of it", 10, ALL_HW }, { "all of it, queue", 10, ALL_HW, .queue = 24 },
    { "all of it", 11, ALL_HW }, { "all of it, queue", 11, ALL_HW, .queue = 24 },
#endif
};

static uint64_t now_us(void);
static const void *kept_planes[3];   /* where the last frame's planes were, to see which memory they came from */

/* malloc's blocks of 256 KB and more come from here (xsdk's sbrk.c): on 4 KB pages, or 64 KB ones for a pass that
 * asks. The console's address translation holds few pages at once, so the page size decides how often it misses. */
void *__real___xsdk_heap_map(size_t size_bytes);
static bool large_pages;
static unsigned large_page_blocks, large_page_failures;

void *__wrap___xsdk_heap_map(size_t size_bytes)
{
    if (large_pages) {
        void *base = NULL;
        uint32_t bytes = ((uint32_t)size_bytes + 0xFFFF) & ~0xFFFFu;
        if (NT_SUCCESS(NtAllocateVirtualMemory(&base, &bytes, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES,
                                               PAGE_READWRITE, 0))) {
            large_page_blocks++;
            return base;
        }
        large_page_failures++;
    }
    return __real___xsdk_heap_map(size_bytes);
}

#ifdef DECBENCH_VMX
/* "tune" in the dev server's arguments runs these instead: the streams the app plays, with the decoder timing its
 * own parts, then with each of its experiments switched on. */
#define LEAN12 7
#define LEAN22 8
#define NVLEAN 9
#define NORMAL24 5
#define MID12 12
#define MID22 13
#define SIX ALL_HW, .queue = 24
#define ONE 1, false, false, false, 2, { 0 }, 0
#define AS_APP .pitch = 2048, .chroma_pitch = 1024
#define SPREAD .pitch = 2304, .chroma_pitch = 1280
/* The app's layout since 2026-11-25: rows 2304 and 1280 bytes apart, the third plane a page into its memory. */
#define APP_NOW .pitch = 2304, .chroma_pitch = 1280, .cr_offset = 4096
/* The decoder as the app runs it (ff_xenon_tune's default), against FFmpeg's stock paths in FFmpeg's own buffers. */
/* H.264's part of it: the MPEG-2 passes below switch MPEG-2's three on one after another. */
#define NOW 8 | 32 | 64 | 128 | 768
static const Pass tune_passes[] = {
    { "PROFILE, 1 thr, as the app", LEAN12, ONE, .prof = true, .tune = NOW, APP_NOW },
    { "PROFILE, 6 thr, as the app", LEAN12, SIX, .prof = true, .tune = NOW, APP_NOW },
    { "PROFILE, 6 thr, as the app", LEAN22, SIX, .prof = true, .tune = NOW, APP_NOW },
    { "PROFILE, 6 thr, as the app", MID12, SIX, .prof = true, .tune = NOW, APP_NOW },
    { "PROFILE, 6 thr, as the app", NORMAL24, SIX, .prof = true, .tune = NOW, APP_NOW },
    { "stock", LEAN12, SIX }, { "as the app", LEAN12, SIX, .tune = NOW, APP_NOW },
    { "stock", LEAN22, SIX }, { "as the app", LEAN22, SIX, .tune = NOW, APP_NOW },
    { "stock", NVLEAN, SIX }, { "as the app", NVLEAN, SIX, .tune = NOW, APP_NOW },
    { "stock", MID12, SIX }, { "as the app", MID12, SIX, .tune = NOW, APP_NOW },
    { "stock", MID22, SIX }, { "as the app", MID22, SIX, .tune = NOW, APP_NOW },
    { "stock", NORMAL24, SIX }, { "as the app", NORMAL24, SIX, .tune = NOW, APP_NOW },
    { "as the app, skip deblock", NORMAL24, ALL_HW_SKIP, .queue = 24, .tune = NOW, APP_NOW },
};

/* "airplay" runs these on the recording: as the app decodes it (6 frame threads, one on each hardware thread, the
 * feeding thread beside the network's), then on one thread with the decoder timing its own parts, then the app's
 * way with each of its H.264 experiments (ff_xenon_tune) left out in turn, and none of them. */
#define FRAMES(n) n, false, false, false, 1, { 2, 3, 4, 5, 0, 1 }, 6, .frame_threads = true
/* 2026-11-26: what the motion compensation still done in C costs (FFmpeg's AltiVec covers 16x16 luma and 8-wide
 * chroma only): the decoder's TEST bits skip 8x8 luma (0x2000), 4x4 luma (0x4000) and chroma narrower than 8
 * (0x8000); the picture is then wrong, the time saved is the most vector code could win. */
#define SKIP8 0x2000
#define SKIP4 0x4000
#define SKIPC 0x8000
/* 2026-11-26, deblocking: the decoder's TEST bits skip the luma intra filter (0x10000), the normal luma filter
 * (0x20000) and chroma's (0x40000); skipping deblocking altogether also skips deciding the edges' strengths, so the
 * difference between the last two is what that bookkeeping costs. */
#define SKIP_LI 0x10000
#define SKIP_L 0x20000
#define SKIP_CH 0x40000
static const Pass airplay_passes[] = {
    /* Six frame threads: summed once, for the pictures' checksum the other passes are held to; then plain, timed by
     * the wall clock (the summed pass's avg leaves the checksums' time out while the other threads decode on). */
    { "6 frame thr, summed", RECORDED, FRAMES(6), .tune = NOW, APP_NOW },
    { "6 frame threads (the app)", RECORDED, FRAMES(6), .tune = NOW, APP_NOW, .plain = true },
    { "1 thr", RECORDED, ONE, .tune = NOW, APP_NOW },
    { "1 thr, skip deblock", RECORDED, 1, true, false, false, 2, { 0 }, 0, .tune = NOW, APP_NOW },
    { "1 thr, no small-block MC", RECORDED, ONE, .tune = NOW | SKIP8 | SKIP4 | SKIPC, APP_NOW },
    { "1 thr, no MC", RECORDED, 1, true, false, true, 2, { 0 }, 0, .tune = NOW, APP_NOW },
    { "1 thr, PARSE ONLY", RECORDED, 1, true, true, false, 2, { 0 }, 0, .tune = NOW, APP_NOW },
};

/* "airplay threads", 2026-11-26: more frame threads than the six hardware threads. A worker waiting for the rows
 * of the picture it predicts from leaves its hardware thread idle; a seventh or eighth could use the gap, at a
 * frame more of delay each (FFmpeg hands a picture back threads - 1 frames after it went in). The extra workers go
 * round the same list of hardware threads again: the seventh on hw 2, the eighth on hw 3, and so on. */
/* The hardware threads come in pairs, a core each: 0 and 1, 2 and 3, 4 and 5. The feeding thread is on hw 1. */
#define FRAMES_ON(n, ...) n, false, false, false, 1, { __VA_ARGS__ }, n, .frame_threads = true
static const Pass thread_passes[] = {
    /* 2026-11-26, first run: 6: 19.6 ms; 7: 24.1; 8: 25.9; 9: 24.5; 10: 24.5; 12: 22.7 (8's pictures the same as
     * 6's). Now fewer than six, and where they sit: a core to itself, or two workers sharing one. All timed plain,
     * by the wall clock. */
    { "6 frame threads (the app)", RECORDED, FRAMES(6), .tune = NOW, APP_NOW, .plain = true },
    { "5: hw 2,3,4,5,0", RECORDED, FRAMES_ON(5, 2, 3, 4, 5, 0), .tune = NOW, APP_NOW, .plain = true },
    { "4: hw 2,3,4,5 (two cores)", RECORDED, FRAMES_ON(4, 2, 3, 4, 5), .tune = NOW, APP_NOW, .plain = true },
    { "4: hw 0,2,4,5 (three cores)", RECORDED, FRAMES_ON(4, 0, 2, 4, 5), .tune = NOW, APP_NOW, .plain = true },
    { "3: hw 2,3,4 (the app's 3)", RECORDED, FRAMES_ON(3, 2, 3, 4), .tune = NOW, APP_NOW, .plain = true },
    { "3: hw 0,2,4 (a core each)", RECORDED, FRAMES_ON(3, 0, 2, 4), .tune = NOW, APP_NOW, .plain = true },
    { "2: hw 2,4 (a core each)", RECORDED, FRAMES_ON(2, 2, 4), .tune = NOW, APP_NOW, .plain = true },
    { "6 frame threads again", RECORDED, FRAMES(6), .tune = NOW, APP_NOW, .plain = true },
};

/* "airplay profile", 2026-11-26: where the recorded clip's time goes that the passes above don't show. The frame
 * threads' time (decoding, blocked on the picture before, waiting for a frame), for six workers and for three with a
 * core each; and one thread with the decoder timing its own parts: CABAC's macroblock headers apart from its
 * coefficients, with the bytes of the stream each reads. */
/* The decoder as the app runs it today: h264_mb.c's ff_xenon_tune default (2026-11-29). */
#define APP_TUNE (8 | 32 | 64 | 128 | 768 | 1024 | 2048 | 4096 | 0x400000 | 0x2000000 | 0x4000000 | 0x8000000 | \
                  0x10000000 | 0x20000000 | 0x40000000 | 16 | 0x80000)
static const Pass profile_passes[] = {
    { "6 frame threads (the app)", RECORDED, FRAMES(6), .tune = APP_TUNE, APP_NOW, .plain = true },
    { "6 frame thr, waits timed", RECORDED, FRAMES(6), .tune = APP_TUNE, APP_NOW, .plain = true, .waits = true },
    { "3: hw 0,2,4, waits timed", RECORDED, FRAMES_ON(3, 0, 2, 4), .tune = APP_TUNE, APP_NOW, .plain = true, .waits = true },
    { "1 thr", RECORDED, ONE, .tune = APP_TUNE, APP_NOW, .plain = true },
    { "PROFILE, 1 thr", RECORDED, ONE, .prof = true, .tune = APP_TUNE, APP_NOW, .plain = true },
    { "PROFILE, 1 thr, 1080p CABAC", 1 /* CABAC 11.6 */, ONE, .prof = true, .tune = APP_TUNE, APP_NOW, .plain = true },
};

/* "airplay blocked", 2026-11-26: the fifth of the six workers' time spent blocked on the picture before (profile
 * above: 23.8 of 118.9 ms a frame). What moves it: which workers share a core (frames next to each other, as now,
 * so that a blocked worker leaves the core to the one it waits for; or three frames apart); and how fast the
 * workers would be with nothing to wait for (no motion compensation: no picture, no waits) or less to do before a
 * row is ready for the next frame (deblocking skipped: a wrong picture). */
#define FRAMES_DO(n, skip, parse, nomc) n, skip, parse, nomc, 1, { 2, 3, 4, 5, 0, 1 }, 6, .frame_threads = true
static const Pass blocked_passes[] = {
    { "6: neighbours share a core", RECORDED, FRAMES(6), .tune = NOW, APP_NOW, .plain = true, .waits = true },
    { "6: 3 frames apart share", RECORDED, FRAMES_ON(6, 2, 4, 0, 3, 5, 1), .tune = NOW, APP_NOW, .plain = true,
      .waits = true },
    { "6: skip deblock (wrong pic)", RECORDED, FRAMES_DO(6, true, false, false), .tune = NOW, APP_NOW, .plain = true,
      .waits = true },
    { "6: no MC (nothing to wait)", RECORDED, FRAMES_DO(6, true, false, true), .tune = NOW, APP_NOW, .plain = true,
      .waits = true },
    { "6: parse only", RECORDED, FRAMES_DO(6, true, true, false), .tune = NOW, APP_NOW, .plain = true, .waits = true },
    { "6: neighbours, again", RECORDED, FRAMES(6), .tune = NOW, APP_NOW, .plain = true, .waits = true },
};

/* "airplay xdbk", 2026-11-26: cross-thread deblocking (ff_xenon_tune's 0x100000; h264_slice.c). A frame's rows are
 * filtered by the thread waiting for them, the next frame's, in place of its owner. First summed, to see the
 * pictures are the same on the console as without it; then timed plain, with the workers' time. */
#define XDBK 0x100000
#define XDBK_ALL 0x200000   /* TEST: every row left to the next frame's thread, asleep for it or not */
#define APART 2, 4, 0, 3, 5, 1   /* frames three apart share a core; as the app has it, neighbours do */
static const Pass xdbk_passes[] = {
    /* 2026-11-26, neighbours sharing a core (the app): without 19.7 ms; rows left to sleeping threads only 20.3;
     * every row left 19.8. Pictures the same each way (0241b164). A thread asleep for the frame before sits on
     * that frame's own core, which the frame before then has to itself: waking it to help takes the half back.
     * So here with frames three apart sharing a core, where the helper is on another core. */
    { "6 thr, summed", RECORDED, FRAMES(6), .tune = NOW, APP_NOW },
    { "apart + cross, summed", RECORDED, FRAMES_ON(6, APART), .tune = NOW | XDBK, APP_NOW },
    { "6 neighbours (the app)", RECORDED, FRAMES(6), .tune = NOW, APP_NOW, .plain = true, .waits = true },
    { "6 apart", RECORDED, FRAMES_ON(6, APART), .tune = NOW, APP_NOW, .plain = true, .waits = true },
    { "6 apart + cross (sleepers)", RECORDED, FRAMES_ON(6, APART), .tune = NOW | XDBK, APP_NOW, .plain = true,
      .waits = true },
    { "6 apart + cross (every row)", RECORDED, FRAMES_ON(6, APART), .tune = NOW | XDBK | XDBK_ALL, APP_NOW,
      .plain = true, .waits = true },
    { "6 neighbours + cross (every)", RECORDED, FRAMES(6), .tune = NOW | XDBK | XDBK_ALL, APP_NOW, .plain = true,
      .waits = true },
    { "6 apart, again", RECORDED, FRAMES_ON(6, APART), .tune = NOW, APP_NOW, .plain = true, .waits = true },
    { "6 neighbours, again", RECORDED, FRAMES(6), .tune = NOW, APP_NOW, .plain = true, .waits = true },
};

/* Tried and taken out, 2026-11-26 (one thread 59.3 ms a frame, six 19.5):
 * - Is motion compensation waiting for memory? Blocks read from where they are in the reference instead of where
 *   their motion vectors point (a TEST bit, the fraction kept so the same filters ran): 58.4 ms and 19.0. No.
 * - mc_part's nineteen arguments, eleven through the stack, repacked into eight in registers: 59.3 and 19.5, no
 *   change. The "1,800 cycles a block outside the pixel functions" the profile shows is the profile's own six
 *   clock reads and counters a block. Trust a pass's time against another's, not the profile's small parts. */
/* "airplay head": the one-thread profile alone, to tune the macroblock headers and motion's overhead by. */
static const Pass head_passes[] = {
    { "6 frame threads (the app)", RECORDED, FRAMES(6), .tune = NOW, APP_NOW, .plain = true },
    { "1 thr", RECORDED, ONE, .tune = NOW, APP_NOW, .plain = true },
    { "PROFILE, 1 thr", RECORDED, ONE, .prof = true, .tune = NOW, APP_NOW, .plain = true },
    { "6 frame threads, again", RECORDED, FRAMES(6), .tune = NOW, APP_NOW, .plain = true },
};

/* "airplay deblock", 2026-11-26: deblocking a macroblock at a time in vector code (ff_xenon_tune's 0x400000;
 * h264_loopfilter.c, ppc/h264_xenon_deblock.h) against FFmpeg's way, an edge a call, which cost some 12,000 cycles a
 * macroblock. The 1080p streams as the app decodes them (six slice threads), then the recorded phone's stream with
 * six frame threads and with one. "Strengths only" decides every edge's strength and filters nothing (a wrong
 * picture): against "skip deblock" it is the new bookkeeping's cost, against the full pass the filters'. */
#define XDB 0x400000
#define XDB_NONE 0x800000
#define CABAC12 1
#define ONE_SKIP 1, true, false, false, 2, { 0 }, 0
static const Pass deblock_passes[] = {
    { "CAVLC: an edge a call", NORMAL24, SIX, .tune = NOW, APP_NOW },
    { "CAVLC: by macroblock", NORMAL24, SIX, .tune = NOW | XDB, APP_NOW },
    { "CAVLC: strengths only", NORMAL24, SIX, .tune = NOW | XDB | XDB_NONE, APP_NOW },
    { "CAVLC: skip deblock", NORMAL24, ALL_HW_SKIP, .queue = 24, .tune = NOW, APP_NOW },
    { "CABAC: an edge a call", CABAC12, ALL_HW, .tune = NOW, APP_NOW },
    { "CABAC: by macroblock", CABAC12, ALL_HW, .tune = NOW | XDB, APP_NOW },
    { "6 frame thr, edge, summed", RECORDED, FRAMES(6), .tune = NOW, APP_NOW },
    { "6 frame thr, by MB, summed", RECORDED, FRAMES(6), .tune = NOW | XDB, APP_NOW },
    { "6 frame thr: an edge a call", RECORDED, FRAMES(6), .tune = NOW, APP_NOW, .plain = true },
    { "6 frame thr: by macroblock", RECORDED, FRAMES(6), .tune = NOW | XDB, APP_NOW, .plain = true },
    { "1 thr: an edge a call", RECORDED, ONE, .tune = NOW, APP_NOW, .plain = true },
    { "1 thr: by macroblock", RECORDED, ONE, .tune = NOW | XDB, APP_NOW, .plain = true },
    { "1 thr: strengths only", RECORDED, ONE, .tune = NOW | XDB | XDB_NONE, APP_NOW, .plain = true },
    { "1 thr: skip deblock", RECORDED, ONE_SKIP, .tune = NOW, APP_NOW, .plain = true },
    { "6 frame thr: edge, again", RECORDED, FRAMES(6), .tune = NOW, APP_NOW, .plain = true },
    { "6 frame thr: by MB, again", RECORDED, FRAMES(6), .tune = NOW | XDB, APP_NOW, .plain = true },
};

/* "airplay mc", 2026-11-26: is motion compensation's time the pixel functions' arithmetic, or memory? A profiled
 * pass counts how often the stream calls each luma function (by block size and quarter-pixel position) and each
 * chroma one; mc_costs then times every one of them alone, on a few rows that stay in the cache, with the app's row
 * pitch. Calls times cycles is what the arithmetic alone would take a frame; the profile's luma and chroma time is
 * what it takes in the decoder. */
static const Pass mc_passes[] = {
    { "1 thr", RECORDED, ONE, .tune = NOW | XDB, APP_NOW, .plain = true },
    { "PROFILE, 1 thr", RECORDED, ONE, .prof = true, .tune = NOW | XDB, APP_NOW, .plain = true },
};

/* "airplay memory", 2026-11-26: "airplay mc" found motion compensation's calls take about twice in the decoder
 * what they take alone in the cache. Is it the reference picture's memory, the written picture's, or neither?
 * "Reference in the cache" reads every block from one small window of the reference (a wrong picture). Then what
 * the decoder asks for ahead (h264_mb_template.c): the reference's lines (as now), the written picture's too, the
 * written picture's alone, nothing. One thread, then the six frame threads. */
#define BASE (8 | 32 | 64 | XDB)
#define REF_HOT 0x1000000
static const Pass memory_passes[] = {
    { "1: as now (reference ahead)", RECORDED, ONE, .tune = BASE | 128 | 768, APP_NOW, .plain = true },
    { "1: reference in the cache", RECORDED, ONE, .tune = BASE | 128 | 768 | REF_HOT, APP_NOW, .plain = true },
    { "1: both pictures ahead", RECORDED, ONE, .tune = BASE | 128, APP_NOW, .plain = true },
    { "1: written picture ahead", RECORDED, ONE, .tune = BASE | 128 | 512, APP_NOW, .plain = true },
    { "1: FFmpeg's own prefetch", RECORDED, ONE, .tune = BASE, APP_NOW, .plain = true },
    { "6: as now (reference ahead)", RECORDED, FRAMES(6), .tune = BASE | 128 | 768, APP_NOW, .plain = true },
    { "6: reference in the cache", RECORDED, FRAMES(6), .tune = BASE | 128 | 768 | REF_HOT, APP_NOW, .plain = true },
    { "6: both pictures ahead", RECORDED, FRAMES(6), .tune = BASE | 128, APP_NOW, .plain = true },
    { "6: written picture ahead", RECORDED, FRAMES(6), .tune = BASE | 128 | 512, APP_NOW, .plain = true },
    { "6: FFmpeg's own prefetch", RECORDED, FRAMES(6), .tune = BASE, APP_NOW, .plain = true },
    { "6: as now, again", RECORDED, FRAMES(6), .tune = BASE | 128 | 768, APP_NOW, .plain = true },
};

static bool load_recording(void)
{
    FILE *f = fopen("airplay_record.h264", "rb");   /* sent by the dev server (build/airplay) */
    if (!f)
        f = fopen("airplay_record.log", "rb");   /* or as the app left it */
    if (!f) {
        printf("airplay: no airplay_record.log beside the .xex (record one with the app's aprecord=N)\n");
        return false;
    }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = malloc((size_t)size + AV_INPUT_BUFFER_PADDING_SIZE);
    const size_t got = data ? fread(data, 1, (size_t)size, f) : 0;
    fclose(f);
    if (!data || got != (size_t)size) {
        printf("airplay: reading airplay_record.log failed\n");
        return false;
    }
    memset(data + size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    recorded.start = data;
    recorded.end = data + size;
    printf("airplay: the recording, %ld bytes; the first %d frames of it a pass\n\n", size, RECORDED_FRAMES);
    return true;
}

/* "tune mpeg2" runs these: MPEG-2 at three bitrates, with the decoder timing its own parts (libavcodec/xenon_mpeg.h)
 * and its steps of 2026-11-25 switched on one after another (ff_xenon_tune's bits 1024, 2048 and 4096). */
#define M5 14
#define M13 10
#define M26 11
#define COPIES 1024
#define SHORTCUT 2048   /* a block of one coefficient without the transform */
#define TRANSFORM 4096  /* the transform in vector floats */
#define MPEG2_CLIP(n) \
    { "PROFILE, 1 thr, vector copies", n, ONE, .prof = true, .tune = NOW | COPIES, APP_NOW }, \
    { "PROFILE, 1 thr, + shortcut", n, ONE, .prof = true, .tune = NOW | COPIES | SHORTCUT, APP_NOW }, \
    { "PROFILE, 1 thr, + transform", n, ONE, .prof = true, .tune = NOW | COPIES | TRANSFORM, APP_NOW }, \
    { "PROFILE, 1 thr, + both", n, ONE, .prof = true, .tune = NOW | COPIES | SHORTCUT | TRANSFORM, APP_NOW }, \
    { "C copies (before)", n, SIX, .tune = NOW, APP_NOW }, \
    { "vector copies", n, SIX, .tune = NOW | COPIES, APP_NOW }, \
    { "+ shortcut", n, SIX, .tune = NOW | COPIES | SHORTCUT, APP_NOW }, \
    { "+ transform", n, SIX, .tune = NOW | COPIES | TRANSFORM, APP_NOW }, \
    { "+ both", n, SIX, .tune = NOW | COPIES | SHORTCUT | TRANSFORM, APP_NOW }, \
    { "PROFILE, 6 thr, + both", n, SIX, .prof = true, .tune = NOW | COPIES | SHORTCUT | TRANSFORM, APP_NOW }
static const Pass mpeg2_passes[] = { MPEG2_CLIP(M5), MPEG2_CLIP(M13), MPEG2_CLIP(M26) };

/* "tune order", 2026-11-27: a frame's 24 slices taken from the queue largest first (ff_xenon_tune's 0x4000000,
 * h264_slice.c) against the stream's order, in which the frame ends with whichever slices come last, each alone on
 * its thread while the others have nothing left (16% of six threads' time in a 2026-11-25 profile). The profiled
 * passes print how many threads were busy on average and when each slice started and ended. */
#define LARGEST 0x4000000
#define ORDER(n) \
    { "6 thr, the stream's order", n, SIX, .tune = NOW | XDB, APP_NOW }, \
    { "6 thr, largest first", n, SIX, .tune = NOW | XDB | LARGEST, APP_NOW }, \
    { "6 thr, stream's order, again", n, SIX, .tune = NOW | XDB, APP_NOW }, \
    { "6 thr, largest first, again", n, SIX, .tune = NOW | XDB | LARGEST, APP_NOW }
static const Pass order_passes[] = {
    ORDER(NORMAL24), ORDER(MID22), ORDER(LEAN22),
    { "PROFILE, the stream's order", NORMAL24, SIX, .prof = true, .tune = NOW | XDB, APP_NOW },
    { "PROFILE, largest first", NORMAL24, SIX, .prof = true, .tune = NOW | XDB | LARGEST, APP_NOW },
    { "PROFILE, the stream's order", MID22, SIX, .prof = true, .tune = NOW | XDB, APP_NOW },
    { "PROFILE, largest first", MID22, SIX, .prof = true, .tune = NOW | XDB | LARGEST, APP_NOW },
};

/* "tune idct8", 2026-11-27: the 8x8 transform's rows added to the picture without loading back what was just
 * stored, and its rounding added in the vector (ff_xenon_tune's 0x8000000, ppc/h264dsp.c); FFmpeg's code waits for
 * a store nine times a block. x264 streams with 8x8dct use it for most intra blocks and many inter ones. */
#define IDCT8 0x8000000
/* With it, the deblocking shortcut for a 16x16 block without coefficients among its like (0x10000000,
 * h264_loopfilter.c): no strength can be other than 0, found out without working the strengths out. */
#define CALM 0x10000000
#define IDCT8_PASSES(n, hw) \
    { "as it was", n, hw, .tune = NOW | XDB | LARGEST, APP_NOW }, \
    { "8x8 rows stored once", n, hw, .tune = NOW | XDB | LARGEST | IDCT8, APP_NOW }, \
    { "and the calm-MB shortcut", n, hw, .tune = NOW | XDB | LARGEST | IDCT8 | CALM, APP_NOW }, \
    { "as it was, again", n, hw, .tune = NOW | XDB | LARGEST, APP_NOW }, \
    { "both, again", n, hw, .tune = NOW | XDB | LARGEST | IDCT8 | CALM, APP_NOW }
static const Pass idct8_passes[] = {
    IDCT8_PASSES(NORMAL24, SIX), IDCT8_PASSES(MID22, SIX), IDCT8_PASSES(CABAC12, ALL_HW),
};

/* "tune mpeg2 direct", 2026-11-27: MPEG-2's 16x16 frame prediction done directly (ff_xenon_tune's 0x2000000,
 * mpegvideo_dec.c) against FFmpeg's general motion code; and with every block read from a window of the reference
 * that stays in the cache (0x1000000, a wrong picture), for what waiting for the reference's memory costs. */
#define MPEG_NOW (NOW | COPIES | SHORTCUT | TRANSFORM)
#define MPEG_DIRECT 0x2000000
#define MPEG_REF_HOT 0x1000000
#define MPEG2_DIRECT(n) \
    { "6 thr, FFmpeg's motion code", n, SIX, .tune = MPEG_NOW, APP_NOW }, \
    { "6 thr, direct", n, SIX, .tune = MPEG_NOW | MPEG_DIRECT, APP_NOW }, \
    { "6 thr, direct, ref in cache", n, SIX, .tune = MPEG_NOW | MPEG_DIRECT | MPEG_REF_HOT, APP_NOW }, \
    { "1 thr, FFmpeg's motion code", n, ONE, .tune = MPEG_NOW, APP_NOW }, \
    { "1 thr, direct", n, ONE, .tune = MPEG_NOW | MPEG_DIRECT, APP_NOW }, \
    { "1 thr, direct, ref in cache", n, ONE, .tune = MPEG_NOW | MPEG_DIRECT | MPEG_REF_HOT, APP_NOW }, \
    { "6 thr, FFmpeg's, again", n, SIX, .tune = MPEG_NOW, APP_NOW }, \
    { "6 thr, direct, again", n, SIX, .tune = MPEG_NOW | MPEG_DIRECT, APP_NOW }
static const Pass mpeg2_direct_passes[] = { MPEG2_DIRECT(M5), MPEG2_DIRECT(M13), MPEG2_DIRECT(M26) };

/* "tune mpeg2 reader", 2026-11-29: a macroblock's syntax read with the bit position held in a register throughout
 * (ff_xenon_tune's 0x20000000, mpeg12dec.c) against FFmpeg's way, which stores it and loads it back at every read.
 * The rest as the app decodes today. */
#define MPEG_READER 0x20000000
#define MPEG_COEFS 0x40000000
#define MPEG_TODAY (APP_TUNE & ~MPEG_READER & ~MPEG_COEFS)
#define MPEG2_READER(n) \
    { "6 thr, FFmpeg's reader", n, SIX, .tune = MPEG_TODAY, APP_NOW }, \
    { "6 thr, position in a register", n, SIX, .tune = MPEG_TODAY | MPEG_READER, APP_NOW }, \
    { "1 thr, FFmpeg's reader", n, ONE, .tune = MPEG_TODAY, APP_NOW }, \
    { "1 thr, position in a register", n, ONE, .tune = MPEG_TODAY | MPEG_READER, APP_NOW }, \
    { "PROFILE, 1 thr, FFmpeg's", n, ONE, .prof = true, .tune = MPEG_TODAY, APP_NOW }, \
    { "PROFILE, 1 thr, register", n, ONE, .prof = true, .tune = MPEG_TODAY | MPEG_READER, APP_NOW }, \
    { "6 thr, FFmpeg's, again", n, SIX, .tune = MPEG_TODAY, APP_NOW }, \
    { "6 thr, register, again", n, SIX, .tune = MPEG_TODAY | MPEG_READER, APP_NOW }
static const Pass mpeg2_reader_passes[] = { MPEG2_READER(M5), MPEG2_READER(M13), MPEG2_READER(M26) };

/* "tune mpeg2 coefs", 2026-11-29: an inter block's coefficients by a table of the next 10 bits (ff_xenon_tune's
 * 0x40000000, mpeg12dec.c) against FFmpeg's loop, both with the reader's position in a register. Run 368: 3% less
 * at 25.9 Mbit/s, 2.5% at 13.4, nothing at 5.6; the bit position's shift as a multiply by 2^n was a little slower
 * (taken out). The profiled passes split the reading of the bitstream: coefficients of inter and intra blocks,
 * clearing the blocks, the rest (macroblock headers, motion vectors). */
#define MPEG2_COEFS(n) \
    { "6 thr, FFmpeg's loop", n, SIX, .tune = MPEG_TODAY | MPEG_READER, APP_NOW }, \
    { "6 thr, table", n, SIX, .tune = MPEG_TODAY | MPEG_READER | MPEG_COEFS, APP_NOW }, \
    { "PROFILE, 1 thr, FFmpeg's", n, ONE, .prof = true, .tune = MPEG_TODAY | MPEG_READER, APP_NOW }, \
    { "PROFILE, 1 thr, table", n, ONE, .prof = true, .tune = MPEG_TODAY | MPEG_READER | MPEG_COEFS, APP_NOW }
static const Pass mpeg2_coef_passes[] = { MPEG2_COEFS(M5), MPEG2_COEFS(M13), MPEG2_COEFS(M26) };

/* "tune mpeg2 residual", 2026-11-29: a macroblock's blocks cleared with vector stores (ff_xenon_tune's bit 16,
 * ppc/blockdsp.c) instead of dcbz128 or memset by where they happen to start; and the transform with one multiply
 * a product in the passes whose inputs are within +-282 (0x80000, ppc/mpeg_xenon_vmx.h). Against today. */
#define MPEG_CLEAR 16
#define MPEG_SMALL 0x80000
#define MPEG2_RESIDUAL(n) \
    { "6 thr, today", n, SIX, .tune = APP_TUNE, APP_NOW }, \
    { "6 thr, vector clear", n, SIX, .tune = APP_TUNE | MPEG_CLEAR, APP_NOW }, \
    { "6 thr, one-multiply IDCT", n, SIX, .tune = APP_TUNE | MPEG_SMALL, APP_NOW }, \
    { "6 thr, both", n, SIX, .tune = APP_TUNE | MPEG_CLEAR | MPEG_SMALL, APP_NOW }, \
    { "PROFILE, 1 thr, today", n, ONE, .prof = true, .tune = APP_TUNE, APP_NOW }, \
    { "PROFILE, 1 thr, both", n, ONE, .prof = true, .tune = APP_TUNE | MPEG_CLEAR | MPEG_SMALL, APP_NOW }, \
    { "6 thr, today, again", n, SIX, .tune = APP_TUNE, APP_NOW }, \
    { "6 thr, both, again", n, SIX, .tune = APP_TUNE | MPEG_CLEAR | MPEG_SMALL, APP_NOW }
static const Pass mpeg2_residual_passes[] = { MPEG2_RESIDUAL(M5), MPEG2_RESIDUAL(M13), MPEG2_RESIDUAL(M26) };

/* What memory alone costs a frame of whole-pixel motion compensation: every macroblock of a 1080p frame copied from
 * one picture to another as the decoder does it (16 rows of 16 luma bytes, 8 rows of 8 for each chroma plane, in
 * raster order), with the pictures in memory of each kind, with and without prefetching; and the same copy on one
 * macroblock over and over, which is the code's cost without the memory's. */
enum { MT_W = 1920, MT_H = 1088, MT_LUMA = MT_W * MT_H, MT_BYTES = MT_LUMA * 3 / 2, MT_ROUNDS = 12 };

static __attribute__((noinline)) void copy_frame(uint8_t *dst, const uint8_t *src, int prefetch, bool hot)
{
    for (int my = 0; my < MT_H / 16; my++)
        for (int mx = 0; mx < MT_W / 16; mx++) {
            const int x = hot ? 0 : mx * 16, y = hot ? 0 : my * 16;
            const uint32_t *s = (const uint32_t *)(src + y * MT_W + x);
            uint32_t *d = (uint32_t *)(dst + y * MT_W + x);
            if (prefetch && !(mx & 7))   /* a cache line is 128 bytes: 8 macroblocks' worth of each row */
                for (int r = 0; r < 16; r++) {
                    __asm__ volatile("dcbt 0,%0" : : "r"((const uint8_t *)s + r * MT_W + prefetch));
                    __asm__ volatile("dcbtst 0,%0" : : "r"((const uint8_t *)d + r * MT_W + prefetch));
                }
            for (int r = 0; r < 16; r++, s += MT_W / 4, d += MT_W / 4) {
                d[0] = s[0];
                d[1] = s[1];
                d[2] = s[2];
                d[3] = s[3];
            }
            for (int plane = 0; plane < 2; plane++) {
                const size_t at = MT_LUMA + plane * (MT_LUMA / 4) + (y / 2) * (MT_W / 2) + x / 2;
                const uint32_t *cs = (const uint32_t *)(src + at);
                uint32_t *cd = (uint32_t *)(dst + at);
                if (prefetch && !(mx & 15))
                    for (int r = 0; r < 8; r++) {
                        __asm__ volatile("dcbt 0,%0" : : "r"((const uint8_t *)cs + r * (MT_W / 2) + prefetch));
                        __asm__ volatile("dcbtst 0,%0" : : "r"((const uint8_t *)cd + r * (MT_W / 2) + prefetch));
                    }
                for (int r = 0; r < 8; r++, cs += MT_W / 8, cd += MT_W / 8) {
                    cd[0] = cs[0];
                    cd[1] = cs[1];
                }
            }
        }
}

static void memory_test(const char *name, uint8_t *a, uint8_t *b)
{
    if (!a || !b) {
        printf("  %-34s not available\n", name);
        return;
    }
    memset(a, 1, MT_BYTES);
    memset(b, 2, MT_BYTES);
    static const struct {
        const char *name;
        int prefetch;
        bool hot;
    } ways[] = { { "one MB over and over", 0, true }, { "frame", 0, false }, { "frame, prefetch 128 ahead", 128, false },
                 { "frame, prefetch 256 ahead", 256, false } };
    printf("  %-34s at %p:", name, (void *)a);
    for (unsigned w = 0; w < sizeof ways / sizeof ways[0]; w++) {
        const uint64_t t0 = now_us();
        for (int round = 0; round < MT_ROUNDS; round++)   /* each frame is copied from the last one written */
            copy_frame(round & 1 ? a : b, round & 1 ? b : a, ways[w].prefetch, ways[w].hot);
        const double cycles = (double)(now_us() - t0) * 3200.0 / (MT_ROUNDS * (MT_W / 16) * (MT_H / 16));
        printf("  %s %.0f", ways[w].name, cycles);
    }
    printf("  (cycles a macroblock)\n");
    fflush(stdout);
}

static void memory_tests(void)
{
    xsdk_thread_move(2);
    printf("Copying a 1080p frame macroblock by macroblock, by the memory the pictures are in:\n");
    uint8_t *heap_a = malloc(MT_BYTES), *heap_b = malloc(MT_BYTES);
    memory_test("malloc (4 KB pages)", heap_a, heap_b);
    free(heap_a);
    free(heap_b);
    void *va = NULL, *vb = NULL;
    uint32_t bytes_a = (MT_BYTES + 0xFFFF) & ~0xFFFFu, bytes_b = bytes_a;
    if (!NT_SUCCESS(NtAllocateVirtualMemory(&va, &bytes_a, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE, 0)))
        va = NULL;
    if (!NT_SUCCESS(NtAllocateVirtualMemory(&vb, &bytes_b, MEM_RESERVE | MEM_COMMIT | MEM_LARGE_PAGES, PAGE_READWRITE, 0)))
        vb = NULL;
    memory_test("virtual, 64 KB pages", va, vb);
    uint8_t *pa = MmAllocatePhysicalMemoryEx(0, bytes_a, PAGE_READWRITE | MEM_LARGE_PAGES, 0, UINT32_MAX, 0x10000);
    uint8_t *pb = MmAllocatePhysicalMemoryEx(0, bytes_a, PAGE_READWRITE | MEM_LARGE_PAGES, 0, UINT32_MAX, 0x10000);
    memory_test("physical, 64 KB pages (as the app)", pa, pb);
    /* 16 MB pages: one block holds both pictures. */
    uint8_t *big = MmAllocatePhysicalMemoryEx(0, 0x1000000, PAGE_READWRITE | 0x80000000u, 0, UINT32_MAX, 0x1000000);
    memory_test("physical, one 16 MB page", big, big ? big + 0x800000 : NULL);
    printf("\n");
}

/* The decoder's own timing (h264dec.h, the same order). */
enum { XPROF_SKIP, XPROF_HEAD, XPROF_RESIDUAL, XPROF_MC, XPROF_INTRA, XPROF_IDCT, XPROF_FILTER, XPROF_TOTAL,
       XPROF_START, XPROF_END, XPROF_MBS, XPROF_SKIPPED, XPROF_INTRA_MBS, XPROF_SLICES, XPROF_MID,
       XPROF_MC_LUMA, XPROF_MC_CHROMA, XPROF_MC_PREFETCH, XPROF_IDCT_LUMA, XPROF_FAST_MBS,
       XPROF_HEAD_BYTES, XPROF_RESIDUAL_BYTES, XPROF_MID_AT, XPROF_SLICE_N = 32 };
enum { XPROF_MAIN_FRAME, XPROF_MAIN_SPLIT, XPROF_MAIN_NALS, XPROF_MAIN_EXECUTE, XPROF_MAIN_FRAMES, XPROF_MAIN_N = 8 };
enum { XHEAD_SKIPFLAG, XHEAD_TYPE, XHEAD_CACHES, XHEAD_PREDICT, XHEAD_WRITEBACK, XHEAD_STAGES,
       XHEAD_INTER = 0, XHEAD_INTRA = XHEAD_STAGES, XHEAD_MVDS = 2 * XHEAD_STAGES, XHEAD_MC_CALLS, XHEAD_WHOLE, XHEAD_N = 16 };
extern uint64_t ff_xenon_head_prof[XHEAD_N];
/* Motion compensation's calls in a profiled pass (h264dec.h): luma by block size (16, 8, 4) and quarter-pixel
 * position; chroma by width (8, 4, 2) and kind (bit 0 a fraction across, bit 1 down), rows and calls. */
extern uint64_t ff_xenon_mc_hist[3][16], ff_xenon_mc_chroma_rows[3][4], ff_xenon_mc_chroma_calls[3][4];
/* Frame threads' time (pthread_frame.c), in timebase ticks / 256, all workers together. */
enum { XFRAME_WORK, XFRAME_AWAIT, XFRAME_AWAITS, XFRAME_IDLE, XFRAME_FRAMES, XFRAME_HELP, XFRAME_HELPS,
       XFRAME_N = 8 };
extern int ff_xenon_frame_prof;
extern uint32_t ff_xenon_frame_prof_ticks[XFRAME_N];
extern int ff_xenon_prof, ff_xenon_tune;
extern uint64_t ff_xenon_prof_slice[64][XPROF_SLICE_N];
extern uint64_t ff_xenon_prof_main[XPROF_MAIN_N];
static double ticks_a_ms;   /* the timebase's rate, measured in main */

/* libavcodec/xenon_mpeg.h */
enum { XMPROF_PARSE, XMPROF_MC, XMPROF_IDCT, XMPROF_TOTAL, XMPROF_MID, XMPROF_MBS, XMPROF_SKIPPED, XMPROF_INTRA,
       XMPROF_NO_RESIDUAL, XMPROF_ZERO_MV, XMPROF_HPEL, XMPROF_BLOCKS = XMPROF_HPEL + 4, XMPROF_BLOCK_KIND,
       XMPROF_COEF_INTER = XMPROF_BLOCK_KIND + 6, XMPROF_COEF_INTRA, XMPROF_CLEAR, XMPROF_N = 32 };
extern uint64_t ff_xenon_mpeg_prof[128][XMPROF_N];

static void print_mpeg2_profile(int frames_decoded, double ms_a_frame)
{
    double t[XMPROF_N] = { 0 };
    const double frames = frames_decoded > 0 ? frames_decoded : 1;
    for (int row = 0; row < 128; row++)
        for (int k = 0; k < XMPROF_N; k++)
            t[k] += (double)ff_xenon_mpeg_prof[row][k] / frames;
    const double ms = 1.0 / ticks_a_ms, cyc = 3200000.0 / ticks_a_ms;
    const double coded = t[XMPROF_MBS] - t[XMPROF_SKIPPED], inter = t[XMPROF_MBS] - t[XMPROF_INTRA];
    printf("    slices, ms of thread time a frame: %.2f = reading the bitstream %.2f + motion %.2f + residual %.2f + "
           "the rest %.2f; %.2f threads' worth of the frame's time\n",
           t[XMPROF_TOTAL] * ms, t[XMPROF_PARSE] * ms, t[XMPROF_MC] * ms, t[XMPROF_IDCT] * ms,
           (t[XMPROF_TOTAL] - t[XMPROF_PARSE] - t[XMPROF_MC] - t[XMPROF_IDCT]) * ms,
           ms_a_frame > 0 ? t[XMPROF_TOTAL] * ms / ms_a_frame : 0);
    printf("    a frame's %.0f MBs: %.0f skipped, %.0f intra, %.0f coded inter (%.0f of them with no residual); %.0f "
           "not moved; whole-pixel %.0f, half across %.0f, half down %.0f, both %.0f\n",
           t[XMPROF_MBS], t[XMPROF_SKIPPED], t[XMPROF_INTRA], coded - t[XMPROF_INTRA],
           t[XMPROF_NO_RESIDUAL] - t[XMPROF_SKIPPED], t[XMPROF_ZERO_MV], t[XMPROF_HPEL], t[XMPROF_HPEL + 1],
           t[XMPROF_HPEL + 2], t[XMPROF_HPEL + 3]);
    printf("    a frame's %.0f blocks: %.0f DC alone, %.0f DC and the mismatch bit, %.0f reaching up to 3 coefficients, "
           "%.0f up to 10, %.0f up to 21, %.0f further\n",
           t[XMPROF_BLOCKS], t[XMPROF_BLOCK_KIND], t[XMPROF_BLOCK_KIND + 1], t[XMPROF_BLOCK_KIND + 2],
           t[XMPROF_BLOCK_KIND + 3], t[XMPROF_BLOCK_KIND + 4], t[XMPROF_BLOCK_KIND + 5]);
    printf("    reading, ms a frame: inter blocks' coefficients %.2f, intra blocks' %.2f, clearing blocks %.2f, the rest "
           "%.2f\n", t[XMPROF_COEF_INTER] * ms, t[XMPROF_COEF_INTRA] * ms, t[XMPROF_CLEAR] * ms,
           (t[XMPROF_PARSE] - t[XMPROF_COEF_INTER] - t[XMPROF_COEF_INTRA] - t[XMPROF_CLEAR]) * ms);
    printf("    cycles: bitstream %.0f a coded MB; motion %.0f an inter MB; residual %.0f a block\n",
           t[XMPROF_PARSE] * cyc / (coded > 0 ? coded : 1), t[XMPROF_MC] * cyc / (inter > 0 ? inter : 1),
           t[XMPROF_IDCT] * cyc / (t[XMPROF_BLOCKS] > 0 ? t[XMPROF_BLOCKS] : 1));
}

static void print_profile(void)
{
    const uint64_t *m = ff_xenon_prof_main;
    const double frames = m[XPROF_MAIN_FRAMES] ? (double)m[XPROF_MAIN_FRAMES] : 1, f = 1.0 / (ticks_a_ms * frames);
    uint64_t s[XPROF_SLICE_N] = { 0 };
    int used = 0;
    for (int i = 0; i < 64; i++) {
        for (int k = 0; k < XPROF_SLICE_N; k++)
            s[k] += ff_xenon_prof_slice[i][k];
        if (ff_xenon_prof_slice[i][XPROF_SLICES])
            used = i + 1;
    }
    const uint64_t parts = s[XPROF_SKIP] + s[XPROF_HEAD] + s[XPROF_RESIDUAL] + s[XPROF_MC] + s[XPROF_INTRA] +
                           s[XPROF_IDCT] + s[XPROF_FILTER];
    printf("    feeding thread, ms a frame: %.2f in the decoder = %.2f splitting the packet + %.2f headers and frame "
           "start + %.2f slices (handed out, awaited) + %.2f after\n",
           m[XPROF_MAIN_FRAME] * f, m[XPROF_MAIN_SPLIT] * f,
           (m[XPROF_MAIN_NALS] - m[XPROF_MAIN_SPLIT] - m[XPROF_MAIN_EXECUTE]) * f, m[XPROF_MAIN_EXECUTE] * f,
           (m[XPROF_MAIN_FRAME] - m[XPROF_MAIN_NALS]) * f);
    printf("    slices, ms of thread time a frame: %.2f = skipped MBs %.2f + MB headers %.2f + coefficients %.2f + "
           "motion %.2f + intra prediction %.2f + residual added %.2f + deblocking %.2f + the rest %.2f; "
           "%.2f threads busy on average\n",
           s[XPROF_TOTAL] * f, s[XPROF_SKIP] * f, s[XPROF_HEAD] * f, s[XPROF_RESIDUAL] * f, s[XPROF_MC] * f,
           s[XPROF_INTRA] * f, s[XPROF_IDCT] * f, s[XPROF_FILTER] * f, (s[XPROF_TOTAL] - parts) * f,
           m[XPROF_MAIN_EXECUTE] ? (double)s[XPROF_TOTAL] / (double)m[XPROF_MAIN_EXECUTE] : 0);
    const double mbs = s[XPROF_MBS] ? (double)s[XPROF_MBS] : 1, cyc = 3200000.0 / ticks_a_ms;
    const double coded = mbs - (double)s[XPROF_SKIPPED] > 0 ? mbs - (double)s[XPROF_SKIPPED] : 1;
    const double intra = s[XPROF_INTRA_MBS] ? (double)s[XPROF_INTRA_MBS] : 1;
    const double inter = mbs - (double)s[XPROF_INTRA_MBS] > 0 ? mbs - (double)s[XPROF_INTRA_MBS] : 1;
    printf("    a frame's %.0f MBs: %.0f skipped, %.0f intra. Cycles each: skipped MB %.0f, header %.0f, coefficients "
           "%.0f (coded MBs); motion %.0f (inter MBs); intra prediction %.0f (intra MBs); residual added %.0f; "
           "deblocking %.0f (all MBs)\n",
           mbs / frames, (double)s[XPROF_SKIPPED] / frames, (double)s[XPROF_INTRA_MBS] / frames,
           s[XPROF_SKIPPED] ? s[XPROF_SKIP] * cyc / (double)s[XPROF_SKIPPED] : 0, s[XPROF_HEAD] * cyc / coded,
           s[XPROF_RESIDUAL] * cyc / coded, s[XPROF_MC] * cyc / inter, s[XPROF_INTRA] * cyc / intra,
           s[XPROF_IDCT] * cyc / mbs, s[XPROF_FILTER] * cyc / mbs);
    printf("    motion, cycles an inter MB: %.0f = luma calls %.0f + chroma calls %.0f + FFmpeg's prefetching %.0f + "
           "the rest %.0f; %.0f MBs a frame took the whole-pixel path. Residual added, cycles a MB: luma %.0f, "
           "chroma %.0f\n",
           s[XPROF_MC] * cyc / inter, s[XPROF_MC_LUMA] * cyc / inter, s[XPROF_MC_CHROMA] * cyc / inter,
           s[XPROF_MC_PREFETCH] * cyc / inter,
           (double)(s[XPROF_MC] - s[XPROF_MC_LUMA] - s[XPROF_MC_CHROMA] - s[XPROF_MC_PREFETCH]) * cyc / inter,
           (double)s[XPROF_FAST_MBS] / frames, s[XPROF_IDCT_LUMA] * cyc / mbs,
           (double)(s[XPROF_IDCT] - s[XPROF_IDCT_LUMA]) * cyc / mbs);
    if (s[XPROF_HEAD_BYTES] + s[XPROF_RESIDUAL_BYTES]) {
        /* CABAC: what each part of the stream costs to read, a bit. */
        const double hb = (double)s[XPROF_HEAD_BYTES], rb = (double)s[XPROF_RESIDUAL_BYTES];
        printf("    CABAC, a frame: MB headers %.0f bytes in %.2f ms (%.0f cycles a bit), coefficients %.0f bytes in "
               "%.2f ms (%.0f cycles a bit); %.0f%% of the bytes are coefficients\n",
               hb / frames, s[XPROF_HEAD] * f, hb > 0 ? s[XPROF_HEAD] * cyc / (hb * 8) : 0, rb / frames,
               s[XPROF_RESIDUAL] * f, rb > 0 ? s[XPROF_RESIDUAL] * cyc / (rb * 8) : 0, 100.0 * rb / (hb + rb));
    }
    if (s[XPROF_HEAD_BYTES] + s[XPROF_RESIDUAL_BYTES]) {
        /* CABAC: a header's stages, in cycles a macroblock of its kind. */
        const uint64_t *hp = ff_xenon_head_prof;
        const double inter_coded = inter - (double)s[XPROF_SKIPPED] > 0 ? inter - (double)s[XPROF_SKIPPED] : 1;
        printf("    header stages, cycles an inter MB (%.0f a frame): skip flag %.0f, neighbours and type %.0f, "
               "caches %.0f, prediction %.0f (%.1f motion vectors read), write-back and pattern %.0f. An intra MB: "
               "%.0f, %.0f, %.0f, %.0f, %.0f\n",
               inter_coded / frames, hp[XHEAD_SKIPFLAG] * cyc / inter_coded, hp[XHEAD_TYPE] * cyc / inter_coded,
               hp[XHEAD_CACHES] * cyc / inter_coded, hp[XHEAD_PREDICT] * cyc / inter_coded,
               (double)hp[XHEAD_MVDS] / inter_coded, hp[XHEAD_WRITEBACK] * cyc / inter_coded,
               hp[XHEAD_INTRA + XHEAD_SKIPFLAG] * cyc / intra, hp[XHEAD_INTRA + XHEAD_TYPE] * cyc / intra,
               hp[XHEAD_INTRA + XHEAD_CACHES] * cyc / intra, hp[XHEAD_INTRA + XHEAD_PREDICT] * cyc / intra,
               hp[XHEAD_INTRA + XHEAD_WRITEBACK] * cyc / intra);
        /* Motion's time outside the luma and chroma calls: the whole-pixel path's own (it makes no such calls),
         * and the rest, by the blocks predicted the general way. */
        const double rest = (double)(s[XPROF_MC] - s[XPROF_MC_LUMA] - s[XPROF_MC_CHROMA] - s[XPROF_MC_PREFETCH]),
                     fast = s[XPROF_FAST_MBS] ? (double)s[XPROF_FAST_MBS] : 1;
        printf("    motion outside the calls: the whole-pixel path %.0f cycles a MB it serves (%.2f ms a frame); the "
               "general path %.0f cycles a block predicted (%.1f blocks an inter MB that isn't whole-pixel, %.2f ms "
               "a frame; three clock reads of 46 cycles in each)\n",
               hp[XHEAD_WHOLE] * cyc / fast, hp[XHEAD_WHOLE] * f,
               hp[XHEAD_MC_CALLS] ? (rest - (double)hp[XHEAD_WHOLE]) * cyc / (double)hp[XHEAD_MC_CALLS] : 0,
               (double)hp[XHEAD_MC_CALLS] / (inter - fast > 0 ? inter - fast : 1), (rest - (double)hp[XHEAD_WHOLE]) * f);
    }
    if (used > 1)
        return;
    printf("    slices' start > end after being handed out, ms:");
    for (int i = 0; i < used; i++) {
        const uint64_t *p = ff_xenon_prof_slice[i];
        const double n = p[XPROF_SLICES] ? (double)p[XPROF_SLICES] * ticks_a_ms : 1;
        printf(" %.1f>%.1f", p[XPROF_START] / n, p[XPROF_END] / n);
    }
    printf("\n");
}
#endif

extern void (*ff_h264_mb_hook)(const void *h, void *sl);
extern int ff_h264_skip_mc;
extern int ff_xenon_chroma_c;
static void parse_only_hook(const void *h, void *sl)
{
    (void)h, (void)sl;
}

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

/* FFmpeg's threads come from pthread_create: each goes on the next hardware thread of the pass's list. */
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

static AVFrame *kept;   /* one decoded frame, for the upload test */

/* Pictures laid out as the app's (video.c): each plane in physical memory on 64 KB pages, its rows a chosen pitch
 * apart. The data cache has 64 sets of four 128-byte lines, so rows 8192 bytes apart share a set: at the app's
 * 1080p pitch of 2048 a macroblock's 16 rows fall into 4 sets, in the picture being written and the one being read
 * alike. */
static int buffer_pitch[3], buffer_cr_offset;
static AVBufferPool *buffer_pools[3];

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
    if (!buffer_pitch[0] || (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P))
        return avcodec_default_get_buffer2(c, f, flags);
    int w = f->width, h = f->height, align[AV_NUM_DATA_POINTERS];
    avcodec_align_dimensions2(c, &w, &h, align);
    for (int p = 0; p < 3; p++) {
        if (!buffer_pools[p])
            buffer_pools[p] = av_buffer_pool_init2((size_t)buffer_pitch[p] * (size_t)(p ? (h + 1) / 2 : h),
                                                   (void *)(intptr_t)(p == 2 ? buffer_cr_offset : 0), buffer_alloc, NULL);
        f->buf[p] = buffer_pools[p] ? av_buffer_pool_get(buffer_pools[p]) : NULL;
        if (!f->buf[p]) {
            for (int q = 0; q < p; q++)
                av_buffer_unref(&f->buf[q]);
            return AVERROR(ENOMEM);
        }
        f->data[p] = f->buf[p]->data;
        f->linesize[p] = buffer_pitch[p];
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
            const bool param = type == 7 || type == 8 || type == 9;
            if ((first || (param && seen_slice)) && seen_slice) {
                const uint8_t *cut = p > start && p[-1] == 0 ? p - 1 : p;
                *au_end = cut;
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

/* MPEG-2: a picture's data runs from its sequence, GOP or picture header (start codes B3, B8, 00: whichever comes
 * first after the last picture's slices) to the next picture's. */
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

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

/* What the pass just run came to, for the screen (run_passes). */
static struct {
    double avg, p95;
    bool wrong;   /* its pictures' checksum isn't the expected one */
} last_result;

static void run(const Pass *pass)
{
    const Clip *clip = pass->clip == RECORDED ? &recorded : &clips[pass->clip];
    const uint8_t *data = clip->start;
    const uint8_t *end = clip->end;
    xsdk_thread_move(pass->main_hw);
    worker_hw = pass->workers;
    worker_count = pass->worker_count;
    atomic_store(&next_worker, 0);

    const AVCodec *codec = avcodec_find_decoder(clip->mpeg2 ? AV_CODEC_ID_MPEG2VIDEO : AV_CODEC_ID_H264);
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    AVFrame *frame = av_frame_alloc();
    AVPacket *pkt = av_packet_alloc();
    if (!pass->exact)
        ctx->flags2 |= AV_CODEC_FLAG2_FAST;
    if (!pass->frame_threads)
        ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;   /* LOW_DELAY would turn frame threads off */
    ctx->thread_type = pass->frame_threads ? FF_THREAD_FRAME : FF_THREAD_SLICE;
    ctx->thread_count = pass->threads;
    ctx->slices = pass->queue;
    if (pass->skip_deblock)
        ctx->skip_loop_filter = AVDISCARD_ALL;
    buffer_pitch[0] = pass->pitch;
    buffer_pitch[1] = buffer_pitch[2] = pass->chroma_pitch;
    buffer_cr_offset = pass->cr_offset;
    ctx->get_buffer2 = get_buffer;
    ff_h264_mb_hook = pass->parse_only ? parse_only_hook : NULL;
    ff_h264_skip_mc = pass->no_mc;
    ff_xenon_chroma_c = pass->chroma_c;
#ifdef DECBENCH_VMX
    ff_xenon_tune = pass->tune;
    large_pages = pass->large_pages;
    large_page_blocks = large_page_failures = 0;
    memset(ff_xenon_prof_slice, 0, sizeof ff_xenon_prof_slice);
    memset(ff_xenon_head_prof, 0, sizeof ff_xenon_head_prof);
    memset(ff_xenon_mc_hist, 0, sizeof ff_xenon_mc_hist);
    memset(ff_xenon_mc_chroma_rows, 0, sizeof ff_xenon_mc_chroma_rows);
    memset(ff_xenon_mc_chroma_calls, 0, sizeof ff_xenon_mc_chroma_calls);
    memset(ff_xenon_prof_main, 0, sizeof ff_xenon_prof_main);
    memset(ff_xenon_mpeg_prof, 0, sizeof ff_xenon_mpeg_prof);
    ff_xenon_prof = pass->prof;
    memset(ff_xenon_frame_prof_ticks, 0, sizeof ff_xenon_frame_prof_ticks);
    ff_xenon_frame_prof = pass->waits;
#endif
    if (avcodec_open2(ctx, codec, NULL) < 0) {
        printf("%-40s  avcodec_open2 failed\n", pass->name);
        return;
    }
    worker_count = 0;

    enum { MAX = 256 };
    static uint32_t gaps[MAX];
    int frames = 0, gap_count = 0;
    uint32_t sum = 1;
    uint64_t checksum_us = 0;
    uint64_t first_us = 0, last_us = 0;
    const uint8_t *p = data;
    bool flushing = false;
    int units = 0;
    for (;;) {
        if (p < end && (pass->clip != RECORDED || units++ < RECORDED_FRAMES)) {
            const uint8_t *au_end;
            const uint8_t *au = clip->mpeg2 ? next_mpeg2_picture(p, end, &au_end) : next_access_unit(p, end, &au_end);
            p = au_end;
            pkt->data = (uint8_t *)au;
            pkt->size = (int)(au_end - au);
        } else if (!flushing) {
            flushing = true;
        } else {
            break;
        }
        uint64_t t0 = now_us();
        if (!first_us)
            first_us = t0;
        int ret = avcodec_send_packet(ctx, flushing ? NULL : pkt);
        if (ret < 0 && ret != AVERROR_EOF)
            printf("  send_packet error %d\n", ret);
        while (avcodec_receive_frame(ctx, frame) == 0) {
            /* Times leave out the checksums: the clock is moved back by the time they took. */
            uint64_t t = now_us() - checksum_us;
            if (last_us && gap_count < MAX)
                gaps[gap_count++] = (uint32_t)(t - last_us);
            last_us = t;
            frames++;
            const uint64_t c0 = now_us();
            for (int pl = 0; pl < 3 && !pass->plain; pl++) {
                const int w = pl ? (frame->width + 1) / 2 : frame->width;
                const int h = pl ? (frame->height + 1) / 2 : frame->height;
                for (int y = 0; y < h; y++)
                    sum = av_adler32_update(sum, frame->data[pl] + y * frame->linesize[pl], w);
            }
            checksum_us += now_us() - c0;
            if (!kept) {
                kept = av_frame_clone(frame);
            }
            for (int pl = 0; pl < 3; pl++)
                kept_planes[pl] = frame->data[pl];
            av_frame_unref(frame);
        }
    }
    qsort(gaps, gap_count, sizeof gaps[0], cmp_u32);
    const double avg = frames ? (last_us - first_us) / 1000.0 / frames : 0;
    uint32_t expected = pass->skip_deblock ? clip->checksum_skip
                        : pass->exact      ? clip->checksum_exact
                                           : clip->checksum_fast;
    if (pass->clip == RECORDED) {   /* the first full pass sets what the rest must match */
        if (!recorded_checksum && !pass->parse_only && !pass->no_mc && !pass->skip_deblock)
            recorded_checksum = sum;
        expected = pass->skip_deblock ? sum : recorded_checksum;
    }
    last_result.avg = avg;
    last_result.p95 = gap_count ? gaps[gap_count * 95 / 100] / 1000.0 : 0;
    last_result.wrong = !pass->parse_only && !pass->plain && !pass->no_mc && sum != expected;
    printf("%-22s %-26s avg %6.2f ms (%5.1f fps)  p95 %6.2f ms  %08x %s\n", clip->name, pass->name, avg,
           avg > 0 ? 1000.0 / avg : 0, gap_count ? gaps[gap_count * 95 / 100] / 1000.0 : 0, (unsigned)sum,
           pass->parse_only ? "(no picture: parsing alone)"
           : pass->plain   ? "(not summed: wall-clock time)"
           : pass->no_mc   ? "(no picture: no motion compensation)"
           : sum == expected ? "matches the Mac"
                             : pass->clip == RECORDED ? "DIFFERS from the first pass"
                                                      : "MISMATCH");
    if (pass->frame_threads && !pass->plain && frames)
        printf("    by the wall clock %.2f ms a frame: the %.2f ms a frame of checksums are left out of avg, though "
               "the other threads decoded on meanwhile\n", avg + checksum_us / 1000.0 / frames,
               checksum_us / 1000.0 / frames);
    ff_h264_mb_hook = NULL;
    ff_h264_skip_mc = 0;
    ff_xenon_chroma_c = 0;
#ifdef DECBENCH_VMX
    if (pass->large_pages)
        printf("    %u blocks on 64 KB pages, %u refused; a frame's planes at %p %p %p\n", large_page_blocks,
               large_page_failures, kept_planes[0], kept_planes[1], kept_planes[2]);
    if (pass->waits && frames) {
        /* Thread time a frame: the wall clock's time a frame times the workers. */
        const uint32_t *t = ff_xenon_frame_prof_ticks;
        const double ms = 256.0 / ticks_a_ms / frames, work = t[XFRAME_WORK] * ms, blocked = t[XFRAME_AWAIT] * ms,
                     helped = t[XFRAME_HELP] * ms, idle = t[XFRAME_IDLE] * ms, all = avg * pass->threads;
        printf("    %d workers, ms of their time a frame: %.1f in all = %.1f decoding + %.1f filtering the picture "
               "before for it (%.1f rows a frame) + %.1f blocked on it (%.1f waits a frame) + %.1f waiting for a "
               "frame + %.1f unaccounted\n",
               pass->threads, all, work - blocked - helped, helped, (double)t[XFRAME_HELPS] / frames, blocked,
               (double)t[XFRAME_AWAITS] / frames, idle, all - work - idle);
        ff_xenon_frame_prof = 0;
    }
    if (pass->prof && clip->mpeg2)
        print_mpeg2_profile(frames, avg);
    else if (pass->prof)
        print_profile();
    ff_xenon_prof = ff_xenon_tune = 0;
    large_pages = false;
#endif
    fflush(stdout);
    av_packet_free(&pkt);
    av_frame_free(&frame);
    avcodec_free_context(&ctx);
    if (kept && pass->pitch)
        av_frame_free(&kept);   /* the upload test wants a frame from FFmpeg's own buffers */
    for (int pl = 0; pl < 3; pl++)
        av_buffer_pool_uninit(&buffer_pools[pl]);
    buffer_pitch[0] = 0;
}

/* Copying one decoded frame's three planes into GPU textures, as the app does each frame. */
static void upload_test(bool tiled)
{
    if (!kept)
        return;
    XsdkTexture planes[3];
    for (int i = 0; i < 3; i++) {
        uint32_t w = i ? (uint32_t)(kept->width + 1) / 2 : (uint32_t)kept->width;
        uint32_t h = i ? (uint32_t)(kept->height + 1) / 2 : (uint32_t)kept->height;
        if (!NT_SUCCESS(xsdk_texture_create(&planes[i], XSDK_FORMAT_R8, w, h, 1, tiled))) {
            printf("upload: texture create failed\n");
            return;
        }
    }
    enum { ROUNDS = 30 };
    uint64_t t0 = now_us();
    for (int r = 0; r < ROUNDS; r++)
        for (int i = 0; i < 3; i++)
            xsdk_texture_upload(&planes[i], 0, kept->data[i], (uint32_t)kept->linesize[i]);
    const double ms = (now_us() - t0) / 1000.0 / ROUNDS;
    printf("upload %dx%d YUV into %s textures: %.2f ms a frame (on one hardware thread)\n", kept->width,
           kept->height, tiled ? "tiled " : "linear", ms);
    for (int i = 0; i < 3; i++)
        xsdk_texture_free(&planes[i]);
}

#ifdef DECBENCH_VMX
/* What single instructions cost on this CPU, to tell which of the compiler's choices in the scalar decoding code
 * (bit reading, motion vector maths) are worth writing around. IBM's documents for this core family say shifts by a
 * register and sign-extending loads run from microcode, and a load right after a store to the same address waits
 * for the store; each loop here differs from its neighbour by that one instruction. */
#define COST_LOOP(fn, body) \
    static __attribute__((noinline)) uint32_t fn(uint32_t n, uint32_t *mem, uint32_t k) \
    { \
        uint32_t acc = 1, t = 0; \
        __asm__ volatile("mtctr %[n]\n1:\n" body "\nadd %[acc],%[acc],%[t]\nbdnz 1b" \
                         : [acc] "+b"(acc), [t] "+b"(t) \
                         : [n] "b"(n), [mem] "b"(mem), [k] "b"(k) \
                         : "ctr", "cr0", "xer", "memory", "lr", "v0", "v1", "v2"); \
        return acc; \
    }
COST_LOOP(cost_add, "addi %[t],%[acc],3")
COST_LOOP(cost_shift_const, "slwi %[t],%[acc],3")
COST_LOOP(cost_shift_var, "slw %[t],%[acc],%[k]")
COST_LOOP(cost_sraw_const, "srawi %[t],%[acc],3")
COST_LOOP(cost_sraw_var, "sraw %[t],%[acc],%[k]")
COST_LOOP(cost_rotate_var, "rlwnm %[t],%[acc],%[k],0,31")
COST_LOOP(cost_shift_record, "rlwinm. %[t],%[acc],3,0,28")
COST_LOOP(cost_load_extend, "lhz %[t],0(%[mem])\nextsh %[t],%[t]")
COST_LOOP(cost_load_lha, "lha %[t],0(%[mem])")
COST_LOOP(cost_store_load_apart, "stw %[acc],0(%[mem])\nlwz %[t],64(%[mem])")
COST_LOOP(cost_store_load_same, "stw %[acc],0(%[mem])\nlwz %[t],0(%[mem])")
COST_LOOP(cost_multiply, "mullw %[t],%[acc],%[k]")
#define SAME10(x) x "\n" x "\n" x "\n" x "\n" x "\n" x "\n" x "\n" x "\n" x "\n" x
/* CABAC's context bytes, 2026-11-29: a byte stored, then a load near it. Does the CPU wait only for the same bytes,
 * or for anything in the same word, doubleword, 16 bytes, line, or 4 KB apart (the low address bits alone)? The
 * significance map stores context n and loads n + 1 at once, bin after bin. */
COST_LOOP(cost_stb_lbz_same, "stb %[acc],0(%[mem])\nlbz %[t],0(%[mem])")
COST_LOOP(cost_stb_lbz_next, "stb %[acc],0(%[mem])\nlbz %[t],1(%[mem])")
COST_LOOP(cost_stb_lbz_word2, "stb %[acc],0(%[mem])\nlbz %[t],4(%[mem])")
COST_LOOP(cost_stb_lbz_dword2, "stb %[acc],0(%[mem])\nlbz %[t],8(%[mem])")
COST_LOOP(cost_stb_lbz_16, "stb %[acc],0(%[mem])\nlbz %[t],16(%[mem])")
COST_LOOP(cost_stb_lbz_64, "stb %[acc],0(%[mem])\nlbz %[t],64(%[mem])")
COST_LOOP(cost_stb_lbz_4k, "stb %[acc],0(%[mem])\nlbz %[t],4096(%[mem])")
COST_LOOP(cost_stb_lbz_4k1, "stb %[acc],0(%[mem])\nlbz %[t],4097(%[mem])")
/* The same, with work between (as a bin's arithmetic sits between its store and the next bin's load): how far
 * apart they must be for the wait to go. */
COST_LOOP(cost_stb_10_lbz_next, "stb %[acc],0(%[mem])\n" SAME10("addi %[t],%[t],1") "\nlbz %[t],1(%[mem])")
COST_LOOP(cost_stb_30_lbz_next, "stb %[acc],0(%[mem])\n" SAME10("addi %[t],%[t],1") "\n" SAME10("addi %[t],%[t],1") "\n"
          SAME10("addi %[t],%[t],1") "\nlbz %[t],1(%[mem])")
COST_LOOP(cost_ten_adds, SAME10("addi %[t],%[t],1"))
/* The vector code's instructions: loads and stores, the shuffles around an unaligned load, a store of one word of
 * a vector, and the cache hints. */
COST_LOOP(cost_lvx, "lvx 0,0,%[mem]")
COST_LOOP(cost_stvx, "stvx 0,0,%[mem]")
COST_LOOP(cost_stvx_lvx_same, "stvx 0,0,%[mem]\nlvx 1,0,%[mem]")
COST_LOOP(cost_stw_lvx_same, "stw %[acc],0(%[mem])\nlvx 1,0,%[mem]")
COST_LOOP(cost_lvsl, "lvsl 0,0,%[mem]")
COST_LOOP(cost_vperm, "vperm 0,0,1,2")
COST_LOOP(cost_vaddubm, "vaddubm 0,0,1")
COST_LOOP(cost_stvewx, "stvewx 0,0,%[mem]")
COST_LOOP(cost_dcbt, "dcbt 0,%[mem]")
COST_LOOP(cost_dcbtst, "dcbtst 0,%[mem]")
COST_LOOP(cost_lwz, "lwz %[t],0(%[mem])")
COST_LOOP(cost_lwz_unaligned, "lwz %[t],3(%[mem])")
COST_LOOP(cost_stw, "stw %[acc],0(%[mem])")
COST_LOOP(cost_lbz, "lbz %[t],5(%[mem])")
COST_LOOP(cost_bctrl, "bl 2f\nb 3f\n2:\nblr\n3:")
COST_LOOP(cost_lhz_extsh, "lhz %[t],0(%[mem])\nextsh %[t],%[t]")
COST_LOOP(cost_andi_record, "andi. %[t],%[acc],255")
COST_LOOP(cost_extsb, "extsb %[t],%[acc]")
COST_LOOP(cost_cntlzw, "cntlzw %[t],%[acc]")
COST_LOOP(cost_mfcr, "mfcr %[t]")
COST_LOOP(cost_lwzx, "lwzx %[t],%[mem],%[k]")
COST_LOOP(cost_divw, "divw %[t],%[acc],%[k]")
COST_LOOP(cost_subfic, "subfic %[t],%[acc],32")
COST_LOOP(cost_srawi_addze, "srawi %[t],%[acc],1\naddze %[t],%[t]")
COST_LOOP(cost_branch_taken, "cmpwi 7,%[k],3\nbeq 7,2f\nnop\n2:")
COST_LOOP(cost_branch_flip, "andi. %[t],%[acc],1\nbeq 2f\nnop\n2:\nli %[t],1")

/* The vector float instructions the MPEG-2 transform is made of (libavcodec/ppc/mpeg_xenon_vmx.h), eight of each a
 * turn, independent of one another or each waiting for the last; v1 = 1.0, v2 = 0.0 and v0 starts as 5.0. */
#define COST_LOOP_V(fn, body) \
    static __attribute__((noinline)) uint32_t fn(uint32_t n, uint32_t *mem, uint32_t k) \
    { \
        uint32_t acc = 1, t = 0; \
        __asm__ volatile("vspltisw 1,1\nvcfsx 1,1,0\nvspltisw 2,0\nvspltisw 0,5\nvcfsx 0,0,0\nmtctr %[n]\n1:\n" \
                         body "\nadd %[acc],%[acc],%[t]\nbdnz 1b" \
                         : [acc] "+b"(acc), [t] "+b"(t) \
                         : [n] "b"(n), [mem] "b"(mem), [k] "b"(k) \
                         : "ctr", "cr0", "xer", "memory", "lr", "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", \
                           "v9", "v10"); \
        return acc; \
    }
#define EIGHT(a, b, c, d, e, f, g, h) a "\n" b "\n" c "\n" d "\n" e "\n" f "\n" g "\n" h
#define SAME8(x) EIGHT(x, x, x, x, x, x, x, x)
COST_LOOP_V(cost_v_none, "nop")
COST_LOOP_V(cost_vmaddfp_apart, EIGHT("vmaddfp 3,0,1,2", "vmaddfp 4,0,1,2", "vmaddfp 5,0,1,2", "vmaddfp 6,0,1,2",
                                      "vmaddfp 7,0,1,2", "vmaddfp 8,0,1,2", "vmaddfp 9,0,1,2", "vmaddfp 10,0,1,2"))
COST_LOOP_V(cost_vmaddfp_chain, SAME8("vmaddfp 0,0,1,2"))
COST_LOOP_V(cost_vnmsubfp_apart, EIGHT("vnmsubfp 3,0,1,2", "vnmsubfp 4,0,1,2", "vnmsubfp 5,0,1,2", "vnmsubfp 6,0,1,2",
                                       "vnmsubfp 7,0,1,2", "vnmsubfp 8,0,1,2", "vnmsubfp 9,0,1,2", "vnmsubfp 10,0,1,2"))
COST_LOOP_V(cost_vcfsx_apart, EIGHT("vcfsx 3,2,0", "vcfsx 4,2,0", "vcfsx 5,2,0", "vcfsx 6,2,0", "vcfsx 7,2,0",
                                    "vcfsx 8,2,0", "vcfsx 9,2,0", "vcfsx 10,2,0"))
COST_LOOP_V(cost_vctsxs_apart, EIGHT("vctsxs 3,0,0", "vctsxs 4,0,0", "vctsxs 5,0,8", "vctsxs 6,0,8", "vctsxs 7,0,0",
                                     "vctsxs 8,0,0", "vctsxs 9,0,8", "vctsxs 10,0,8"))
COST_LOOP_V(cost_convert_chain, "vctsxs 3,0,0\nvcfsx 3,3,0\nvctsxs 3,3,0\nvcfsx 3,3,0\nvctsxs 3,3,0\nvcfsx 3,3,0\n"
                                "vctsxs 3,3,0\nvcfsx 3,3,0")
COST_LOOP_V(cost_vadduwm8, EIGHT("vadduwm 3,2,2", "vadduwm 4,2,2", "vadduwm 5,2,2", "vadduwm 6,2,2", "vadduwm 7,2,2",
                                 "vadduwm 8,2,2", "vadduwm 9,2,2", "vadduwm 10,2,2"))
COST_LOOP_V(cost_vadduwm_chain, SAME8("vadduwm 3,3,2"))
COST_LOOP_V(cost_vsraw8, EIGHT("vsraw 3,2,2", "vsraw 4,2,2", "vsraw 5,2,2", "vsraw 6,2,2", "vsraw 7,2,2",
                               "vsraw 8,2,2", "vsraw 9,2,2", "vsraw 10,2,2"))
COST_LOOP_V(cost_vand8, EIGHT("vand 3,2,2", "vand 4,2,2", "vand 5,2,2", "vand 6,2,2", "vand 7,2,2", "vand 8,2,2",
                              "vand 9,2,2", "vand 10,2,2"))
COST_LOOP_V(cost_vupkhsh8, EIGHT("vupkhsh 3,2", "vupklsh 4,2", "vupkhsh 5,2", "vupklsh 6,2", "vupkhsh 7,2",
                                 "vupklsh 8,2", "vupkhsh 9,2", "vupklsh 10,2"))
COST_LOOP_V(cost_vpk8, EIGHT("vpkuwum 3,2,2", "vpkswss 4,2,2", "vpkuwum 5,2,2", "vpkswss 6,2,2", "vpkshus 7,2,2",
                             "vpkshus 8,2,2", "vpkuwum 9,2,2", "vpkswss 10,2,2"))
COST_LOOP_V(cost_vmrg8, EIGHT("vmrghh 3,2,2", "vmrglh 4,2,2", "vmrghw 5,2,2", "vmrglw 6,2,2", "vmrghh 7,2,2",
                              "vmrglh 8,2,2", "vmrghw 9,2,2", "vmrglw 10,2,2"))
COST_LOOP_V(cost_vperm8, EIGHT("vperm 3,2,2,2", "vperm 4,2,2,2", "vperm 5,2,2,2", "vperm 6,2,2,2", "vperm 7,2,2,2",
                               "vperm 8,2,2,2", "vperm 9,2,2,2", "vperm 10,2,2,2"))
COST_LOOP_V(cost_vsel8, EIGHT("vsel 3,2,2,2", "vcmpequw 4,2,2", "vsel 5,2,2,2", "vcmpequw 6,2,2", "vsel 7,2,2,2",
                              "vcmpequw 8,2,2", "vsel 9,2,2,2", "vcmpequw 10,2,2"))
COST_LOOP_V(cost_vsplt8, EIGHT("vspltisw 3,8", "vspltisw 4,14", "vspltisw 5,8", "vspltisw 6,14", "vspltisw 7,8",
                               "vspltisw 8,14", "vspltisw 9,8", "vspltisw 10,14"))
COST_LOOP_V(cost_mixed, "vcfsx 3,2,0\nvmaddfp 4,3,1,2\nvctsxs 5,4,0\nvadduwm 6,5,2\nvcfsx 7,6,0\nvmaddfp 8,7,1,2\n"
                        "vctsxs 9,8,0\nvadduwm 10,9,2")

void ff_simple_idct_add_int16_8bit(uint8_t *dest, ptrdiff_t line_size, int16_t *block);
void ff_xenon_idct_add(uint8_t *dest, ptrdiff_t stride, int16_t *block);
int ff_xenon_dc_add(uint8_t *dest, ptrdiff_t stride, const int16_t *block);

/* What the MPEG-2 transform's instructions cost, and the transform itself on blocks of four kinds: FFmpeg's in C,
 * the vector one, and the one-coefficient shortcut; everything in the cache. */
static void mpeg2_costs(void)
{
    static uint32_t memory[64] __attribute__((aligned(128)));
    static const struct {
        const char *name;
        uint32_t (*fn)(uint32_t, uint32_t *, uint32_t);
    } loops[] = {
        { "nothing (the loop itself)", cost_v_none },
        { "8 vmaddfp, apart", cost_vmaddfp_apart },
        { "8 vmaddfp, a chain", cost_vmaddfp_chain },
        { "8 vnmsubfp, apart", cost_vnmsubfp_apart },
        { "8 vcfsx, apart", cost_vcfsx_apart },
        { "8 vctsxs, apart", cost_vctsxs_apart },
        { "4 vctsxs + 4 vcfsx, a chain", cost_convert_chain },
        { "8 vadduwm, apart", cost_vadduwm8 },
        { "8 vadduwm, a chain", cost_vadduwm_chain },
        { "8 vsraw", cost_vsraw8 },
        { "8 vand", cost_vand8 },
        { "8 vupkhsh/vupklsh", cost_vupkhsh8 },
        { "8 packs (vpkuwum, vpkswss, vpkshus)", cost_vpk8 },
        { "8 merges", cost_vmrg8 },
        { "8 vperm", cost_vperm8 },
        { "4 vsel + 4 vcmpequw", cost_vsel8 },
        { "8 vspltisw", cost_vsplt8 },
        { "convert, multiply, convert, add: twice, a chain", cost_mixed },
    };
    enum { N = 4000000 };
    xsdk_thread_move(2);
    printf("Vector instructions of the MPEG-2 transform, in a loop of %d (cycles a turn):\n", N);
    double base = 0;
    for (unsigned i = 0; i < sizeof loops / sizeof loops[0]; i++) {
        loops[i].fn(N / 10, memory, 3);
        const uint64_t t0 = now_us();
        const uint32_t result = loops[i].fn(N, memory, 3);
        const double cycles = (double)(now_us() - t0) * 3200.0 / N;
        if (!i)
            base = cycles;
        printf("  %-48s %6.1f (%+6.1f on the empty loop)  [%08x]\n", loops[i].name, cycles, cycles - base,
               (unsigned)result);
    }

    static int16_t blocks[64][64] __attribute__((aligned(128)));
    static uint8_t pixels[8 * 32] __attribute__((aligned(128)));
    static const char *const kinds[] = { "every coefficient set", "rows 0 to 3 set, and the mismatch bit",
                                         "3 coefficients in the top left corner", "DC and the mismatch bit" };
    enum { ROUNDS = 3000 };
    for (int kind = 0; kind < 4; kind++) {
        double cycles[3] = { 0 };
        for (int which = 0; which < 3; which++) {
            if (which == 2 && kind != 3)
                continue;
            uint64_t ticks = 0;
            uint32_t seed = 360;
            for (int round = 0; round < ROUNDS; round++) {
                /* 64 fresh blocks a round, as the C transform works in place; filled outside the timing. */
                memset(blocks, 0, sizeof blocks);
                for (int b = 0; b < 64; b++)
                    for (int i = 0; i < 64; i++) {
                        seed = seed * 1664525u + 1013904223u;
                        const int v = (int)(seed >> 20) % 61 - 30;
                        const bool set = kind == 0 || (kind == 1 && (i < 32 || i == 63)) ||
                                         (kind == 2 && (i == 0 || i == 1 || i == 8)) || (kind == 3 && (i == 0 || i == 63));
                        blocks[b][i] = !set ? 0 : i == 63 && kind ? 1 : v ? v : 1;
                    }
                memset(pixels, 128, sizeof pixels);
                const uint64_t t0 = __builtin_ppc_get_timebase();
                for (int b = 0; b < 64; b++) {
                    if (which == 0)
                        ff_simple_idct_add_int16_8bit(pixels + (b & 1) * 8, 32, blocks[b]);
                    else if (which == 1)
                        ff_xenon_idct_add(pixels + (b & 1) * 8, 32, blocks[b]);
                    else
                        ff_xenon_dc_add(pixels + (b & 1) * 8, 32, blocks[b]);
                }
                ticks += __builtin_ppc_get_timebase() - t0;
            }
            cycles[which] = (double)ticks / ticks_a_ms * 3200000.0 / (ROUNDS * 64.0);
        }
        printf("  a block with %-40s C %5.0f cycles, vector %5.0f", kinds[kind], cycles[0], cycles[1]);
        if (kind == 3)
            printf(", shortcut %5.0f", cycles[2]);
        printf("\n");
    }
    printf("\n");
    fflush(stdout);
}

/* ---- CABAC bins alone, 2026-11-29 ("airplay bins") ----
 * What a bin costs on Xenon, with FFmpeg's arithmetic copied here (cabac_functions.h) on the recording's bytes, to
 * see before any rewrite what removing branches or a table lookup could save. Each variant decodes the same bins:
 * the checksums show they agree. */
typedef struct {
    int low, range;
    const uint8_t *bytestream_start, *bytestream, *bytestream_end;
} BinCabac;   /* CABACContext's layout, for ff_init_cabac_decoder */
extern const uint8_t ff_h264_cabac_tables[];
int ff_init_cabac_decoder(BinCabac *c, const uint8_t *buf, int buf_size);
#define B_NORM (ff_h264_cabac_tables + 0)
#define B_LPS (ff_h264_cabac_tables + 512)
#define B_MLPS (ff_h264_cabac_tables + 1024)
enum { B_BITS = 16, B_MASK = (1 << 16) - 1 };

static av_always_inline void bin_refill(BinCabac *c)
{
    const int i = __builtin_ctz(c->low) - B_BITS;
    const unsigned x = -B_MASK + (c->bytestream[0] << 9) + (c->bytestream[1] << 1);
    c->low += x << i;
    c->bytestream += 2;
}

/* FFmpeg's get_cabac_inline, with norm_shift from the table (as now), or by cntlzw (clz). */
static av_always_inline int bin_get(BinCabac *c, uint8_t *state, int clz)
{
    int s = *state;
    const int lps = B_LPS[2 * (c->range & 0xC0) + s];
    c->range -= lps;
    int mask = ((c->range << (B_BITS + 1)) - c->low) >> 31;
    c->low -= (c->range << (B_BITS + 1)) & mask;
    c->range += (lps - c->range) & mask;
    s ^= mask;
    *state = (B_MLPS + 128)[s];
    const int bit = s & 1;
    const int shift = clz ? __builtin_clz(c->range) - 23 : B_NORM[c->range];
    c->range <<= shift;
    c->low <<= shift;
    if (!(c->low & B_MASK))
        bin_refill(c);
    return bit;
}

/* The same bin computed into separate outputs, the state written by the caller: for a branch-free choice. */
static av_always_inline int bin_peek(const BinCabac *c, int s, int *low, int *range, int *state)
{
    const int lps = B_LPS[2 * (c->range & 0xC0) + s];
    int r = c->range - lps;
    const int mask = ((r << (B_BITS + 1)) - c->low) >> 31;
    int l = c->low - ((r << (B_BITS + 1)) & mask);
    r += (lps - r) & mask;
    s ^= mask;
    *state = (B_MLPS + 128)[s];
    const int shift = __builtin_clz(r) - 23;
    *range = r << shift;
    *low = l << shift;
    return s & 1;
}

enum { BIN_MODES = 5 };
static __attribute__((noinline)) uint32_t bin_loop(int mode, const uint8_t *data, int size, int bins, uint32_t *used)
{
    BinCabac c;
    uint8_t ctx[64];
    for (int i = 0; i < 64; i++)
        ctx[i] = (uint8_t)(i * 7 % 126);
    ff_init_cabac_decoder(&c, data, size);
    uint32_t acc = 1;
    int k = 0, n = 0;
    while (n < bins) {
        if (c.bytestream > c.bytestream_end - 64) {   /* round again */
            ff_init_cabac_decoder(&c, data, size);
        }
        switch (mode) {
        case 0:   /* the chain alone: no branch on the bit */
            acc += bin_get(&c, &ctx[k], 0);
            k = (k + 1) & 15;
            n++;
            break;
        case 1:   /* the same with cntlzw for the shift */
            acc += bin_get(&c, &ctx[k], 1);
            k = (k + 1) & 15;
            n++;
            break;
        case 2:   /* a significance map: sig bin, and a last bin only after a 1 (a branch on the bit) */
            if (bin_get(&c, &ctx[k], 1)) {
                acc += 3;
                if (bin_get(&c, &ctx[32 + k], 1))
                    k = -1;
                n++;
            }
            k = (k + 1) & 15;
            n++;
            break;
        case 3: {  /* the same without the branch: the last bin worked out anyway, kept only after a 1 */
            const int sig = bin_get(&c, &ctx[k], 1);
            int low, range, state;
            const int last = bin_peek(&c, ctx[32 + k], &low, &range, &state);
            const int m = -sig;   /* all ones after a 1 */
            c.low = (low & m) | (c.low & ~m);
            c.range = (range & m) | (c.range & ~m);
            ctx[32 + k] = (uint8_t)((state & m) | (ctx[32 + k] & ~m));
            if (!(c.low & B_MASK))
                bin_refill(&c);
            acc += 3 & m;
            k = (((k + 1) & 15) & ~(-(sig & last))) | (0 & -(sig & last));
            n += 1 + sig;
            break;
        }
        default:   /* the table and a branch on each bit: as FFmpeg's loop is now */
            if (bin_get(&c, &ctx[k], 0)) {
                acc += 3;
                if (bin_get(&c, &ctx[32 + k], 0))
                    k = -1;
                n++;
            }
            k = (k + 1) & 15;
            n++;
            break;
        }
    }
    *used = (uint32_t)(c.bytestream - c.bytestream_start);
    return acc;
}

static void bin_costs(void)
{
    static const char *const names[BIN_MODES] = {
        "chain alone, shift by table", "chain alone, shift by cntlzw", "sig map, branch, cntlzw",
        "sig map, branch-free, cntlzw", "sig map, branch, table (now)" };
    enum { BINS = 4000000 };
    xsdk_thread_move(2);
    printf("CABAC bins alone on the recording's bytes, %d bins each (cycles a bin at 3.2 GHz):\n", BINS);
    for (int m = 0; m < BIN_MODES; m++) {
        uint32_t used;
        bin_loop(m, recorded.start, 1 << 20, BINS / 10, &used);
        const uint64_t t0 = now_us();
        const uint32_t acc = bin_loop(m, recorded.start, 1 << 20, BINS, &used);
        printf("  %-32s %6.1f cycles a bin  [%08x]\n", names[m], (double)(now_us() - t0) * 3200.0 / BINS,
               (unsigned)acc);
    }
    printf("\n");
    fflush(stdout);
}

/* A byte stored, then a load near it (the loops above): what CABAC's context updates may cost. */
static void store_load_costs(void)
{
    static uint8_t memory[8192] __attribute__((aligned(4096)));
    static const struct {
        const char *name;
        uint32_t (*fn)(uint32_t, uint32_t *, uint32_t);
    } loops[] = {
        { "add (the loop itself)", cost_add },
        { "stb, lbz the same byte", cost_stb_lbz_same },
        { "stb, lbz the next byte", cost_stb_lbz_next },
        { "stb, lbz 4 on (next word)", cost_stb_lbz_word2 },
        { "stb, lbz 8 on (next dword)", cost_stb_lbz_dword2 },
        { "stb, lbz 16 on", cost_stb_lbz_16 },
        { "stb, lbz 64 on (same line)", cost_stb_lbz_64 },
        { "stb, lbz 4096 on", cost_stb_lbz_4k },
        { "stb, lbz 4097 on", cost_stb_lbz_4k1 },
        { "ten adds", cost_ten_adds },
        { "stb, 10 adds, lbz next", cost_stb_10_lbz_next },
        { "stb, 30 adds, lbz next", cost_stb_30_lbz_next },
    };
    enum { N = 20000000 };
    xsdk_thread_move(2);
    printf("A byte stored, then a load near it, in a loop of %d (cycles a turn at 3.2 GHz):\n", N);
    double base = 0;
    for (unsigned i = 0; i < sizeof loops / sizeof loops[0]; i++) {
        loops[i].fn(N / 10, (uint32_t *)memory, 3);
        const uint64_t t0 = now_us();
        const uint32_t result = loops[i].fn(N, (uint32_t *)memory, 3);
        const double cycles = (double)(now_us() - t0) * 3200.0 / N;
        if (!i)
            base = cycles;
        printf("  %-30s %6.1f cycles a turn (%+6.1f on the add loop)  [%08x]\n", loops[i].name, cycles, cycles - base,
               (unsigned)result);
    }
    printf("\n");
    fflush(stdout);
}

static void instruction_costs(void)
{
    static uint32_t memory[64] __attribute__((aligned(128)));
    static const struct {
        const char *name;
        uint32_t (*fn)(uint32_t, uint32_t *, uint32_t);
    } loops[] = {
        { "add (the loop itself)", cost_add },
        { "shift by a constant", cost_shift_const },
        { "shift by a register (slw)", cost_shift_var },
        { "arithmetic shift, constant", cost_sraw_const },
        { "arithmetic shift, register", cost_sraw_var },
        { "rotate by a register (rlwnm)", cost_rotate_var },
        { "shift setting flags (rlwinm.)", cost_shift_record },
        { "16-bit load + extsh", cost_load_extend },
        { "16-bit signed load (lha)", cost_load_lha },
        { "store, load elsewhere", cost_store_load_apart },
        { "store, load the same word", cost_store_load_same },
        { "multiply (mullw)", cost_multiply },
        { "vector load (lvx)", cost_lvx },
        { "vector store (stvx)", cost_stvx },
        { "vector store, load the same", cost_stvx_lvx_same },
        { "word store, vector load of it", cost_stw_lvx_same },
        { "lvsl", cost_lvsl },
        { "vperm", cost_vperm },
        { "vector add (vaddubm)", cost_vaddubm },
        { "store a vector's word (stvewx)", cost_stvewx },
        { "dcbt, line in the cache", cost_dcbt },
        { "dcbtst, line in the cache", cost_dcbtst },
        { "word load (lwz)", cost_lwz },
        { "word load, unaligned", cost_lwz_unaligned },
        { "word store (stw)", cost_stw },
        { "byte load (lbz)", cost_lbz },
        { "call and return (bl, blr)", cost_bctrl },
        { "lhz + extsh", cost_lhz_extsh },
        { "andi.", cost_andi_record },
        { "extsb", cost_extsb },
        { "cntlzw", cost_cntlzw },
        { "mfcr", cost_mfcr },
        { "indexed load (lwzx)", cost_lwzx },
        { "divide (divw)", cost_divw },
        { "subfic", cost_subfic },
        { "srawi + addze", cost_srawi_addze },
        { "branch, always taken", cost_branch_taken },
        { "branch, taken every other turn", cost_branch_flip },
    };
    enum { N = 20000000 };
    xsdk_thread_move(2);
    printf("One instruction's cost, in a loop of %d on one hardware thread (cycles at 3.2 GHz):\n", N);
    double base = 0;
    for (unsigned i = 0; i < sizeof loops / sizeof loops[0]; i++) {
        loops[i].fn(N / 10, memory, 3);
        const uint64_t t0 = now_us();
        const uint32_t result = loops[i].fn(N, memory, 3);
        const double cycles = (double)(now_us() - t0) * 3200.0 / N;
        if (!i)
            base = cycles;
        printf("  %-30s %6.1f cycles a turn (%+6.1f on the add loop)  [%08x]\n", loops[i].name, cycles, cycles - base,
               (unsigned)result);
    }
    printf("\n");
    fflush(stdout);
}
#endif

#ifdef DECBENCH_VMX
/* ---- the test's progress on the TV ----
 * A list of passes run one after another, with a text screen in the dev launcher's style: each pass waiting,
 * running or done with its result and a bar as long as its time, the best one marked, how many are left and about
 * how long they take. The screen is drawn between passes only and stands still while one runs, so the drawing costs
 * the decoder nothing. If the screen can't be opened the passes run without it, as before. */
enum {
    TUI_MAX = 16, TUI_WAITING = 0, TUI_RUNNING, TUI_DONE,
    TUI_LEFT = 4, TUI_WIDTH = 120, TUI_NAME = 9, TUI_MS = 40, TUI_FPS = 52, TUI_P95 = 63, TUI_BAR = 75, TUI_BAR_CELLS = 30,
    TUI_NOTE = 107,
    TUI_BACK = 0xFF0F1318, TUI_BORDER = 0xFF39434E, TUI_TEXT = 0xFFE6EAEE, TUI_DIM = 0xFF8994A0, TUI_FAINT = 0xFF4A545F,
    TUI_TITLE = 0xFFFFFFFF, TUI_ACCENT = 0xFFFF8A1E, TUI_GOOD = 0xFF4CC38A, TUI_BAD = 0xFFE5534B,
};
static struct {
    bool on;
    uint32_t width, height;
    const char *title;
    const Pass *passes;
    int count;
    struct {
        int state;
        double avg, p95, seconds;
        bool wrong;
    } rows[TUI_MAX];
    uint64_t start_us;
} tui;

static void tui_put(int col, int row, uint32_t argb, const char *text)
{
    xsdk_text_draw(col * XSDK_TEXT_CELL_WIDTH, row * XSDK_TEXT_CELL_HEIGHT, 1, argb, text);
}

static void tui_repeat(int col, int row, int cells, uint32_t argb, const char *ch)
{
    char line[128 * 3 + 1];
    const size_t n = strlen(ch);
    size_t at = 0;
    for (int i = 0; i < cells && at + n < sizeof line; i++, at += n)
        memcpy(&line[at], ch, n);
    line[at] = 0;
    tui_put(col, row, argb, line);
}

static void tui_box(int col, int row, int w, int h, const char *title)
{
    char label[64];
    snprintf(label, sizeof label, " %s ", title);
    const int gap = (int)strlen(title) + 2;
    tui_repeat(col + 1, row, 1, TUI_BORDER, "─");
    tui_repeat(col + 2 + gap, row, w - 3 - gap, TUI_BORDER, "─");
    tui_repeat(col + 1, row + h - 1, w - 2, TUI_BORDER, "─");
    tui_put(col, row, TUI_BORDER, "┌");
    tui_put(col + w - 1, row, TUI_BORDER, "┐");
    tui_put(col, row + h - 1, TUI_BORDER, "└");
    tui_put(col + w - 1, row + h - 1, TUI_BORDER, "┘");
    for (int i = 1; i < h - 1; i++) {
        tui_put(col, row + i, TUI_BORDER, "│");
        tui_put(col + w - 1, row + i, TUI_BORDER, "│");
    }
    tui_put(col + 2, row, TUI_ACCENT, label);
}

/* The whole screen, once: shown until the next call. status is the line under the list. */
static void tui_draw(const char *status)
{
    uint32_t address;
    if (!tui.on || !NT_SUCCESS(xsdk_present_begin(&address, 2000)))
        return;
    xsdk_gpu_set_target(tui.width, tui.height);
    char text[160];
    xsdk_text_draw(TUI_LEFT * XSDK_TEXT_CELL_WIDTH, 1 * XSDK_TEXT_CELL_HEIGHT, 2, TUI_TITLE, "decbench");
    tui_put(TUI_LEFT + 18, 2, TUI_ACCENT, tui.title);
    tui_put(TUI_LEFT + TUI_WIDTH - 27, 2, TUI_DIM, "build " __DATE__ " " __TIME__);

    int done = 0, best = -1;
    double longest = 0, spent = 0;
    for (int i = 0; i < tui.count; i++) {
        if (tui.rows[i].state != TUI_DONE)
            continue;
        done++;
        spent += tui.rows[i].seconds;
        longest = tui.rows[i].avg > longest ? tui.rows[i].avg : longest;
        if (!tui.rows[i].wrong && (best < 0 || tui.rows[i].avg < tui.rows[best].avg))
            best = i;
    }
    const int top = 5;
    tui_box(TUI_LEFT, top, TUI_WIDTH, tui.count + 4, "Passes");
    tui_put(TUI_LEFT + TUI_MS + 1, top + 1, TUI_FAINT, "a frame");
    tui_put(TUI_LEFT + TUI_FPS + 1, top + 1, TUI_FAINT, "rate");
    tui_put(TUI_LEFT + TUI_P95, top + 1, TUI_FAINT, "slow frames");
    tui_put(TUI_LEFT + TUI_BAR, top + 1, TUI_FAINT, "time a frame (shorter is better)");
    for (int i = 0; i < tui.count; i++) {
        const int row = top + 2 + i, state = tui.rows[i].state;
        const uint32_t colour = state == TUI_WAITING ? TUI_FAINT : state == TUI_RUNNING ? TUI_ACCENT
                                : tui.rows[i].wrong ? TUI_BAD : i == best ? TUI_GOOD : TUI_TEXT;
        tui_put(TUI_LEFT + 3, row, colour, state == TUI_WAITING ? "○" : state == TUI_RUNNING ? "▶" : "●");
        snprintf(text, sizeof text, "%2d  %.28s", i + 1, tui.passes[i].name);
        tui_put(TUI_LEFT + 5, row, colour, text);
        if (state == TUI_RUNNING) {
            tui_put(TUI_LEFT + TUI_MS, row, TUI_ACCENT, "running\xE2\x80\xA6");
            tui_repeat(TUI_LEFT + TUI_BAR, row, TUI_BAR_CELLS, TUI_FAINT, "░");
        } else if (state == TUI_DONE) {
            snprintf(text, sizeof text, "%6.2f ms", tui.rows[i].avg);
            tui_put(TUI_LEFT + TUI_MS, row, colour, text);
            snprintf(text, sizeof text, "%5.1f fps", tui.rows[i].avg > 0 ? 1000.0 / tui.rows[i].avg : 0.0);
            tui_put(TUI_LEFT + TUI_FPS, row, colour, text);
            snprintf(text, sizeof text, "p95 %5.1f", tui.rows[i].p95);
            tui_put(TUI_LEFT + TUI_P95, row, TUI_DIM, text);
            int cells = longest > 0 ? (int)(tui.rows[i].avg / longest * TUI_BAR_CELLS + 0.5) : 0;
            cells = cells < 1 ? 1 : cells;
            tui_repeat(TUI_LEFT + TUI_BAR, row, cells, i == best ? TUI_GOOD : TUI_DIM, "█");
            tui_put(TUI_LEFT + TUI_NOTE, row, colour,
                    tui.rows[i].wrong ? "WRONG PICTURE" : i == best ? "best" : "");
        }
    }

    /* How far along: a cell or two a pass, and about how long the rest take, by the passes done so far. */
    const int row = top + tui.count + 5, cells = TUI_WIDTH - 4, filled = tui.count ? cells * done / tui.count : 0;
    tui_repeat(TUI_LEFT + 2, row, filled, TUI_ACCENT, "█");
    tui_repeat(TUI_LEFT + 2 + filled, row, cells - filled, TUI_FAINT, "░");
    if (done < tui.count && done > 0)
        snprintf(text, sizeof text, "%d of %d passes done  ·  about %d s left", done, tui.count,
                 (int)(spent / done * (tui.count - done) + 0.5));
    else
        snprintf(text, sizeof text, "%d of %d passes done", done, tui.count);
    tui_put(TUI_LEFT + 2, row + 1, TUI_TEXT, text);
    tui_put(TUI_LEFT + 2, row + 3, status ? TUI_ACCENT : TUI_DIM, status ? status
            : "The screen stands still while a pass runs, so drawing it costs the decoder nothing.");
    tui_put(TUI_LEFT + 2, row + 4, TUI_DIM, "The results go to the Mac when the launcher is back.");
    xsdk_gpu_resolve(address, tui.width, tui.height, TUI_BACK);
    xsdk_present_end();
}

static void run_passes(const char *title, const Pass *passes, int count)
{
    memset(&tui, 0, sizeof tui);
    tui.title = title;
    tui.passes = passes;
    tui.count = count < TUI_MAX ? count : TUI_MAX;
    const bool gpu = NT_SUCCESS(xsdk_gpu_open());
    const bool font = gpu && NT_SUCCESS(xsdk_text_open());
    tui.on = font && NT_SUCCESS(xsdk_present_open(XSDK_DISPLAY_720P, 2, 1, &tui.width, &tui.height));
    printf("screen: %s\n\n", tui.on ? "the passes' progress is on the TV" : "could not be opened; running without");
    fflush(stdout);
    for (int i = 0; i < count; i++) {
        if (i < TUI_MAX)
            tui.rows[i].state = TUI_RUNNING;
        tui_draw(NULL);
        tui_draw(NULL);   /* both of the screen's buffers */
        const uint64_t t0 = now_us();
        run(&passes[i]);
        if (i < TUI_MAX) {
            tui.rows[i].state = TUI_DONE;
            tui.rows[i].avg = last_result.avg;
            tui.rows[i].p95 = last_result.p95;
            tui.rows[i].wrong = last_result.wrong;
            tui.rows[i].seconds = (double)(now_us() - t0) / 1e6;
        }
    }
    for (int left = 8; left > 0 && tui.on; left--) {   /* time to read the list */
        char status[80];
        snprintf(status, sizeof status, "Done. Back to the launcher in %d s.", left);
        tui_draw(status);
        xsdk_thread_sleep(1000);
    }
    if (tui.on)
        xsdk_present_close();
    if (font)
        xsdk_text_close();
    if (gpu)
        xsdk_gpu_close();
    tui.on = false;
}
#endif

#ifdef DECBENCH_VMX
/* "airplay mc": every motion compensation function timed alone (mc_passes above says why). */
typedef void (*QpelFn)(uint8_t *dst, const uint8_t *src, ptrdiff_t stride);
typedef void (*ChromaMcFn)(uint8_t *dst, const uint8_t *src, ptrdiff_t stride, int h, int x, int y);
/* libavcodec/h264qpel.h and h264chroma.h */
typedef struct {
    QpelFn put[4][16], avg[4][16];
} QpelTables;
typedef struct {
    ChromaMcFn put[4], avg[4];
} ChromaTables;
void ff_h264qpel_init(QpelTables *c, int bit_depth);
void ff_h264chroma_init(ChromaTables *c, int bit_depth);

static void mc_costs(int frames)
{
    enum { PITCH = 2304, ROWS = 40, CALLS = 3000 };
    static uint8_t src[PITCH * ROWS + 256] __attribute__((aligned(128)));
    static uint8_t dst[PITCH * ROWS + 256] __attribute__((aligned(128)));
    static QpelTables qpel;
    static ChromaTables chroma;
    const double cyc = 3200000.0 / ticks_a_ms, per_frame = frames > 0 ? 1.0 / frames : 0;
    uint32_t seed = 7;
    for (unsigned i = 0; i < sizeof src; i++) {
        seed = seed * 1664525u + 1013904223u;
        src[i] = (uint8_t)(seed >> 24);
    }
    ff_h264qpel_init(&qpel, 8);
    ff_h264chroma_init(&chroma, 8);
    printf("    motion compensation's functions alone, rows %d bytes apart, all in the cache:\n", PITCH);
    double luma_total = 0, luma_calls_total = 0;
    for (int size = 0; size < 3; size++) {
        const int w = 16 >> size;
        double size_cycles = 0, size_calls = 0;
        printf("      luma %2dx%-2d  cycles a call (x across, y down):", w, w);
        for (int xy = 0; xy < 16; xy++) {
            const QpelFn fn = qpel.put[size][xy];
            /* The source moves a byte a call, so every alignment of it is met; the destination by block widths. */
            const uint64_t t0 = __builtin_ppc_get_timebase();
            for (int i = 0; i < CALLS; i++)
                fn(dst + 4 * PITCH + 64 + w * (i & 3), src + 8 * PITCH + 64 + (i & 15), PITCH);
            const double c = (double)(__builtin_ppc_get_timebase() - t0) * cyc / CALLS;
            const double calls = (double)ff_xenon_mc_hist[size][xy] * per_frame;
            printf("%s %4.0f", xy % 4 == 0 && xy ? " |" : "", c);
            size_cycles += c * calls;
            size_calls += calls;
        }
        printf("\n      luma %2dx%-2d  calls a frame:                     ", w, w);
        for (int xy = 0; xy < 16; xy++)
            printf("%s %4.0f", xy % 4 == 0 && xy ? " |" : "", (double)ff_xenon_mc_hist[size][xy] * per_frame);
        printf("\n      luma %2dx%-2d  %.0f calls a frame, %.2f ms of arithmetic (%.0f cycles a call on average)\n", w, w,
               size_calls, size_cycles / 3200000.0, size_calls > 0 ? size_cycles / size_calls : 0);
        luma_total += size_cycles;
        luma_calls_total += size_calls;
    }
    double chroma_total = 0;
    for (int wide = 0; wide < 3; wide++) {
        const int w = 8 >> wide;
        double width_cycles = 0, width_calls = 0;
        printf("      chroma %d wide: ", w);
        for (int kind = 0; kind < 4; kind++) {
            const ChromaMcFn fn = chroma.put[wide];
            const int x = kind & 1 ? 3 : 0, y = kind & 2 ? 5 : 0;
            double c[2];
            /* At the block's own height and at half of it: a call's fixed part and its rows' apart. */
            for (int half = 0; half < 2; half++) {
                const int h = half ? (w > 2 ? w / 2 : 2) : (w > 2 ? w : 4);
                const uint64_t t0 = __builtin_ppc_get_timebase();
                for (int i = 0; i < CALLS; i++)
                    fn(dst + 4 * PITCH + 64 + w * (i & 3), src + 8 * PITCH + 64 + (i & 15), PITCH, h, x, y);
                c[half] = (double)(__builtin_ppc_get_timebase() - t0) * cyc / CALLS;
            }
            const int h_full = w > 2 ? w : 4, h_half = w > 2 ? w / 2 : 2;
            const double a_row = (c[0] - c[1]) / (h_full - h_half), fixed = c[0] - a_row * h_full;
            const double calls = (double)ff_xenon_mc_chroma_calls[wide][kind] * per_frame;
            const double rows = (double)ff_xenon_mc_chroma_rows[wide][kind] * per_frame;
            printf("%s%s %.0f cycles at %d rows, %.0f at %d (%.0f calls a frame)", kind ? "; " : "",
                   kind == 0 ? "whole" : kind == 1 ? "across" : kind == 2 ? "down" : "both", c[0], h_full, c[1], h_half,
                   calls);
            width_cycles += fixed * calls + a_row * rows;
            width_calls += calls;
        }
        printf("\n      chroma %d wide: %.0f calls a frame, %.2f ms of arithmetic\n", w, width_calls,
               width_cycles / 3200000.0);
        chroma_total += width_cycles;
    }
    {
        /* The same functions called in turn instead of one 3000 times over: each call then finds its code out of
         * the instruction cache (32 KB; the luma functions together are several times that), as in the decoder,
         * where the stream picks among them evenly. The pixels stay in the cache as before. */
        double hot[3] = { 0 }, turn[3] = { 0 };
        for (int size = 0; size < 3; size++) {
            const int w = 16 >> size;
            for (int xy = 0; xy < 16; xy++) {
                const QpelFn fn = qpel.put[size][xy];
                const uint64_t t0 = __builtin_ppc_get_timebase();
                for (int i = 0; i < 480; i++)
                    fn(dst + 4 * PITCH + 64 + w * (i & 3), src + 8 * PITCH + 64 + (i & 15), PITCH);
                hot[size] += (double)(__builtin_ppc_get_timebase() - t0) * cyc / (480 * 16);
            }
            const uint64_t t0 = __builtin_ppc_get_timebase();
            for (int i = 0; i < 480 * 16; i++)
                qpel.put[size][(i * 7) & 15](dst + 4 * PITCH + 64 + w * (i & 3), src + 8 * PITCH + 64 + (i & 15), PITCH);
            turn[size] = (double)(__builtin_ppc_get_timebase() - t0) * cyc / (480 * 16);
        }
        /* All three sizes and chroma in turn, as a frame of small partitions goes. */
        const uint64_t t0 = __builtin_ppc_get_timebase();
        int calls = 0;
        for (int i = 0; i < 4000; i++) {
            const int size = 1 + (i & 1), w = 16 >> size, xy = (i * 7) & 15;
            qpel.put[size][xy](dst + 4 * PITCH + 64 + w * (i & 3), src + 8 * PITCH + 64 + (i & 15), PITCH);
            chroma.put[size](dst + 30 * PITCH + 64, src + 30 * PITCH + 64 + (i & 15), PITCH, w / 2, xy & 3, xy >> 2);
            chroma.put[size](dst + 30 * PITCH + 128, src + 30 * PITCH + 64 + (i & 15), PITCH, w / 2, xy & 3, xy >> 2);
            calls += 3;
        }
        const double mixed = (double)(__builtin_ppc_get_timebase() - t0) * cyc / calls;
        printf("    one function many times against the sixteen of a size in turn, cycles a call on average: 16x16 "
               "%.0f and %.0f, 8x8 %.0f and %.0f, 4x4 %.0f and %.0f; 8x8, 4x4 and their chroma all in turn: %.0f a "
               "call\n", hot[0], turn[0], hot[1], turn[1], hot[2], turn[2], mixed);
    }
    printf("    the arithmetic alone, a frame: luma %.2f ms in %.0f calls, chroma %.2f ms; the profile above has what "
           "the same calls take in the decoder (motion's luma and chroma), 46 cycles of clock reading in each\n\n",
           luma_total / 3200000.0, luma_calls_total, chroma_total / 3200000.0);
    fflush(stdout);
}
#endif

#ifdef DECBENCH_VMX
/* MPEG-2's block copies alone (hpeldsp: whole-pixel and the three half-pixel cases, 16 and 8 wide), on rows that
 * stay in the cache at the app's pitch: against the profile's "motion, cycles an inter MB" (a 16x16 block and two
 * 8x8 ones) it says how much of motion compensation is these functions and how much what calls them. */
typedef void (*HpelFn)(uint8_t *block, const uint8_t *pixels, ptrdiff_t line_size, int h);
typedef struct {
    HpelFn put[4][4], avg[4][4], put_no_rnd[4][4], avg_no_rnd[4];
} HpelTables;   /* libavcodec/hpeldsp.h */
void ff_hpeldsp_init(HpelTables *c, int flags);

static void hpel_costs(void)
{
    enum { PITCH = 2304, ROWS = 40, CALLS = 20000 };
    static uint8_t src[PITCH * ROWS + 256] __attribute__((aligned(128)));
    static uint8_t dst[PITCH * ROWS + 256] __attribute__((aligned(128)));
    static HpelTables hpel;
    static const char *const kinds[4] = { "whole", "half across", "half down", "both" };
    const double cyc = 3200000.0 / ticks_a_ms;
    extern int ff_xenon_tune;
    const int tune = ff_xenon_tune;
    ff_xenon_tune = 8 | 32 | 64 | 128 | 768 | 1024 | 2048 | 4096;   /* the vector copies */
    ff_hpeldsp_init(&hpel, 0);
    ff_xenon_tune = tune;
    printf("MPEG-2's block copies alone, cycles a call:");
    for (int size = 0; size < 2; size++)
        for (int kind = 0; kind < 4; kind++) {
            const int w = 16 >> size;
            const uint64_t t0 = __builtin_ppc_get_timebase();
            for (int i = 0; i < CALLS; i++)
                hpel.put[size][kind](dst + 4 * PITCH + 64 + w * (i & 3), src + 8 * PITCH + 64 + (i & 15), PITCH, w);
            printf("%s %dx%d %s %.0f", size || kind ? "," : "", w, w, kinds[kind],
                   (double)(__builtin_ppc_get_timebase() - t0) * cyc / CALLS);
        }
    printf("\n\n");
    fflush(stdout);
}

/* "tune idct8": the 8x8 transform alone on a block that stays in the cache, FFmpeg's way and the new one, at both
 * of a block's places in a 16-byte row. */
void ff_h264_xenon_idct8_bench(uint8_t *dst, int16_t *dct, int stride);

static void idct8_costs(void)
{
    enum { PITCH = 2304, CALLS = 20000 };
    static uint8_t dst[PITCH * 24 + 256] __attribute__((aligned(128)));
    static int16_t block[64] __attribute__((aligned(16)));
    const double cyc = 3200000.0 / ticks_a_ms;
    extern int ff_xenon_tune;
    const int tune = ff_xenon_tune;
    memset(dst, 128, sizeof dst);
    printf("the 8x8 transform alone, cycles a call (a block at a multiple of 16, then 8 bytes on):");
    for (int way = 0; way < 2; way++) {
        ff_xenon_tune = way ? tune | 0x8000000 : tune & ~0x8000000;
        for (int at = 0; at < 16; at += 8) {
            const uint64_t t0 = __builtin_ppc_get_timebase();
            for (int i = 0; i < CALLS; i++) {
                block[0] = (int16_t)(64 + (i & 63));   /* the transform clears the block: a few coefficients each time */
                block[1] = 40;
                block[8] = -24;
                block[18] = 16;
                ff_h264_xenon_idct8_bench(dst + 4 * PITCH + 64 + at, block, PITCH);
            }
            printf(" %s %.0f", way ? (at ? "" : "; rows stored once") : (at ? "" : "FFmpeg's"),
                   (double)(__builtin_ppc_get_timebase() - t0) * cyc / CALLS);
        }
    }
    ff_xenon_tune = tune;
    printf("\n\n");
    fflush(stdout);
}

/* "airplay kernels": the macroblock deblocking kernels alone (h264_loopfilter.c, ff_h264_xenon_deblock_bench), each
 * on a macroblock that stays in the cache, with the app's row pitch. Their cycles against their instruction counts
 * say whether the vector code runs as fast as it is short. */
int ff_h264_xenon_deblock_bench(int kernel, uint8_t *y, uint8_t *cb, uint8_t *cr, ptrdiff_t stride);

static void kernel_costs(void)
{
    enum { PITCH = 2304, ROWS = 40, CALLS = 20000 };
    static uint8_t y[PITCH * ROWS + 256] __attribute__((aligned(128)));
    static uint8_t cb[PITCH * ROWS + 256] __attribute__((aligned(128)));
    static uint8_t cr[PITCH * ROWS + 256] __attribute__((aligned(128)));
    static const char *const names[] = {
        "luma V 10", "luma V 20", "luma V 01", "luma V 11", "luma V 21", "luma V 02", "luma V 12", "luma V 22",
        "luma H 10", "luma H 20", "luma H 01", "luma H 11", "luma H 21", "luma H 02", "luma H 12", "luma H 22",
        "chroma V 10", "chroma V 20", "chroma V 01", "chroma V 11", "chroma V 21",
        "chroma H 10", "chroma H 20", "chroma H 01", "chroma H 11", "chroma H 21",
        "16 rows to columns and back", "a call that does nothing", "one luma filter, 6 rows in 4 out",
    };
    const double cyc = 3200000.0 / ticks_a_ms;
    uint32_t seed = 11;
    /* A slow drift, so the filters have work (their time doesn't depend on it: no branches on pixels). */
    for (unsigned i = 0; i < sizeof y; i++) {
        seed = seed * 1664525u + 1013904223u;
        y[i] = cb[i] = cr[i] = (uint8_t)(120 + (seed >> 29));
    }
    printf("deblocking kernels alone, cycles a call (first digit: the macroblock's own edge, 0 none, 1 normal, 2 "
           "strong; second: edges inside, 0 none, 1 the middle one, 2 all):\n");
    for (int k = 0; ; k++) {
        uint8_t *const py = y + 8 * PITCH + 64, *const pb = cb + 8 * PITCH + 64, *const pr = cr + 8 * PITCH + 64;
        if (!ff_h264_xenon_deblock_bench(k, py, pb, pr, PITCH))
            break;
        const uint64_t t0 = __builtin_ppc_get_timebase();
        for (int i = 0; i < CALLS; i++)
            ff_h264_xenon_deblock_bench(k, py + 16 * (i & 1), pb + 8 * (i & 1), pr + 8 * (i & 1), PITCH);
        printf("  %-34s %6.0f\n", k < (int)(sizeof names / sizeof names[0]) ? names[k] : "?",
               (double)(__builtin_ppc_get_timebase() - t0) * cyc / CALLS);
    }
    printf("\n");
    fflush(stdout);
}
#endif

int main(void)
{
    printf("decbench (%s): 1080p, P frames only, 6 slices unless said, 6 threads, 60 frames a clip\n", DECBENCH_FLAVOUR);
    printf("30 fps needs 33.3 ms a frame, 60 fps 16.7 ms\n\n");
    fflush(stdout);
#ifdef DECBENCH_VMX
    if (strstr(devreturn_args(), "tune") || strstr(devreturn_args(), "airplay")) {
        /* The timebase's rate, and what reading it costs (the profile reads it up to six times a macroblock). */
        const uint64_t us0 = now_us(), tb0 = __builtin_ppc_get_timebase();
        while (now_us() - us0 < 200000)
            ;
        ticks_a_ms = (double)(__builtin_ppc_get_timebase() - tb0) / ((double)(now_us() - us0) / 1000.0);
        enum { READS = 2000000 };
        uint64_t acc = 0;
        const uint64_t r0 = now_us();
        for (int i = 0; i < READS; i++)
            acc += __builtin_ppc_get_timebase();
        printf("timebase: %.0f ticks a ms; reading it takes %.0f cycles [%08x]\n\n", ticks_a_ms,
               (double)(now_us() - r0) * 3200.0 / READS, (unsigned)acc);
        if (strstr(devreturn_args(), "kernels")) {
            kernel_costs();
            mc_costs(0);
            printf("\ndecbench airplay done\n");
            fflush(stdout);
            devreturn();
            return 0;
        }
        if (strstr(devreturn_args(), "airplay")) {
            const bool loaded = load_recording();
            if (loaded && strstr(devreturn_args(), "memory"))
                run_passes("AirPlay: waiting for memory", memory_passes,
                           (int)(sizeof memory_passes / sizeof memory_passes[0]));
            else if (loaded && strstr(devreturn_args(), "mc")) {
                run_passes("AirPlay: motion compensation, call by call", mc_passes,
                           (int)(sizeof mc_passes / sizeof mc_passes[0]));
                mc_costs((int)ff_xenon_prof_main[XPROF_MAIN_FRAMES]);
            } else if (loaded && strstr(devreturn_args(), "deblock"))
                run_passes("Deblocking: a macroblock at a time", deblock_passes,
                           (int)(sizeof deblock_passes / sizeof deblock_passes[0]));
            else if (loaded && strstr(devreturn_args(), "head"))
                run_passes("AirPlay: one thread, the decoder's parts", head_passes,
                           (int)(sizeof head_passes / sizeof head_passes[0]));
            else if (loaded && strstr(devreturn_args(), "xdbk"))
                run_passes("AirPlay: cross-thread deblocking", xdbk_passes,
                           (int)(sizeof xdbk_passes / sizeof xdbk_passes[0]));
            else if (loaded && strstr(devreturn_args(), "blocked"))
                run_passes("AirPlay: the workers' time blocked on the picture before", blocked_passes,
                           (int)(sizeof blocked_passes / sizeof blocked_passes[0]));
            else if (loaded && strstr(devreturn_args(), "bins"))
                bin_costs();
            else if (loaded && strstr(devreturn_args(), "profile") && (store_load_costs(), true))
                run_passes("AirPlay: where the workers' time and CABAC's go", profile_passes,
                           (int)(sizeof profile_passes / sizeof profile_passes[0]));
            else if (loaded && strstr(devreturn_args(), "threads"))
                run_passes("AirPlay: how many frame threads, and where", thread_passes,
                           (int)(sizeof thread_passes / sizeof thread_passes[0]));
            else if (loaded)
                run_passes("AirPlay: the decoder's parts on the recorded clip", airplay_passes,
                           (int)(sizeof airplay_passes / sizeof airplay_passes[0]));
            printf("\ndecbench airplay done\n");
            fflush(stdout);
            devreturn();
            return 0;
        }
        instruction_costs();
        if (strstr(devreturn_args(), "memory"))
            memory_tests();
        if (strstr(devreturn_args(), "idct8")) {
            idct8_costs();
            run_passes("8x8 transform and calm macroblocks", idct8_passes,
                       (int)(sizeof idct8_passes / sizeof idct8_passes[0]));
            printf("\ndecbench tune done\n");
            fflush(stdout);
            devreturn();
            return 0;
        }
        if (strstr(devreturn_args(), "order")) {
            run_passes("Slices: largest first", order_passes, (int)(sizeof order_passes / sizeof order_passes[0]));
            printf("\ndecbench tune done\n");
            fflush(stdout);
            devreturn();
            return 0;
        }
        if (strstr(devreturn_args(), "residual")) {
            run_passes("MPEG-2: clearing blocks, and the transform with one multiply", mpeg2_residual_passes,
                       (int)(sizeof mpeg2_residual_passes / sizeof mpeg2_residual_passes[0]));
            printf("\ndecbench tune done\n");
            fflush(stdout);
            devreturn();
            return 0;
        }
        if (strstr(devreturn_args(), "coefs")) {
            run_passes("MPEG-2: an inter block's coefficients by a table", mpeg2_coef_passes,
                       (int)(sizeof mpeg2_coef_passes / sizeof mpeg2_coef_passes[0]));
            printf("\ndecbench tune done\n");
            fflush(stdout);
            devreturn();
            return 0;
        }
        if (strstr(devreturn_args(), "reader")) {
            run_passes("MPEG-2: the bit reader's position in a register", mpeg2_reader_passes,
                       (int)(sizeof mpeg2_reader_passes / sizeof mpeg2_reader_passes[0]));
            printf("\ndecbench tune done\n");
            fflush(stdout);
            devreturn();
            return 0;
        }
        if (strstr(devreturn_args(), "direct")) {
            for (unsigned i = 0; i < sizeof mpeg2_direct_passes / sizeof mpeg2_direct_passes[0]; i++)
                run(&mpeg2_direct_passes[i]);
            printf("\ndecbench tune done\n");
            fflush(stdout);
            devreturn();
            return 0;
        }
        if (strstr(devreturn_args(), "mpeg2")) {
            mpeg2_costs();
            hpel_costs();
        }
        if (strstr(devreturn_args(), "mpeg2"))
            for (unsigned i = 0; i < sizeof mpeg2_passes / sizeof mpeg2_passes[0]; i++)
                run(&mpeg2_passes[i]);
        else
            for (unsigned i = 0; i < sizeof tune_passes / sizeof tune_passes[0]; i++)
                run(&tune_passes[i]);
        printf("\ndecbench tune done\n");
        fflush(stdout);
        devreturn();
        return 0;
    }
    instruction_costs();
#endif
    for (unsigned i = 0; i < sizeof passes / sizeof passes[0]; i++)
        run(&passes[i]);
    xsdk_thread_move(0);
    if (NT_SUCCESS(xsdk_gpu_open())) {
        upload_test(true);
        upload_test(false);
        xsdk_gpu_close();
    }
    printf("\ndecbench done\n");
    fflush(stdout);
#ifdef DECBENCH_NEXT
    devchain(DECBENCH_NEXT);   /* the AltiVec build next, then back to devlaunch */
#endif
    devreturn();
    return 0;
}
