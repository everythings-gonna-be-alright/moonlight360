/*
 * Moonlight 360: a Moonlight game-streaming client prototype for the Xbox 360 (xsdk).
 *
 * Opens on a settings menu (saved to moonlight.ini beside the .xex). Connect pairs with Sunshine (showing a PIN),
 * launches the app and streams it:
 * H.264 decoded by FFmpeg on the CPU, drawn with the GPU; Opus audio; controllers 1-4 sent to the host.
 * Hold Back for a second while streaming for the stream menu (resume, main menu, quit the app on the PC). The log is moonlight360.log beside the .xex.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <libavcodec/avcodec.h>

#include "airplay/airplay.h"
#include "host/apps.h"
#include "stream/audio.h"
#include "platform/devreturn.h"
#include "host/discover.h"
#include "core/diag.h"
#include "ui/gfx.h"
#include "ui/theme.h"
#include "core/perf.h"
#include "core/callcount.h"
#include "core/config.h"
#include "core/lang.h"
#include "core/update.h"
#include "core/version.h"
#include "stream/input.h"
#include "core/logbuf.h"
#include "ui/menu.h"
#include "platform/netfix.h"
#include "ui/overlay.h"
#include "ui/nowplaying.h"
#include "ui/photoview.h"
#include "ui/typetext.h"
#include "stream/render.h"
#include "stream/session.h"
#include "ui/ui.h"
#include "ui/uisound.h"
#include "stream/video.h"
#include "xsdk/gpu.h"
#include "xsdk/kernel.h"
#include "xsdk/net.h"
#include "xsdk/present.h"
#include "xsdk/text.h"
#include "xsdk/thread.h"

#define CONFIG_PATH "moonlight.ini"
#define TITLE "Moonlight 360"

enum {
    BUFFERS = 2,
    UI_WIDTH = 1280,   /* what the menus, the HUD and the stream menu are laid out for */
    /* Rumble commands passed on to the pads a second while the link is Wi-Fi; 0: none. With every command passed on
     * (30 to 50 a second in a racing game) three streams of three stopped receiving within 16 to 26 s; with none, the
     * same stream at 30 Mbit/s ran until it was stopped (logs, 2026-11-24). */
    WIFI_RUMBLE_PER_SECOND = 0,
    UI_HEIGHT = 720,
    SWAP_INTERVAL = 1,
    BEGIN_TIMEOUT_MS = 5000,

    /* Held for MENU_HOLD_MS while streaming: opens the stream menu. */
    MENU_HOLD_MS = 1000,
};

/* The menus' background (theme.h THEME_BG): each resolve clears the target to it for the next frame, so the background
 * needs no draw at all. */
static const uint32_t CLEAR_ARGB = 0xFF0E0E10;

/* XAM's network starts with 32 TCP sockets, 8 UDP and 16 KB buffers. Every pairing/launch request and every RTSP
 * message opens a new TCP connection, and closed ones can linger, so a second connection attempt could run out;
 * the stream's UDP sockets want bigger buffers too. XAM takes up to 232 sockets of each kind and 63 KB buffers
 * (xsdk docs/GUIDE.md, "Sockets"). xsdk reads this before main. */
const XsdkNetworkLimits xsdk_network_limits = {
    .stream_sockets = 200,
    .datagram_sockets = 32,
    .receive_kb = 63,
    .send_kb = 63,
};

/* newlib syscall xsdk does not provide; FFmpeg pulls it in through clock(). */
#include <sys/times.h>
clock_t times(struct tms *buf)
{
    (void)buf;
    return (clock_t)-1;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000;
}

static bool any_pressed(const InputState *in, uint16_t buttons)
{
    for (int i = 0; i < INPUT_PADS; i++)
        if (in->pressed[i] & buttons)
            return true;
    return false;
}

/* Stats line, refreshed once a second. */
/* Lost frames and arrivals from video.c, the ping from moonlight-common-c (its ENet estimate). */
static void net_stats(NetStats *net)
{
    video_get_net_stats(net);
    uint32_t rtt, variance;
    if (LiGetEstimatedRttInfo(&rtt, &variance)) {
        net->rtt_ms = (int)rtt;
        net->rtt_var_ms = (int)variance;
    } else {
        net->rtt_ms = net->rtt_var_ms = -1;
    }
}

/* Display latency: from a frame's decoding to its flip, which is when xsdk_present_begin next returns (with two front
 * buffers it waits for the frame queued last to show). On LiGetMicroseconds' clock, like video.c's times. */
static FrameTimes queued;   /* the frame queued last, if it was a new one; decoded_us 0 if not */
static HudHistory history;  /* the detailed HUD's graphs */
static int history_rtt_ms;  /* the ping, refreshed once a second, for the latency graph's network part */
static struct {
    uint64_t start_us;
    double sum_ms;
    uint32_t frames;
    float avg_ms;   /* last second's; -1 before there is one */
} display = { .avg_ms = -1.0f };

static void display_flipped(void)
{
    const uint64_t now = LiGetMicroseconds();
    if (queued.decoded_us) {
        const float display_ms = (float)(now - queued.decoded_us) / 1000.0f;
        display.sum_ms += display_ms;
        display.frames++;
        /* This frame's latency, part by part, for the graph. */
        float *parts = history.latency[history.latency_next];
        parts[0] = queued.host_ms > 0 ? queued.host_ms : 0.0f;
        parts[1] = (history_rtt_ms > 0 ? history_rtt_ms / 2.0f : 0.0f) + queued.receive_ms;
        parts[2] = queued.decode_ms;
        parts[3] = display_ms;
        history.latency_next = (history.latency_next + 1) % HUD_HISTORY;
        if (history.latency_count < HUD_HISTORY)
            history.latency_count++;
        queued.decoded_us = 0;
    }
    if (now - display.start_us >= 1000000) {
        display.avg_ms = display.frames ? (float)(display.sum_ms / display.frames) : display.avg_ms;
        display.start_us = now;
        display.sum_ms = 0;
        display.frames = 0;
    }
}

/* Low-latency display: when the next refresh comes, so the drawing loop can wait for a new frame only while there is
 * still time to draw it before then. xsdk counts refreshes (XsdkPresentStats.vblanks) but doesn't time them, so they
 * are timed here: xsdk_present_begin returns shortly after a refresh, the period is the long-run average, and the
 * earliest-seen time of a count (counts times the period off) is when refreshes happen. Works for any TV mode.
 * The time kept for drawing (reserve) grows by a millisecond whenever a frame missed the refresh it was drawn for, and
 * shrinks very slowly while none do. */
static struct {
    bool started;
    uint64_t t0_us;           /* first sample */
    uint32_t v0;
    double period_us;
    double phase_us;          /* time of refresh v0, best estimate */
    double reserve_us;
    uint32_t target_vblank;   /* the refresh the frame queued last was drawn for; 0 if none */
    uint32_t frames, misses;  /* frames drawn the low-latency way, and those that missed their refresh */
} refresh;

static void refresh_reset(void)
{
    memset(&refresh, 0, sizeof refresh);
    refresh.period_us = 1000000.0 / 60.0;
    refresh.reserve_us = 5000.0;
}

/* Right after xsdk_present_begin: learns the refresh timing; returns how long until the next refresh, in us. */
static double refresh_sample(uint32_t *vblank_now)
{
    XsdkPresentStats st;
    xsdk_present_stats(&st);
    const uint64_t now = LiGetMicroseconds();
    *vblank_now = st.vblanks;
    if (!refresh.started) {
        refresh.started = true;
        refresh.t0_us = now;
        refresh.v0 = st.vblanks;
        refresh.phase_us = (double)now;
    }
    const uint32_t counted = st.vblanks - refresh.v0;
    if (counted >= 120)   /* two seconds at 60 Hz before trusting the average */
        refresh.period_us = (double)(now - refresh.t0_us) / counted;
    /* This refresh began at or before now: the earliest such estimate is the closest. Let it drift up by 10 us a
     * sample, so a too-early estimate (a period off at first) doesn't stick. */
    const double began = (double)now - counted * refresh.period_us;
    refresh.phase_us = began < refresh.phase_us ? began : refresh.phase_us + 10.0;
    const double next = refresh.phase_us + (counted + 1) * refresh.period_us;
    return next > (double)now ? next - (double)now : 0.0;
}

