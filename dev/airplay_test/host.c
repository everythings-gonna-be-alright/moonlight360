/* The AirPlay receiver on the desktop: announces "Moonlight 360 test", logs what senders do, and writes mirrored
 * video to airplay.h264 and audio to airplay.audio (each frame as a 2-byte big-endian length, then the frame).
 *   build/airplay_test/airplay_host [seconds]       (macOS: turn off System Settings > AirDrop & Handoff >
 *                                                      AirPlay Receiver first; it holds port 7000) */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "airplay_server.h"

static FILE *video_file, *audio_file;
static volatile sig_atomic_t quit;
static int video_frames, audio_frames;

static void connected(const char *name, const char *model) { printf("connected: %s (%s)\n", name, model); }
static void disconnected(void) { printf("disconnected\n"); }
static void video_size(int w, int h) { printf("video size %dx%d\n", w, h); }
static void video_stopped(void) { printf("video stopped\n"); }
static void audio_format(int ct, int spf) { printf("audio format ct=%d, %d samples a frame\n", ct, spf); }
static void volume(float v) { printf("volume %.2f\n", v); }
static void log_line(int level, const char *m) { printf("uxplay[%d]: %s\n", level, m); }

static void video(const uint8_t *data, int length, uint64_t ntp_us)
{
    if (!video_file)
        video_file = fopen("airplay.h264", "wb");
    fwrite(data, 1, (size_t)length, video_file);
    if (++video_frames % 60 == 1)
        printf("video frame %d, %d bytes\n", video_frames, length);
}

static void audio(const uint8_t *data, int length, uint64_t ntp_us)
{
    if (!audio_file)
        audio_file = fopen("airplay.audio", "wb");
    const unsigned char header[2] = { (unsigned char)(length >> 8), (unsigned char)length };
    fwrite(header, 1, 2, audio_file);
    fwrite(data, 1, (size_t)length, audio_file);
    if (++audio_frames % 500 == 1)
        printf("audio frame %d, %d bytes\n", audio_frames, length);
}

static void on_signal(int s) { quit = 1; }

int main(int argc, char **argv)
{
    const int seconds = argc > 1 ? atoi(argv[1]) : 0;
    const AirplayHooks hooks = {
        .connected = connected, .disconnected = disconnected, .video_size = video_size, .video = video,
        .video_stopped = video_stopped, .audio_format = audio_format, .audio = audio, .volume = volume,
        .log = log_line,
    };
    const AirplayConfig config = {
        .name = "Moonlight 360 test", .mac = { 0x02, 0x36, 0x30, 0x00, 0x00, 0x01 }, .key_file = "airplay.key",
        .width = 1920, .height = 1080, .fps = 60,
    };
    signal(SIGINT, on_signal);
    if (airplay_server_start(&config, &hooks) != 0)
        return 1;
    for (int t = 0; !quit && (!seconds || t < seconds); t++)
        sleep(1);
    airplay_server_stop();
    if (video_file)
        fclose(video_file);
    if (audio_file)
        fclose(audio_file);
    printf("%d video frames, %d audio frames\n", video_frames, audio_frames);
    return 0;
}
