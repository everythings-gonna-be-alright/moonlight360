/* H.264 decoding with FFmpeg, fed by moonlight-common-c. */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <Limelight.h>

#include "stream/netstats.h"

struct AVFrame;

extern DECODER_RENDERER_CALLBACKS video_callbacks;

/* Before a stream starts: skip the deblocking filter or not. */
void video_set_fast_decode(bool fast);
/* Before a stream starts: the slices a frame asked of the host (6, 12, 24 or 48; default 24). */
void video_set_slices(int slices);
/* Before a stream starts: false receives video but never decodes it (a network test). */
void video_set_decode_enabled(bool enabled);
/* Before a stream starts: frame threads instead of slice threads (AirPlay, whose frames are one slice each). */
void video_set_frame_threads(bool on);
/* The open decoder's thread count. */
int video_threads(void);
/* Before a stream starts: the decode threads' priority (default 0). */
void video_set_decode_priority(int priority);

/* A decoded frame's latency so far, in ms, and when it was decoded (LiGetMicroseconds' clock). */
typedef struct {
    uint64_t decoded_us;
    float host_ms;      /* the PC's capture and encode; -1 if the host doesn't say */
    float receive_ms;   /* first to last packet */
    float decode_ms;    /* frame complete to decoded, queue included */
} FrameTimes;

/* The newest decoded frame not yet taken, or NULL; the caller frees it with av_frame_free. times (if not NULL) gets
 * its latency so far. */
struct AVFrame *video_take_frame(FrameTimes *times);
/* AirPlay (frame threads): the newest decoded frame due by now_us (LiGetMicroseconds), older ones dropped, or NULL
 * if none is due yet. A frame is due a delay after the time its sender meant it shown: long enough to cover how late
 * frames have come out of the decoder lately (network and decoding hiccups), so they show evenly, one a refresh, as
 * the sender timed them, rather than in bursts. */
struct AVFrame *video_take_paced_frame(uint64_t now_us, FrameTimes *times);
/* DEBUG: show frames this many ms after the phone sent them, fixed (0: the adaptive delay). */
void video_set_pacing_fixed(int ms);   /* times: as video_take_frame's */
/* Waits up to timeout_us for a decoded frame to be waiting; whether one is. */
bool video_wait_frame(uint32_t timeout_us);

typedef struct {
    uint32_t decoded;      /* frames decoded since the stream started */
    uint32_t dropped;      /* decoded frames replaced before the renderer took them */
    uint32_t errors;       /* decode errors (each asks the host for an IDR frame) */
    float decode_ms_avg;   /* average decode time over the last second */
    int cabac;             /* entropy coding the host's stream uses: 1 CABAC, 0 CAVLC, -1 not seen yet */
    bool mpeg2;            /* the host's stream is MPEG-2 (no entropy coder to tell apart, no deblocking) */
    /* What an H.264 stream leaves the decoder to do, read from the stream itself: STREAM_LEAN costs the console
     * about half of STREAM_FULL (decbench: 11.9 against 23.1 ms a 1080p frame at 11.5 Mbit/s). */
    int stream_kind;
    bool fast_decode;
    /* Latency, last second's average a decoded frame, in ms: the host's capture and encode (-1 if it doesn't say),
     * first to last packet of a frame, and frame complete to decoded (queue included). */
    float host_ms, receive_ms, decode_latency_ms;
    float pace_delay_ms;   /* AirPlay: how long after the sender meant a frame shown it is shown (video_take_paced_frame) */
} VideoStats;

void video_get_stats(VideoStats *stats);
/* Lost frames and the last frames' arrival times (the ping fields are left alone). */
void video_get_net_stats(NetStats *net);

/* Whether FFmpeg decoded the frame into GPU-readable memory as linear R8 planes (render.c then draws it in place). */
bool video_frame_in_gpu_memory(const struct AVFrame *frame);