/* After xsdk_present_begin: was the frame queued last on the refresh it was drawn for? */
static void refresh_check(uint32_t last_flip_vblank)
{
    if (!refresh.target_vblank)
        return;
    refresh.frames++;
    if (last_flip_vblank > refresh.target_vblank) {
        refresh.misses++;
        /* Capped: drawing takes about a millisecond (log, 2026-11-23), and misses come in short bursts whatever the
         * reserve, so a burst mustn't push it up to where most frames wait a refresh (12-13 ms display at 5 ms of
         * reserve, ~20 at 11). */
        refresh.reserve_us = refresh.reserve_us + 500.0 < 7000.0 ? refresh.reserve_us + 500.0 : 7000.0;
    } else {
        /* 0.5 ms up per miss, 5 us down per hit. */
        refresh.reserve_us = refresh.reserve_us - 5.0 > 3000.0 ? refresh.reserve_us - 5.0 : 3000.0;
    }
    refresh.target_vblank = 0;
}

static char stats_log_text[400];
static bool stats_log_due;
static int stats_qp = -1;   /* the HUD's last quantiser, for the log */
static struct {
    uint64_t sum_us, max_us;
    uint32_t frames;
} draw_time;   /* low-latency display: frame taken to frame queued, since the last stats_log */

/* The 5-second log lines and diagnostics, if due: after xsdk_present_end, off the frame's critical path. */
static void stats_log(bool diagnostics)
{
    if (!stats_log_due)
        return;
    stats_log_due = false;
    fputs(stats_log_text, stdout);
    PerfReadings perf;
    perf_get(&perf);
    if (perf.gpu >= 0)
        printf("[I] stats: GPU %d%%, CPU %d%% average (hw 0-5: %d %d %d %d %d %d), the frame's quantiser %d (the last "
               "second's average %d)\n", perf.gpu, perf.cpu_average, perf.cpu[0], perf.cpu[1], perf.cpu[2], perf.cpu[3],
               perf.cpu[4], perf.cpu[5], render_frame_qp(), stats_qp);
    static uint64_t calls_logged_us;
    const uint64_t now = LiGetMicroseconds();
    if (calls_logged_us && diagnostics)
        callcount_log((double)(now - calls_logged_us) / 1e6);
    calls_logged_us = now;
    if (refresh.frames) {
        printf("[I] stats: low-latency display: refresh %.3f ms, drawing reserve %.1f ms, drawing %.1f ms average "
               "%.1f ms longest, %u of %u frames missed their refresh\n", refresh.period_us / 1000.0,
               refresh.reserve_us / 1000.0, draw_time.frames ? draw_time.sum_us / 1000.0 / draw_time.frames : 0.0,
               draw_time.max_us / 1000.0, (unsigned)refresh.misses, (unsigned)refresh.frames);
        memset(&draw_time, 0, sizeof draw_time);
    }
    /* The heap walk and XAM's link query take long enough to make a frame miss its refresh: for a Moonlight session's
     * network troubles only, not while a phone mirrors. */
    if (diagnostics) {
        diag_log("streaming");
        netfix_log_datagrams();
    }
}

/* The stats HUD's figures, refreshed once a second; and every 5 s the log lines (written by stats_log). */
static void stats_update(HudStats *hud, uint32_t shown_frames, const Config *config)
{
    static uint64_t last_ms;
    static uint32_t last_decoded, last_shown, last_dropped, last_errors, last_gaps;
    /* Trouble per second for the last five, to show only what is recent. */
    enum { TROUBLE_SECONDS = 5 };
    static uint32_t trouble[TROUBLE_SECONDS][3];
    static unsigned second;
    uint64_t now = now_ms();
    if (now - last_ms < 1000)
        return;
    VideoStats v;
    AudioStats a;
    NetStats net;
    video_get_stats(&v);
    audio_get_stats(&a);
    net_stats(&net);
    history_rtt_ms = net.rtt_ms;
    if (v.decoded < last_decoded || shown_frames < last_shown) {   /* a new stream: counters started over */
        last_decoded = last_shown = last_dropped = last_errors = last_gaps = 0;
        memset(trouble, 0, sizeof trouble);
    }
    const float seconds = (now - last_ms) / 1000.0f;
    const float decoded_fps = (v.decoded - last_decoded) / seconds, shown_fps = (shown_frames - last_shown) / seconds;
    const bool first = last_ms == 0;
    second++;
    uint32_t *slot = trouble[second % TROUBLE_SECONDS];
    slot[0] = v.dropped - last_dropped;
    slot[1] = v.errors - last_errors;
    slot[2] = a.silent_frames - last_gaps;

    /* PC (the host's own figure) + network (half the ping, plus first to last packet) + decode (queue included)
     * + display (to the flip). */
    const float net_ms = (net.rtt_ms >= 0 ? net.rtt_ms / 2.0f : 0.0f) + v.receive_ms;
    *hud = (HudStats){
        .ready = !first && v.decoded > 0,
        .fps = shown_fps,
        .target_fps = (float)config->fps,
        .width = config->width,
        .height = config->height,
        .cabac = v.cabac,
        .mpeg2 = v.mpeg2,
        .stream_kind = v.stream_kind,
        .fast_decode = v.fast_decode,
        .host_ms = v.host_ms,
        .net_ms = net_ms,
        .decode_ms = v.decode_latency_ms,
        .display_ms = display.avg_ms,
    };
    stats_qp = hud->qp = render_average_qp();
    for (int i = 0; i < TROUBLE_SECONDS; i++) {
        hud->dropped += trouble[i][0];
        hud->errors += trouble[i][1];
        hud->audio_gaps += trouble[i][2];
    }

    /* Every 5 s into the log too, so a freeze shows up there; written by stats_log after the frame is queued,
     * since the diagnostics (heap walk, XAM's link query) take long enough to make a frame miss its refresh. */
    static unsigned logged;
    if (++logged % 5 == 0) {
        char latency[160];
        if (hud->display_ms < 0)
            snprintf(latency, sizeof latency, "latency: measuring");
        else
            snprintf(latency, sizeof latency, "latency %.0f%s ms = PC %.0f + net %.0f + decode %.0f + display %.0f",
                     (v.host_ms > 0 ? v.host_ms : 0) + net_ms + v.decode_latency_ms + display.avg_ms,
                     v.host_ms < 0 ? "+" : "", v.host_ms, net_ms, v.decode_latency_ms, display.avg_ms);
        snprintf(stats_log_text, sizeof stats_log_text,
                 "[I] stats: decode %.0f fps (%.1f ms)  shown %.0f fps  dropped %u  errors %u  audio gaps %u  %s%s%s"
                 "  ping %d ms (+-%d)  loss %.1f%% (%u frames)\n[I] stats: %s\n",
                 decoded_fps, v.decode_ms_avg, shown_fps, (unsigned)v.dropped, (unsigned)v.errors,
                 (unsigned)a.silent_frames, v.mpeg2 ? "MPEG-2" : v.cabac < 0 ? "" : v.cabac ? "CABAC" : "CAVLC",
                 v.stream_kind == STREAM_LEAN ? " lean" : v.stream_kind == STREAM_NO_DEBLOCK ? " no-deblock" : "",
                 v.fast_decode ? "  skip deblocking" : "", net.rtt_ms,
                 net.rtt_var_ms, net.loss_pct, (unsigned)net.lost_frames, latency);
        stats_log_due = true;
    }
    last_ms = now;
    last_decoded = v.decoded;
    last_shown = shown_frames;
    last_dropped = v.dropped;
    last_errors = v.errors;
    last_gaps = a.silent_frames;
}

/* Automatic test mode: devlaunch passes "autotest seconds=N draw=0/1 decode=0/1 tiled=0/1 packet=N bitrate=N
 * width=N height=N fps=N fast=0/1". The app connects by itself, streams N seconds, stops, logs
 * "AUTOTEST RESULT ..." and exits back to the launcher. Settings are overridden for the run, not saved. */
typedef struct {
    bool on;
    int seconds;
    bool tiled;
    /* "ladder=5000,10000,20000p1080,10000i250": one session after another while each survives, at these bitrates in
     * kbit/s; "p" and a number is the stage's picture height (16:9), "i" and a number adds a turning stick sending
     * that many controller events a second (input_set_fake). For finding what makes the console's Wi-Fi stop
     * receiving, with nobody at the controller. */
    struct {
        int bitrate_kbps, fake_input, height;
    } stages[12];
    int stage_count;
} Autotest;

static int arg_int(const char *args, const char *key, int fallback)
{
    char pattern[32];
    snprintf(pattern, sizeof pattern, "%s=", key);
    const char *p = strstr(args, pattern);
    return p ? atoi(p + strlen(pattern)) : fallback;
}

static bool log_forced;

/* The Other tab's Logging: off drops every line from here on, on lets them through again. */
static void apply_logging(const Config *c)
{
    static int was = -1;
    const bool on = c->logging || log_forced;
    if (on == was)
        return;
    if (!on)
        printf("[I] log: off from here; Other > Logging turns it on\n");
    logbuf_set_logging(on);
    if (on && was != -1)
        printf("[I] log: on again\n");
    was = on;
}

