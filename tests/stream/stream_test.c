/* A stream from a real Sunshine to the app's stream code, on a PC playing the console (tests/pc/console.c):
 * pairing with its PIN, the app's launch, video decoded, sound played, the controller's input sent, the stream
 * ended and the app closed on the host. The first stream is a new install's: MPEG-2, 1080p, 60 fps, 35 Mbit/s.
 * Then a second, paired already, in H.264. tests/stream.sh runs it.
 *   stream_test <host> <seconds>
 * Sunshine's web API takes the PIN, as a user would type it: its login is test/test (tests/stream/host-start.sh). */
#include <libavutil/frame.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "console.h"
#include "core/config.h"
#include "stream/input.h"
#include "stream/session.h"
#include "stream/video.h"
#include "test.h"
#include "xsdk/kernel.h"

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/* Waits until the session reaches state (or ends some other way), up to timeout_ms; types the PIN on the host if
 * it pairs on the way. Returns the state it stopped in. */
static SessionState wait_for(SessionState want, const char *host, uint64_t timeout_ms)
{
    const uint64_t until = now_ms() + timeout_ms;
    bool pin_sent = false;
    SessionView v;
    for (;;) {
        session_get_view(&v);
        if (v.state == want || v.state == SESSION_FAILED || (v.state == SESSION_ENDED && want != SESSION_ENDED) ||
            now_ms() > until)
            break;
        if (v.state == SESSION_PAIRING && v.pin[0] && !pin_sent) {
            /* As the user does on Sunshine's PIN page: the device waiting to pair, then its PIN. */
            char command[768];
            snprintf(command, sizeof command,
                     "id=$(curl -sk -u test:test https://%s:47990/api/pin | sed -n 's/.*\"id\":\"\\([0-9a-fA-F]*\\)\".*/\\1/p'); "
                     "[ -n \"$id\" ] && curl -sk -u test:test -H 'Content-Type: application/json' "
                     "-d \"{\\\"pairing_id\\\":\\\"$id\\\",\\\"pin\\\":\\\"%s\\\",\\\"name\\\":\\\"stream_test\\\"}\" "
                     "https://%s:47990/api/pin", host, v.pin, host);
            printf("test: typing the PIN %s on the host\n", v.pin);
            fflush(stdout);
            pin_sent = system(command) == 0;
            printf("\n");
        }
        usleep(50000);
    }
    if (v.state != want)
        printf("test: waited for state %d, stopped at %d: %s\n", want, v.state, v.text);
    return v.state;
}

typedef struct {
    int frames, width, height;
    double fps;
} Watched;

/* Takes decoded frames for seconds, as the app's main loop does, moving the controller's stick meanwhile. */
static Watched watch(int seconds)
{
    Watched w = { 0 };
    const uint64_t start = now_ms();
    uint64_t first = 0, last = 0;
    while (now_ms() - start < (uint64_t)seconds * 1000) {
        const int16_t x = (int16_t)((now_ms() / 100) % 2 ? 20000 : -20000);
        console_pad(0, x, 0);
        FrameTimes times;
        if (!video_wait_frame(50000))
            continue;
        struct AVFrame *f = video_take_frame(&times);
        if (!f)
            continue;
        if (!first)
            first = now_ms();
        last = now_ms();
        w.frames++;
        w.width = f->width;
        w.height = f->height;
        av_frame_free(&f);
    }
    w.fps = last > first ? (w.frames - 1) * 1000.0 / (double)(last - first) : 0;
    return w;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);   /* the app's lines and the test's in the order they happen */
    const char *host = argc > 1 ? argv[1] : "localhost";
    const int seconds = argc > 2 ? atoi(argv[2]) : 15;
    static Config config;
    config_load("/nonexistent/moonlight.ini", &config);   /* a new install's settings */
    snprintf(config.host, sizeof config.host, "%s", host);
    snprintf(config.app, sizeof config.app, "Desktop");
    /* The first stream as a new install asks for it (config.c): MPEG-2 at 1080p, 60 fps, 35 Mbit/s. */
    CHECK_INT(config.codec, CODEC_MPEG2);
    CHECK_INT(config.height, 1080);
    input_start();
    console_pad(0, 0, 0);

    printf("test: first stream: pairing, launching \"Desktop\", %d s of MPEG-2 at 1080p\n", seconds);
    session_start(&config);
    CHECK_INT(wait_for(SESSION_STREAMING, host, 90000), SESSION_STREAMING);
    input_set_forward(INPUT_FORWARD_LIVE);
    const Watched w = watch(seconds);
    VideoStats vs;
    video_get_stats(&vs);
    ConsoleSeen seen;
    console_seen(&seen);
    printf("test: %d frames of %dx%d, %.1f a second; %u sound frames played (%u silent waits); %u input events sent\n",
           w.frames, w.width, w.height, w.fps, seen.audio_frames, seen.audio_silent, input_events_sent());
    CHECK(w.frames > seconds * 15);           /* a software encoder in a container: maybe under 60, but steady */
    CHECK_INT(w.width, 1920);
    CHECK_INT(w.height, 1080);
    CHECK(vs.mpeg2);                          /* the host sent what was asked, not H.264 in its place */
    CHECK_INT(vs.errors, 0);
    CHECK(seen.audio_frames > (unsigned)seconds * 100);   /* 187 a second at 48 kHz: the sound kept coming */
    CHECK(input_events_sent() > 0);           /* the stick reached the host */
    /* The stream menu: the controller leaves the game. */
    input_set_forward(INPUT_FORWARD_NEUTRAL);
    const unsigned sent = input_events_sent();
    usleep(500000);
    CHECK(input_events_sent() - sent <= 2);   /* a release of what was held, then nothing */
    input_set_forward(INPUT_FORWARD_LIVE);

    printf("test: ending the stream and closing the app on the host\n");
    session_request_stop(true);
    CHECK_INT(wait_for(SESSION_ENDED, host, 30000), SESSION_ENDED);
    session_stop();
    input_set_forward(INPUT_FORWARD_OFF);

    printf("test: second stream: paired already, so no PIN; H.264 at 720p\n");
    config.codec = CODEC_H264;
    config.width = 1280;
    config.height = 720;
    config.bitrate_kbps = 10000;
    session_start(&config);
    SessionView v;
    bool paired_again = false;
    const uint64_t until = now_ms() + 60000;
    do {
        session_get_view(&v);
        paired_again |= v.state == SESSION_PAIRING;
        usleep(20000);
    } while (v.state != SESSION_STREAMING && v.state != SESSION_FAILED && v.state != SESSION_ENDED && now_ms() < until);
    CHECK(!paired_again);
    CHECK_INT(v.state, SESSION_STREAMING);
    const Watched w2 = watch(4);
    video_get_stats(&vs);
    printf("test: %d frames of %dx%d, %s\n", w2.frames, w2.width, w2.height, vs.mpeg2 ? "MPEG-2" : "H.264");
    CHECK(w2.frames > 4 * 15);
    CHECK_INT(w2.width, 1280);
    CHECK(!vs.mpeg2);
    CHECK_INT(vs.errors, 0);
    session_request_stop(true);
    CHECK_INT(wait_for(SESSION_ENDED, host, 30000), SESSION_ENDED);
    session_stop();
    return test_result();
}