static Autotest parse_autotest(Config *c)
{
    Autotest t = { .on = false, .seconds = 120, .tiled = true };
    const char *args = devreturn_args();
    if (!strstr(args, "autotest"))
        return t;
    t.on = true;
    /* The run's overrides stay out of moonlight.ini: until 2026-11-24 a save at the stream's start (the app's id,
     * the PC's MAC address) wrote them there, and a "decode=0" test left the user with no picture afterwards. */
    config_set_read_only(true);
    t.seconds = arg_int(args, "seconds", 120);
    t.tiled = arg_int(args, "tiled", 1) != 0;
    c->draw = arg_int(args, "draw", c->draw) != 0;
    c->decode = arg_int(args, "decode", c->decode) != 0;
    c->fast_decode = arg_int(args, "fast", c->fast_decode) != 0;
    c->audio_output = arg_int(args, "audio", 1) != 0;
    c->keepalive_pps = arg_int(args, "keepalive", c->keepalive_pps);
    c->input = arg_int(args, "input", 1) != 0;
    c->rumble = arg_int(args, "rumble", c->rumble) != 0;
    printf("[I] AUTOTEST: rumble commands %s\n", c->rumble ? "passed on to the pads" : "DROPPED (test)");
    input_set_fake_rumble(arg_int(args, "fakerumble", 0), arg_int(args, "fakerumblefor", 0));
    c->audio_packet_ms = arg_int(args, "audiodur", c->audio_packet_ms);
    c->audio_on_host = arg_int(args, "hostaudio", c->audio_on_host) != 0;
    netfix_set_nonblocking_waits(arg_int(args, "nonblock", 0) != 0);
    logbuf_set_enabled(arg_int(args, "logbuf", 1) != 0);
    printf("[I] AUTOTEST: log during the stream %s\n",
           arg_int(args, "logbuf", 1) ? "kept in memory" : "written to the file line by line (old behaviour)");
    c->net_priority = arg_int(args, "netprio", c->net_priority);
    c->decode_priority = arg_int(args, "decprio", c->decode_priority);
    printf("[I] AUTOTEST: network threads at priority %d, decode threads at %d\n", c->net_priority,
           c->decode_priority);
    printf("[I] AUTOTEST: controller input %s\n", c->input ? "on" : "OFF (test)");
    const char *host = strstr(args, "host=");
    if (host) {
        /* e.g. host=192.168.1.20: another host for this test run */
        sscanf(host + 5, "%63s", c->host);
    }
    const char *app = strstr(args, "app=");
    if (app) {
        /* e.g. app=Forza_Horizon_6: another app for this test run, its spaces written as underscores */
        sscanf(app + 4, "%63s", c->app);
        for (char *ch = c->app; *ch; ch++)
            if (*ch == '_')
                *ch = ' ';
        c->app_id = 0;
    }
    c->packet_size = arg_int(args, "packet", c->packet_size);
    c->slices = arg_int(args, "slices", c->slices);
    c->codec = arg_int(args, "mpeg2", c->codec == CODEC_MPEG2) ? CODEC_MPEG2 : CODEC_H264;
    {
        /* The decoder's speed-ups by bit (patches/ffmpeg-xenon-vmx128.patch, h264dec.h), for a before and after on
         * a real stream: mpeg2fast=0 takes MPEG-2's three off, tune=N sets them all. */
        extern int ff_xenon_tune;
        if (!arg_int(args, "mpeg2fast", 1))
            ff_xenon_tune &= ~(1024 | 2048 | 4096);
        ff_xenon_tune = arg_int(args, "tune", ff_xenon_tune);
        if (strstr(args, "mpeg2fast") || strstr(args, "tune"))
            printf("[I] dev: decoder speed-ups 0x%x (MPEG-2's vector code %s)\n", (unsigned)ff_xenon_tune,
                   (ff_xenon_tune & (1024 | 2048 | 4096)) == (1024 | 2048 | 4096) ? "on" : "OFF");
    }
    c->bitrate_kbps = arg_int(args, "bitrate", c->bitrate_kbps);
    for (const char *p = strstr(args, "ladder="); p && t.stage_count < 12;) {
        p = t.stage_count ? p + 1 : p + 7;
        char *end;
        const long kbps = strtol(p, &end, 10);
        if (end == p || kbps <= 0)
            break;
        t.stages[t.stage_count].bitrate_kbps = (int)kbps;
        while (*end == 'i' || *end == 'p') {
            const char what = *end;
            const long value = strtol(end + 1, &end, 10);
            if (what == 'i')
                t.stages[t.stage_count].fake_input = value > 0 ? (int)value : 250;
            else
                t.stages[t.stage_count].height = (int)value;
        }
        t.stage_count++;
        p = *end == ',' ? end : NULL;
    }
    if (t.stage_count)
        c->bitrate_kbps = t.stages[0].bitrate_kbps;
    if (t.stage_count && t.stages[0].height) {
        c->height = t.stages[0].height;
        c->width = c->height * 16 / 9;
    }
    c->width = arg_int(args, "width", c->width);
    c->height = arg_int(args, "height", c->height);
    c->fps = arg_int(args, "fps", c->fps);
    printf("[I] AUTOTEST: host %s\n", c->host);
    printf("[I] AUTOTEST: \"%s\" -> %d s, %dx%d %d fps %d kbps, packet %d, decode %d, draw %d, audio output %d, %s textures\n", args,
           t.seconds, c->width, c->height, c->fps, c->bitrate_kbps, c->packet_size, c->decode, c->draw,
           c->audio_output, t.tiled ? "tiled" : "linear");
    return t;
}

static const char *const STEP_NAMES[SESSION_STEPS] = { N_("Reach PC"), N_("Pair"), N_("Start app"), N_("Stream"),
                                                       N_("Picture") };

/* The connection's progress: its steps, the one under way with what it's doing. */
static void draw_progress(uint32_t width, uint32_t height, const Config *config, SessionStep step, const char *detail)
{
    char title[96], subtitle[160];
    gfx_fit(title, sizeof title, config->app, 22);
    snprintf(subtitle, sizeof subtitle, T("on %s  \xC2\xB7  %d\xC3\x97%d  \xC2\xB7  %d fps  \xC2\xB7  %d Mbps"),
             config->host_name[0] ? config->host_name : config->host, config->width, config->height, config->fps,
             config->bitrate_kbps / 1000);
    char translated[512];   /* the session's words, written in English (stream/session.c) */
    ui_draw_progress(width, height, title, subtitle, STEP_NAMES, SESSION_STEPS, (int)step,
                     detail ? lang_text(detail, translated, sizeof translated) : NULL);
}

static void draw_status(uint32_t width, uint32_t height, const SessionView *view, const Config *config, bool stopping)
{
    if (view->state == SESSION_PAIRING && view->pin[0]) {
        ui_draw_status(width, height, T("Pair with your PC"),
                       T("Open Sunshine's web UI on the PC, go to the PIN page and enter this code. "
                         "Name the device Xbox 360. This is needed once."),
                       view->pin, true);
        return;
    }
    const bool busy = view->state == SESSION_WORKING || view->state == SESSION_IDLE;
    if (busy && !stopping) {
        draw_progress(width, height, config, view->step, view->text);
        return;
    }
    char translated[512];
    ui_draw_status(width, height, busy ? T("Stopping") : T("Stopped"), lang_text(view->text, translated, sizeof translated),
                   NULL, busy);
}

/* Leaving a stream from its menu: the game's last picture stays and dims, and a card says what's happening while
 * the session winds down (a moment, or a few seconds when the game is quit on the PC); then the menu fades in
 * (menu_back_since). Instead of a cut to a black "Stopping" screen. */
enum { CLOSE_DIM = 20, CLOSE_CARD = 18, MENU_BACK = 24 };
static uint32_t closing_since;     /* the frame a stop was asked for from the stream menu (0: none) */
static bool closing_quits;         /* the game is being quit on the PC (else only the stream ends) */
static uint32_t menu_back_since;   /* the frame the menu came back after a stream (0: not just now) */

static float ease_out_cubic(float t)
{
    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
}

static void draw_closing(uint32_t width, uint32_t height, uint32_t target_width, uint32_t target_height,
                         const char *app)
{
    const uint32_t age = gfx_frame() - closing_since;
    if (!render_draw(target_width, target_height))
        ui_draw_background(width, height);
    ui_draw_veil(width, height, 0.86f * ease_out_cubic((float)age / CLOSE_DIM));

    const float t = ease_out_cubic((float)((int)age - 4) / CLOSE_CARD);
    if (t <= 0.0f)
        return;
    char title[160], sub[160], name[96];
    gfx_fit_width(name, sizeof name, app && app[0] ? app : "", 1, 300);
    if (closing_quits) {
        snprintf(title, sizeof title, T("Closing %s"), name);
        snprintf(sub, sizeof sub, "%s", T("The game closes on the PC"));
    } else {
        snprintf(title, sizeof title, "%s", T("Leaving the stream"));
        snprintf(sub, sizeof sub, "%s", T("The game keeps running on the PC"));
    }
    int32_t tw = gfx_text_width(title, 1);
    if (gfx_text_width(sub, 1) > tw)
        tw = gfx_text_width(sub, 1);
    const float w = (float)(28 + 44 + 20 + tw + 32), h = 92.0f;
    const float cx = (float)width / 2.0f, cy = (float)height / 2.0f;
    const float x = cx - w / 2.0f, y = cy - h / 2.0f;
    const uint32_t a = (uint32_t)(t * 255.0f);
#define CLOSE_FADED(c) ((((uint32_t)(((c) >> 24) * a / 255)) << 24) | ((c) & 0xFFFFFF))
    gfx_scale_begin(0.94f + 0.06f * t, cx, cy);   /* settles in from a little smaller */
    gfx_shadow(x, y + 10.0f, w, h, 24.0f, 36.0f, CLOSE_FADED(0x90000000));
    gfx_rect(x, y, w, h, 24.0f, CLOSE_FADED(THEME_BORDER));
    gfx_rect(x + 1.0f, y + 1.0f, w - 2.0f, h - 2.0f, 23.0f, CLOSE_FADED(0xF51C1C20));
    gfx_spinner(x + 28.0f + 22.0f, cy, 16.0f, CLOSE_FADED(THEME_TEXT));
    gfx_text((int32_t)(x + 28 + 44 + 20), (int32_t)(cy - 24), 1, CLOSE_FADED(THEME_TEXT), title);
    gfx_text((int32_t)(x + 28 + 44 + 20), (int32_t)(cy + 2), 1, CLOSE_FADED(THEME_TEXT_2), sub);
    gfx_scale_end();
#undef CLOSE_FADED
}

/* The picture, or while it hasn't come the connecting screen. In the Fresh look the first picture doesn't cut in: the
 * connecting screen fades to the background (the picture under it, hidden), then the picture fades in, 0.6 s in all. */
static void draw_picture(uint32_t width, uint32_t height, uint32_t target_width, uint32_t target_height,
                         const Config *config)
{
    enum { OUT = 14, IN = 22 };
    static uint32_t since;
    if (!render_draw(target_width, target_height)) {
        since = 0;
        draw_progress(width, height, config, SESSION_STEP_PICTURE, T("Waiting for the first frame from the PC\xE2\x80\xA6"));
        return;
    }
    if (!since)
        since = gfx_frame();
    const uint32_t age = gfx_frame() - since;
    if (age < OUT) {
        ui_draw_veil(width, height, 1.0f);
        draw_progress(width, height, config, SESSION_STEP_PICTURE, "");
        ui_draw_veil(width, height, (float)age / OUT);
    } else if (age < OUT + IN) {
        ui_draw_veil(width, height, 1.0f - (float)(age - OUT) / IN);
    }
}

/* A phone's mirrored screen, as draw_picture shows a PC's: until its first frame the menu (its AirPlay line says
 * what's coming); then, in the Fresh look, the menu fades to the background and the picture fades in. */
static uint32_t mirror_since;   /* the frame the picture first came on (0: not yet); main() clears it at the end */

/* A video full screen on a phone turned to landscape (YouTube, a player): the phone's screen is wider than 16:9
 * (an iPhone's about 2.17:1), so the video has black bars beside it on the phone and the TV puts more above and
 * below the lot. Those beside it are cut off, the video filling the TV. Every 4th frame columns of the brightness
 * plane are sampled from each side inwards; bars at both sides of at least PILLAR_MIN of the width, about as wide as
 * each other, with something in the middle, PILLAR_STEADY times running switch the cut on (as many without, off: a
 * dark scene doesn't, its bars still there). Never past 16:9, so a dark scene's edges can't cut into the video. The
 * cut slides in and out over a few frames. */
enum { PILLAR_STEADY = 8, PILLAR_DARK = 28 };
#define PILLAR_MIN 0.04f
static struct {
    bool on;
    int streak;     /* analyses in a row that disagree with on */
    float side;     /* the share of the width cut off at each side, while on */
    float shown;    /* the cut drawn, sliding to side (or 0) */
} pillars;

/* Every 8th pixel of column x at most PILLAR_DARK (video black is 16). */
static bool column_dark(const uint8_t *y, int stride, int x, int height)
{
    for (int row = 0; row < height; row += 8)
        if (y[(ptrdiff_t)row * stride + x] > PILLAR_DARK)
            return false;
    return true;
}

static void pillars_reset(void)
{
    memset(&pillars, 0, sizeof pillars);
    render_set_crop_sides(0.0f);
}

static void pillars_analyze(const AVFrame *f)
{
    static unsigned count;
    if (++count % 4 || f->format != AV_PIX_FMT_YUV420P || (float)f->width < 1.4f * (float)f->height)
        return;   /* landscape pictures only */
    const uint8_t *y = f->data[0];
    const int stride = f->linesize[0], w = f->width, h = f->height;
    if (column_dark(y, stride, w / 2, h) && column_dark(y, stride, w / 3, h))
        return;   /* black in the middle too (a video loading): says nothing */
    int left = 0, right = 0;
    while (left < w / 4 && column_dark(y, stride, left, h))
        left += 2;
    while (right < w / 4 && column_dark(y, stride, w - 1 - right, h))
        right += 2;
    const float l = (float)left / (float)w, r = (float)right / (float)w;
    float most = (1.0f - (float)h * 16.0f / 9.0f / (float)w) / 2.0f;   /* a side's share, at 16:9 left */
    most = most > 0.0f ? most : 0.0f;
    const bool bars = most > 0.0f && l >= PILLAR_MIN && r >= PILLAR_MIN && fabsf(l - r) < 0.02f;
    float side = (l + r) / 2.0f + 0.002f;   /* and the bars' soft edge */
    side = side < most ? side : most;
    if (bars == pillars.on) {
        pillars.streak = 0;
        if (bars && fabsf(side - pillars.side) > 0.01f)
            pillars.side = side;   /* a video of another shape */
        return;
    }
    if (++pillars.streak < PILLAR_STEADY)
        return;
    pillars.streak = 0;
    pillars.on = bars;
    pillars.side = bars ? side : 0.0f;
    printf("[I] airplay: %s\n", bars ? "a video full screen in landscape: the black bars beside it cut off"
                                      : "the phone's whole screen again");
}

/* Once a frame: the cut drawn a step nearer the one wanted. */
static void pillars_slide(void)
{
    const float want = pillars.on ? pillars.side : 0.0f, step = (want - pillars.shown) * 0.15f;
    pillars.shown = fabsf(want - pillars.shown) < 0.001f ? want : pillars.shown + step;
    render_set_crop_sides(pillars.shown);
}

/* What the controller does while a phone mirrors, at the bottom of the picture once it is in: it rises, stays
 * MIRROR_HELP_FRAMES, and sinks away. age counts from the picture's arrival. */
enum { MIRROR_HELP_FRAMES = 240, MIRROR_HELP_SLIDE = 16 };
static void draw_mirror_help(uint32_t width, uint32_t height, uint32_t age)
{
    static const struct {
        char button;
        const char *label;
    } hints[] = { { 'B', N_("Stop mirroring") }, { 'Y', N_("Stats") } };
    enum { HINTS = sizeof hints / sizeof hints[0], PAD = 22, ROW_H = 44, BOTTOM = 32, BUTTON = 28 };
    if (age == 0 || age >= MIRROR_HELP_FRAMES + 2 * MIRROR_HELP_SLIDE)
        return;
    /* Eased in and out: 0 hidden below the screen, 1 in place. */
    float t = 1.0f;
    if (age < MIRROR_HELP_SLIDE)
        t = (float)age / MIRROR_HELP_SLIDE;
    else if (age > MIRROR_HELP_FRAMES + MIRROR_HELP_SLIDE)
        t = 1.0f - (float)(age - MIRROR_HELP_FRAMES - MIRROR_HELP_SLIDE) / MIRROR_HELP_SLIDE;
    t = t * t * (3.0f - 2.0f * t);
    int32_t row = -28;   /* as gfx_hint lays them out: button, 8, label, 28 */
    for (int i = 0; i < HINTS; i++)
        row += BUTTON + 8 + gfx_text_width(T(hints[i].label), 1) + 28;
    const int32_t w = row + 2 * PAD, x = ((int32_t)width - w) / 2;
    const float rest = (float)((int32_t)height - ROW_H - BOTTOM), drop = (float)(ROW_H + BOTTOM + 8);
    gfx_transform_begin(1.0f, 0.0f, rest, 0.0f, rest + drop * (1.0f - t));
    gfx_rect((float)x, rest, (float)w, ROW_H, ROW_H / 2.0f, 0xD0101014);
    int32_t hx = x + PAD;
    for (int i = 0; i < HINTS; i++)
        hx += gfx_hint(hx, (int32_t)rest + ROW_H / 2, hints[i].button, T(hints[i].label), THEME_TEXT);
    gfx_scale_end();
}

static void draw_mirror(uint32_t width, uint32_t height, uint32_t target_width, uint32_t target_height)
{
    enum { OUT = 14, IN = 22 };
    pillars_slide();
    if (!render_draw(target_width, target_height)) {
        mirror_since = 0;
        menu_draw(width, height);
        return;
    }
    if (!mirror_since)
        mirror_since = gfx_frame();
    const uint32_t age = gfx_frame() - mirror_since;
    if (age < OUT) {
        ui_draw_veil(width, height, 1.0f);
        menu_draw(width, height);
        ui_draw_veil(width, height, (float)age / OUT);
    } else if (age < OUT + IN) {
        ui_draw_veil(width, height, 1.0f - (float)(age - OUT) / IN);
    }
    draw_mirror_help(width, height, age > OUT + IN ? age - (OUT + IN) : 0);
}

/* The stream's HUD (the Stats setting, or the stream menu's choice): its figures once a second, and the load
 * graph's samples whenever the HUD is shown or not. For a Moonlight stream and an AirPlay phone's alike. */
static void draw_hud(uint32_t shown_frames, const Config *config, const AirplayStats *air)
{
    static HudStats hud;
    stats_update(&hud, shown_frames, config);
    hud.airplay = air != NULL;
    if (air && air->valid) {
        hud.kbit_s = air->kbit_s;
        hud.threads = air->threads;
        hud.queued_peak = air->queued_peak;
        hud.delay_ms = air->delay_ms;
    }
    PerfReadings perf;
    perf_get(&perf);
    static uint32_t last_sample;
    if (perf.sample != last_sample && perf.cpu_average >= 0) {
        last_sample = perf.sample;
        int peak = 0;
        for (int hw = 0; hw < 6; hw++)
            peak = perf.cpu[hw] > peak ? perf.cpu[hw] : peak;
        history.cpu[history.load_next] = (uint8_t)perf.cpu_average;
        history.cpu_peak[history.load_next] = (uint8_t)peak;
        history.gpu[history.load_next] = (uint8_t)(perf.gpu < 0 ? 0 : perf.gpu);
        history.load_next = (history.load_next + 1) % HUD_HISTORY;
        if (history.load_count < HUD_HISTORY)
            history.load_count++;
    }
    if (config->stats_mode != STATS_OFF) {
        static NetStats net;   /* 90 arrivals: off the stack */
        net_stats(&net);
        ui_draw_stats(config->stats_mode, config->hud_corner, config->hud_size, &hud, &perf, &net, &history);
    }
}

/* Headless automatic test ("autotest ui=0 ..."): Moonlight's session with no GPU, display, text or controller
 * calls at all, and nothing logged while the stream runs. The baseline to add the app's parts back onto. */
static int run_headless(void)
{
    static Config config;
    config_load(CONFIG_PATH, &config);
    Autotest test = parse_autotest(&config);
    printf("[I] AUTOTEST: HEADLESS (no GPU, display, text or controller calls)\n");
    enum { ATTEMPTS = 5, RETRY_MS = 10000, TICK_MS = 100 };
    for (int attempt = 1; attempt <= ATTEMPTS; attempt++) {
        session_start(&config);
        uint64_t stream_start = 0;
        bool stopped = false;
        SessionView view;
        for (;;) {
            usleep(TICK_MS * 1000);
            session_get_view(&view);
            if (view.state == SESSION_FAILED || view.state == SESSION_ENDED)
                break;
            if (view.state != SESSION_STREAMING || stopped)
                continue;
            if (!stream_start)
                stream_start = now_ms();
            /* A timeline of what each socket has received, once a second (kept in memory until the end). */
            static uint64_t last_line;
            if (now_ms() - last_line >= 1000) {
                char counts[160];
                netfix_snapshot(counts, sizeof counts);
                printf("[I] t+%4.1f s received: %s\n", (now_ms() - stream_start) / 1000.0, counts);
                last_line = now_ms();
            }
            AVFrame *frame = video_take_frame(NULL);
            if (frame)
                av_frame_free(&frame);
            if (now_ms() - stream_start >= (uint64_t)test.seconds * 1000) {
                stopped = true;
                session_request_stop(false);
            }
        }
        unsigned streamed = stream_start ? (unsigned)((now_ms() - stream_start) / 1000) : 0;
        session_stop();
        logbuf_end();
        VideoStats v;
        video_get_stats(&v);
        netfix_log_datagrams();
        printf("[I] AUTOTEST: %u video frames received/decoded, %u decode errors\n", (unsigned)v.decoded,
               (unsigned)v.errors);
        if (stopped) {
            printf("[I] AUTOTEST RESULT: SURVIVED %u s (%s)\n", streamed, view.text);
            break;
        }
        if (stream_start) {
            printf("[I] AUTOTEST RESULT: DIED after %u s of streaming (%s)\n", streamed, view.text);
            break;
        }
        printf("[I] AUTOTEST: attempt %d got no stream (%s)\n", attempt, view.text);
        if (attempt == ATTEMPTS)
            printf("[I] AUTOTEST RESULT: NO STREAM after %d attempts\n", ATTEMPTS);
        else
            usleep(RETRY_MS * 1000);
    }
    diag_log("headless end");
    printf("[I] exit\n");
    devreturn();
    return 0;
}

int main(void)
{
    printf("[I] " TITLE " " APP_VERSION " starting (build " __DATE__ " " __TIME__ ")\n");
    update_install_self();   /* a downloaded update starting: it takes the old .xex's place and starts as that */
    /* Above the decode workers that share core 0 with it (video.c), so drawing and input never wait a turn. */
    xsdk_thread_set_priority(XSDK_CURRENT_THREAD, 1, NULL);
    if (strstr(devreturn_args(), "autotest") && strstr(devreturn_args(), "ui=0"))
        return run_headless();
    if (!NT_SUCCESS(xsdk_gpu_open()) || !NT_SUCCESS(xsdk_text_open())) {
        printf("[E] GPU or text setup failed\n");
        return 1;
    }
    static Config config;
    const bool have_config = config_load(CONFIG_PATH, &config);
    lang_set((Lang)config.language);
    /* A 1920x1080 picture shown pixel for pixel on a 1080p output, where a 1280x720 one would be scaled up by the
     * console (xsdk's XSDK_DISPLAY_1080P, patches/xsdk-display-1080p.patch); on any other output the SDK falls back
     * to 1280x720 by itself. "display=720" in the dev server's arguments forces 1280x720. Ran on the console on
     * 2026-11-24: a 1080p60 stream for seven minutes, 3 of 26306 frames late, latency as at 1280x720. */
    const bool full_hd = arg_int(devreturn_args(), "display", 1080) == 1080;
    uint32_t target_width = 0, target_height = 0;
    if (!NT_SUCCESS(xsdk_present_open(full_hd ? XSDK_DISPLAY_1080P : XSDK_DISPLAY_720P, BUFFERS, SWAP_INTERVAL,
                                      &target_width, &target_height))) {
        printf("[E] display setup failed\n");
        return 1;
    }
    /* The menus and the HUD are laid out for 1280x720 and drawn in those units: on a larger target they grow with it.
     * The video fills the target whatever its size. */
    const uint32_t width = UI_WIDTH, height = UI_HEIGHT;
    /* A target past half of eDRAM (1920x1080 takes four fifths) has no room for a depth buffer behind it: colour goes
     * from the first tile, and resolves clear colour only. Nothing here uses depth. */
    const bool large_target = xsdk_gpu_target_tiles(target_width, target_height) * 2 > XSDK_EDRAM_TILES;
    if (large_target)
        xsdk_gpu_set_resolve_clears(true, false);
    if (!render_init() || !gfx_init())
        return 1;
    perf_start();
    printf("[I] display %ux%u\n", (unsigned)target_width, (unsigned)target_height);
    diag_log("start");

    if (!have_config)
        menu_set_message("Set the Host PC to the IP address of the PC running Sunshine, then Connect.");
    /* "restore=1" in the dev server's arguments: puts back what the automatic tests of 2026-11-24 overwrote in the
     * saved settings (see config_set_read_only): decoding, drawing and rumble on, 1080p60 at 30 Mbit/s. */
    if (arg_int(devreturn_args(), "restore", 0) && !strstr(devreturn_args(), "autotest")) {
        config.decode = config.draw = config.rumble = config.input = true;
        config.width = 1920;
        config.height = 1080;
        config.fps = 60;
        config.bitrate_kbps = 30000;
        config_save(CONFIG_PATH, &config);
        printf("[I] settings restored: decoding, drawing, rumble and input on, 1920x1080 60 fps 30000 kbps\n");
    }
    menu_open(&config, CONFIG_PATH);
    bool in_session = false;          /* a session was started and hasn't come back to the menu yet */
    Autotest autotest = parse_autotest(&config);
    menu_set_notices(!autotest.on && arg_int(devreturn_args(), "notices", 1));
    /* TEST, in the dev server's arguments: "updatefrom=0.4.0" compares releases with that version, so a release
     * that exists counts as newer and its download and checks run (it is never installed); "update=1" looks for an
     * update on this start whatever the setting says. */
    const char *update_from = strstr(devreturn_args(), "updatefrom=");
    if (update_from) {
        char version[16];
        snprintf(version, sizeof version, "%.*s", (int)strcspn(update_from + 11, " "), update_from + 11);
        update_set_test_version(version);
    }
    update_set_test_wrong_roots(arg_int(devreturn_args(), "updatewrongroots", 0) != 0);
    const bool update_on_start = (config.auto_update || arg_int(devreturn_args(), "update", 0)) && !autotest.on;
    /* TEST: "exitafter=40" leaves the app by itself after that many seconds in the menu, so a run nobody is at
     * the console for still sends its log back. */
    const uint64_t exit_after_ms = (uint64_t)arg_int(devreturn_args(), "exitafter", 0) * 1000;
    const uint64_t started_ms = now_ms();
    bool update_looked = false, update_chosen = false;
    airplay_set_record(arg_int(devreturn_args(), "aprecord", 0));   /* TEST: decbench's airplay mode */
    const char *apmodel = strstr(devreturn_args(), "apmodel=");   /* TEST: the Apple TV model announced */
    if (apmodel) {
        char model[32];
        snprintf(model, sizeof model, "%.*s", (int)strcspn(apmodel + 8, " "), apmodel + 8);
        airplay_set_test_model(model);
    }
    airplay_set_queue_max(arg_int(devreturn_args(), "apqueue", 0));   /* TEST: frames waiting to decode */
    airplay_set_queue_limit(arg_int(devreturn_args(), "aplimit", 0));   /* TEST: ms that count as late */
    airplay_set_debug_buffer(arg_int(devreturn_args(), "apdebug", 0));   /* DEBUG: network apart from decoder */
    /* An automatic test, or "log=1" in the dev server's arguments, logs whatever the setting says. */
    log_forced = autotest.on || arg_int(devreturn_args(), "log", 0) != 0;
    apply_logging(&config);
    render_set_tiled(autotest.tiled);
    if (config.input)
        input_start();   /* reads the pads ~1000 times a second and sends them while streaming (input.c) */
    uint64_t autotest_stream_start = 0, autotest_retry_at = 0;
    int autotest_stage = 0;
    /* The network's timeline in the log, once a second while a stream runs and the log is on. */
    uint64_t stream_started_ms = 0, net_line_ms = 0, net_changed_ms = 0;
    unsigned net_received = 0;
    bool net_dead_logged = false;
    bool on_wifi = false;
    const int wifi_rumble = arg_int(devreturn_args(), "wifirumble", WIFI_RUMBLE_PER_SECOND);
    uint64_t wifi_checked_ms = 0;
    bool autotest_stopped = false;
    int autotest_attempts = 1;
    enum { AUTOTEST_ATTEMPTS = 5, AUTOTEST_RETRY_MS = 10000 };
    /* Reconnect on start: straight to the last app, as Start streaming would. */
    bool reconnect = config.auto_resume && config.host[0] && config.app[0] && !autotest.on;
    if (reconnect)
        printf("[I] reconnecting to \"%s\" on %s on start\n", config.app, config.host);
    if (autotest.on) {
        uisound_close();   /* no-op: never opened under a test */
        session_start(&config);
        in_session = true;
    }

    uint32_t shown_frames = 0;
    uint64_t combo_held_since = 0;
    bool combo_released = true;
    bool stopping = false;            /* a stop was asked for; the flow is winding down */
    bool stopped_by_user = false;     /* through the stream menu */
    bool was_streaming = false;
    bool airplay_on = false;          /* the AirPlay receiver runs: its place in the menu is open */
    bool was_mirroring = false;
    bool running = true;
    while (running) {
        InputState input;
        if (config.input)
            input_poll(&input);
        else
            memset(&input, 0, sizeof input);   /* test switch: no XamInputGetState at all */
        /* An automatic retry starts before the session's state is read, so the new session isn't mistaken for the
         * failed one (that once stopped a working stream ten seconds in). */
        if (autotest_retry_at && now_ms() >= autotest_retry_at) {
            autotest_retry_at = 0;
            autotest_attempts++;
            menu_set_message(NULL);
            uisound_close();
            session_start(&config);
            in_session = true;
        }
        SessionView view;
        session_get_view(&view);
        bool streaming = in_session && view.state == SESSION_STREAMING && !stopping;
        /* AirPlay: the receiver is up whenever the menu is (the setting on); a phone that mirrors takes the TV. For
         * a Moonlight stream it stops, the stream having the network to itself, unless Music during games keeps it
         * up for a phone's music: mixed into the game's sound, its mirroring refused. */
        const bool want_airplay = config.airplay && !autotest.on && (!in_session || config.airplay_music_games);
        airplay_set_video_allowed(!in_session);
        /* Automatic updates: one look a start, once the menu has been up a few seconds and the network with it.
         * The setting turned on later looks at once (menu.c). */
        if (update_on_start && !update_looked && !in_session && now_ms() - started_ms > 3000) {
            update_looked = true;
            update_start();
        }
        if (exit_after_ms && !in_session && now_ms() - started_ms > exit_after_ms)
            running = false;
        /* TEST: "updateinstall=1" restarts into a downloaded update without asking, for a run nobody answers. */
        if (update_looked && !in_session && arg_int(devreturn_args(), "updateinstall", 0)) {
            UpdateView update;
            update_get_view(&update);
            if (update.state == UPDATE_READY) {
                update_chosen = true;
                running = false;
            }
        }
        /* Its settings changed (and no phone is on it): start it again with them. */
        static char airplay_settings[128];
        char now_settings[128];
        snprintf(now_settings, sizeof now_settings, "%s|%d|%d|%d|%d", config.airplay_name, config.airplay_width,
                 config.airplay_height, config.airplay_fps, config.airplay_delay_ms);
        if (airplay_on && strcmp(now_settings, airplay_settings) != 0 && !airplay_connected()) {
            printf("[I] airplay: settings changed; starting again\n");
            airplay_stop();
            airplay_on = false;
        }
        if (want_airplay && !airplay_on) {
            snprintf(airplay_settings, sizeof airplay_settings, "%s", now_settings);
            airplay_start(&config);
            airplay_on = true;
        } else if (!want_airplay && airplay_on) {
            airplay_stop();
            airplay_on = false;
        }
        const bool mirroring = airplay_on && airplay_mirroring() && !in_session;
        if (in_session && airplay_on && airplay_take_video_refused()) {
            /* A phone started mirroring during the game: its picture can't be shown, and sent on it would take the
             * game's network. Its session ends; the receiver stays up for music. */
            printf("[I] airplay: a phone tried to mirror during the game: its session ended\n");
            airplay_disconnect();
        }
        /* A connected phone's sound needs the console's one audio output: the menu's sounds give it up. */
        const bool airplay_busy = airplay_on && airplay_connected();
        if (mirroring && !was_mirroring) {
            printf("[I] airplay: mirroring on the TV\n");
            /* As for a Moonlight session: log lines to memory, not the USB storage. Each line written there is a
             * synchronous write, and the decode thread writing its line a second stalled for up to half a second
             * (2026-11-26), long enough to show as a freeze. */
            logbuf_begin();
            queued.decoded_us = 0;   /* the HUD's figures and graphs start over, as for a new stream */
            display.avg_ms = -1.0f;
            memset(&history, 0, sizeof history);
        }
        if (!mirroring && was_mirroring) {
            render_clear();
            mirror_since = 0;
            pillars_reset();
            if (!in_session)   /* a Moonlight session that took over keeps its own lines in memory */
                logbuf_end();
        }
        was_mirroring = mirroring;
        /* The PC's MAC address, as it reported it: kept for Wake-on-LAN. */
        if (in_session && view.mac[0] && strcmp(view.mac, config.host_mac) != 0) {
            snprintf(config.host_mac, sizeof config.host_mac, "%s", view.mac);
            config_save(CONFIG_PATH, &config);
        }

        if (autotest.on && streaming && !autotest_stream_start) {
            autotest_stream_start = now_ms();
            if (autotest.stage_count) {
                input_set_fake(autotest.stages[autotest_stage].fake_input);
                printf("[I] AUTOTEST STAGE %d of %d: %dx%d, %d kbps, %d synthetic controller events a second\n",
                       autotest_stage + 1, autotest.stage_count, config.width, config.height, config.bitrate_kbps,
                       autotest.stages[autotest_stage].fake_input);
            }
        }
        /* What each socket has received and sent so far, the controller events sent and the rumble commands taken:
         * the figures that tell what the console's network was carrying when it stopped. Kept in memory with the
         * rest of the log; written out at once if nothing arrives for four seconds, as the next thing is usually a
         * reboot. */
        if (streaming && !stream_started_ms) {
            stream_started_ms = net_changed_ms = net_line_ms = now_ms();
            net_received = netfix_received_total();
            net_dead_logged = false;
            on_wifi = netfix_on_wifi();
            /* Rumble: on a cable every command goes to the pad as it comes. On Wi-Fi each one passed on while the
             * stream arrives can stop the console's adapter receiving until a reboot, so there they are held to
             * wifi_rumble a second (WIFI_RUMBLE_PER_SECOND; the dev server's "wifirumble=N" for tests). */
            input_set_rumble_limit(!config.rumble ? 0 : on_wifi ? wifi_rumble : INPUT_RUMBLE_ALL);
            printf("[I] rumble: %s\n", !config.rumble ? "off (the setting)"
                                       : !on_wifi      ? "every command passed on (cable)"
                                       : wifi_rumble   ? "held back on Wi-Fi" : "off on Wi-Fi");
        } else if (!streaming) {
            stream_started_ms = 0;
        }
        if (streaming && now_ms() - net_line_ms >= 1000) {
            const unsigned received = netfix_received_total();
            const bool arrived = received != net_received;
            net_line_ms = now_ms();
            net_received = received;
            if (log_forced || config.logging) {
                char counts[200];
                netfix_snapshot(counts, sizeof counts);
                printf("[I] net t+%u s: %s| input %u rumble %u passed %u\n",
                       (unsigned)((net_line_ms - stream_started_ms) / 1000), counts, input_events_sent(),
                       input_rumbles(), input_rumbles_passed());
            }
            if (arrived) {
                net_changed_ms = net_line_ms;
                net_dead_logged = false;
            } else if (!net_dead_logged && net_line_ms - net_changed_ms >= 4000) {
                net_dead_logged = true;
                printf("[W] net: nothing received on any socket for 4 s\n");
                diag_log("nothing received");
                logbuf_flush();
            }
        }
        /* A failed or ended session returns to the menu, saying why. */
        if (in_session && (view.state == SESSION_FAILED || view.state == SESSION_ENDED)) {
            logbuf_end();   /* the stream is over: the log kept in memory goes to the file now */
            if (autotest.on) {
                unsigned streamed = autotest_stream_start ? (unsigned)((now_ms() - autotest_stream_start) / 1000) : 0;
                if (autotest_stopped)
                    printf("[I] AUTOTEST RESULT: SURVIVED %u s (%s)\n", streamed, view.text);
                else if (autotest_stream_start && stopped_by_user)
                    printf("[I] AUTOTEST RESULT: STOPPED BY THE USER after %u s (%s)\n", streamed, view.text);
                else if (autotest_stream_start)
                    printf("[I] AUTOTEST RESULT: DIED after %u s of streaming (%s)\n", streamed, view.text);
                else if (autotest_attempts < AUTOTEST_ATTEMPTS) {
                    /* Sunshine refuses a new session while it still holds one the console dropped: try again. */
                    printf("[I] AUTOTEST: attempt %d got no stream (%s); retrying in %d s\n", autotest_attempts,
                           view.text, AUTOTEST_RETRY_MS / 1000);
                    autotest_retry_at = now_ms() + AUTOTEST_RETRY_MS;
                } else
                    printf("[I] AUTOTEST RESULT: NO STREAM after %d attempts (%s)\n", autotest_attempts, view.text);
                input_set_fake(0);
                if (autotest_stopped && autotest_stage + 1 < autotest.stage_count) {
                    /* The stage survived: the next one, as a session of its own. */
                    autotest_stage++;
                    config.bitrate_kbps = autotest.stages[autotest_stage].bitrate_kbps;
                    if (autotest.stages[autotest_stage].height) {
                        config.height = autotest.stages[autotest_stage].height;
                        config.width = config.height * 16 / 9;
                    }
                    autotest_stream_start = 0;
                    autotest_stopped = false;
                    autotest_attempts = 0;
                    autotest_retry_at = now_ms() + 4000;
                } else if (autotest_stopped || autotest_stream_start || autotest_attempts >= AUTOTEST_ATTEMPTS)
                    running = false;
            }
            menu_set_message(view.text);
            in_session = false;
            stopping = false;
            overlay_close();
            if (closing_since) {   /* the closing card's picture goes; the menu fades in */
                closing_since = 0;
                render_clear();
                menu_back_since = gfx_frame();
            }
        }

        /* Normally the newest frame is taken now, before waiting for the refresh, and shows on the one after: up to
         * two refreshes after it was decoded. With low latency it is taken after the wait, waiting a little more for
         * one if none is ready, so a frame decoded in that time shows on the next refresh. */
        const bool late_take = streaming && config.low_latency && config.draw;
        FrameTimes new_frame = { 0 };
        uint64_t taken_us = 0;
        if (mirroring) {
            FrameTimes times;
            AVFrame *frame = video_take_paced_frame(LiGetMicroseconds(), &times);   /* each when its sender timed it */
            if (frame) {
                pillars_analyze(frame);
                render_set_frame(frame);
                new_frame = times;
                shown_frames++;
            }
        } else if (streaming && !late_take) {
            FrameTimes times;
            AVFrame *frame = video_take_frame(&times);
            if (frame && !config.draw) {
                av_frame_free(&frame);   /* test switch: decoded, never copied to the GPU */
                shown_frames++;
            } else if (frame) {
                render_set_frame(frame);
                new_frame = times;
                shown_frames++;
            }
        } else if (!streaming && was_streaming && !closing_since) {   /* closing keeps the last picture */
            render_clear();
        }
        if (streaming && !was_streaming && view.app_id > 0) {   /* streaming: the app goes to the front of Recent */
            config.app_id = view.app_id;
            config_add_recent(&config, view.app_id, config.app);
            config_save(CONFIG_PATH, &config);
        }
        if (streaming && !was_streaming) {   /* a new stream: no display latency yet */
            overlay_set_mouse(false);   /* the controller is a controller again */
            overlay_set_pointer_speed(config.pointer_speed);
            input_set_pointer_speed(config.pointer_speed);
            /* Mouse mode leaves the stream menu's buttons alone, and names them in its reminder. */
            input_set_menu_buttons(menu_combo_buttons(config.menu_combo));
            overlay_set_menu_combo(menu_combo_buttons(config.menu_combo), menu_combo_name(config.menu_combo));
            queued.decoded_us = 0;
            display.avg_ms = -1.0f;
            memset(&history, 0, sizeof history);
            refresh_reset();
            printf("[I] stream settings: %dx%d@%d %d kbps, skip deblocking %d, low-latency display %d, stats %d\n",
                   config.width, config.height, config.fps, config.bitrate_kbps, config.fast_decode,
                   config.low_latency, config.stats_mode);
        }
        was_streaming = streaming;

        uint32_t address;
        if (!NT_SUCCESS(xsdk_present_begin(&address, BEGIN_TIMEOUT_MS))) {
            printf("[E] xsdk_present_begin timed out\n");
            break;
        }
        if (streaming || mirroring)
            display_flipped();   /* the frame queued last is on screen now */
        if (late_take) {
            XsdkPresentStats st;
            xsdk_present_stats(&st);
            refresh_check(st.last_flip_vblank);
            uint32_t vblank;
            const double until_refresh_us = refresh_sample(&vblank);
            const double wait_us = until_refresh_us - refresh.reserve_us;
            if (wait_us > 0)
                video_wait_frame((uint32_t)wait_us);
            FrameTimes times;
            AVFrame *frame = video_take_frame(&times);
            if (frame) {
                render_set_frame(frame);
                new_frame = times;
                taken_us = LiGetMicroseconds();
                shown_frames++;
                refresh.target_vblank = vblank + 1;
            }
        }
        if (large_target)
            xsdk_gpu_set_target_at(target_width, target_height, 0, 0);
        else
            xsdk_gpu_set_target(target_width, target_height);
        gfx_frame_begin(width, height);
        perf_gpu_frame_begin();
        if (streaming) {
            draw_picture(width, height, target_width, target_height, &config);
            draw_hud(shown_frames, &config, NULL);
            overlay_draw(width, height, config.app, config.stats_mode);
            if (airplay_on)
                nowplaying_draw_popup(true, config.airplay_track_popups || overlay_is_open(),
                                      overlay_is_open());   /* a phone's next track; held up under the stream menu */
        } else if (mirroring) {
            draw_mirror(width, height, target_width, target_height);
            /* The streaming HUD, for the phone's stream: its picture size and the frame rate offered to it. */
            AirplayStats air;
            airplay_get_stats(&air);
            Config shown = config;
            shown.width = air.width;
            shown.height = air.height;
            shown.fps = config.airplay_fps == 30 ? 30 : 60;
            draw_hud(shown_frames, &shown, &air);
        } else if (in_session && closing_since) {
            draw_closing(width, height, target_width, target_height, config.app);
        } else if (in_session) {
            draw_status(width, height, &view, &config, stopping);
        } else if (airplay_on && photoview_shown()) {
            photoview_draw(width, height);   /* a photo from the phone, over the menu */
        } else {
            menu_draw(width, height);
            if (airplay_on)
                nowplaying_draw_popup(false, true, false);   /* a phone's music: its new track, for a moment */
            if (menu_back_since) {   /* back from a stream: the menu fades in over the dimmed picture's dark */
                const uint32_t age = gfx_frame() - menu_back_since;
                if (age < MENU_BACK)
                    ui_draw_veil(width, height, 0.9f * (1.0f - ease_out_cubic((float)age / MENU_BACK)));
                else
                    menu_back_since = 0;
            }
        }
        gfx_flush();
        xsdk_gpu_resolve(address, target_width, target_height, CLEAR_ARGB);
        perf_gpu_frame_end();
        xsdk_present_end();
        queued = new_frame;
        if (taken_us) {
            const uint64_t took = LiGetMicroseconds() - taken_us;
            draw_time.sum_us += took;
            draw_time.max_us = took > draw_time.max_us ? took : draw_time.max_us;
            draw_time.frames++;
        }
        stats_log(streaming);
        render_frame_submitted();
        gfx_frame_end();

        if (!streaming)
            input_set_forward(INPUT_FORWARD_OFF);
        const bool typing = typetext_poll();   /* sends the text once the keyboard closes */
        if (streaming && typing) {
            /* The console's keyboard has the controller: nothing of it reaches the PC or the stream menu. */
            input_set_forward(INPUT_FORWARD_NEUTRAL);
            combo_held_since = 0;
        } else if (streaming && overlay_is_open()) {
            input_set_forward(INPUT_FORWARD_NEUTRAL);
            if (airplay_on)
                nowplaying_controls(&input);   /* the phone's music: LT, RT and RS while the stream menu is up */
            switch (overlay_update(&input, &config.stats_mode)) {
            case OVERLAY_STATS:
                config_save(CONFIG_PATH, &config);
                break;
            case OVERLAY_TYPE:
                typetext_open(overlay_pad());
                break;
            case OVERLAY_KEY:
                input_send_shortcut(overlay_key());
                break;
            case OVERLAY_POINTER:
                config.pointer_speed = overlay_pointer_speed();
                input_set_pointer_speed(config.pointer_speed);
                config_save(CONFIG_PATH, &config);
                break;
            case OVERLAY_DISCONNECT:
                session_request_stop(false);
                stopping = true;
                stopped_by_user = true;
                closing_since = gfx_frame();
                closing_quits = false;
                break;
            case OVERLAY_QUIT_APP:
                session_request_stop(true);
                stopping = true;
                stopped_by_user = true;
                closing_since = gfx_frame();
                closing_quits = true;
                break;
            default:
                break;
            }
        } else if (streaming) {
            bool combo = false;
            for (int i = 0; i < INPUT_PADS; i++)
                combo |= (input.buttons[i] & menu_combo_buttons(config.menu_combo)) ==
                         menu_combo_buttons(config.menu_combo);
            /* Held a second, so a press meant for the game doesn't open the menu. In mouse mode nothing else uses
             * these buttons, so they open it at once. Either way they are let go before they can open it again. */
            if (!combo) {
                combo_held_since = 0;
                combo_released = true;
            } else if (!combo_held_since) {
                combo_held_since = now_ms();
            }
            if (combo && combo_released && now_ms() - combo_held_since >= (overlay_mouse() ? 0 : MENU_HOLD_MS)) {
                combo_held_since = 0;
                combo_released = false;
                /* The menu takes the controller: the input thread releases everything on the host. */
                input_set_forward(INPUT_FORWARD_NEUTRAL);
                overlay_open();
                continue;
            }
            /* Mouse mode: Y opens the keyboard, for the text field just clicked. */
            for (int i = 0; overlay_mouse() && i < INPUT_PADS; i++)
                if (input.pressed[i] & INPUT_GAMEPAD_Y) {
                    typetext_open((uint32_t)i);
                    break;
                }
            /* The input thread sends the pads itself, as soon as they change: as they are, or as a mouse. */
            if (config.input)
                input_set_forward(overlay_mouse() ? INPUT_FORWARD_MOUSE : INPUT_FORWARD_LIVE);
        } else if (in_session) {
            /* Connecting or pairing: the flow can't be interrupted mid-request, so Back leaves the app. */
            if (any_pressed(&input, INPUT_GAMEPAD_BACK))
                running = false;
        } else if (mirroring) {
            /* B or Back ends the sender's session; the receiver stays up for the next. */
            if (any_pressed(&input, INPUT_GAMEPAD_BACK | INPUT_GAMEPAD_B)) {
                printf("[I] airplay: stopped from the controller\n");
                airplay_disconnect();
            }
            /* Y: the HUD, as the stream menu's Stats sets it: off, compact, detailed. */
            if (any_pressed(&input, INPUT_GAMEPAD_Y)) {
                config.stats_mode = (config.stats_mode + 1) % STATS_MODES;
                config_save(CONFIG_PATH, &config);
            }
        } else if (airplay_on && photoview_shown()) {
            photoview_update(&input);   /* B: the photo goes, the menu's back */
        } else {
            apply_logging(&config);   /* the menu may have just switched it */
            if (airplay_on)
                nowplaying_controls(&input);   /* the phone's music: LT previous, RT next, RS play or pause */
            /* The menus' sounds have the audio output while no session runs (and the setting is on), and no phone
             * is connected over AirPlay. */
            if (config.ui_sounds && !autotest.on && !airplay_busy)
                uisound_open();
            else
                uisound_close();
            /* The Rumble row says what Wi-Fi does to it; the link can change while the menu is up (a cable goes in). */
            if (now_ms() - wifi_checked_ms >= 2000) {
                wifi_checked_ms = now_ms();
                menu_set_wifi(netfix_on_wifi());
            }
            const MenuAction action = reconnect ? MENU_CONNECT : menu_update(&input);
            reconnect = false;
            switch (action) {
            case MENU_CONNECT:
                menu_set_message(NULL);
                printf("[I] host %s, app \"%s\", %dx%d %d fps %d kbps\n", config.host, config.app, config.width,
                       config.height, config.fps, config.bitrate_kbps);
                uisound_close();   /* the stream's audio takes the console's one audio output */
                apps_stop_covers();   /* the stream should have the Wi-Fi to itself */
                update_cancel();
                discover_stop();
                if (airplay_on && !config.airplay_music_games) {
                    airplay_stop();
                    airplay_on = false;
                }
                airplay_set_video_allowed(false);   /* from now: the decoder is the game's */
                session_start(&config);
                in_session = true;
                stopping = false;
                break;
            case MENU_EXIT:
                running = false;
                break;
            case MENU_UPDATE:   /* restart into the downloaded version, once everything here is shut down */
                update_chosen = true;
                running = false;
                break;
            default:
                break;
            }
        }
    }

    /* A stream in progress is stopped; a flow still pairing or connecting simply ends with the title. */
    SessionView view;
    session_get_view(&view);
    if (view.state != SESSION_WORKING && view.state != SESSION_PAIRING)
        session_stop();
    if (airplay_on)
        airplay_stop();
    uisound_close();
    logbuf_end();
    render_shutdown();
    gfx_shutdown();
    xsdk_present_close();
    xsdk_text_close();
    xsdk_gpu_close();
    printf("[I] exit\n");
    if (update_chosen)
        update_install();   /* doesn't return if the new version starts */
    devreturn();
    return 0;
}
