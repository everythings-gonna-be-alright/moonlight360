/* UxPlay's raop server and mdnsd announcer, set up as uxplay.cpp sets them up (start_dnssd, start_raop_server,
 * register_dnssd), with its callbacks turned into AirplayHooks. Mirroring and audio only: no HLS (YouTube's "play on
 * the TV"), no PIN, no photos. */
#include "airplay_server.h"

#include <stdio.h>
#include <string.h>

#include "dnssd.h"
#include "logger.h"
#include "raop.h"
#include "stream.h"

static raop_t *raop;
static dnssd_t *dnssd;
static AirplayHooks hooks;
static int port;

/* The sender's clock to ours: set by the first packet of a connection (uxplay.cpp's remote_clock_offset). */
static uint64_t clock_offset;
static bool have_offset;

static uint64_t to_local_us(uint64_t local_ns, uint64_t remote_ns)
{
    if (!have_offset) {
        clock_offset = local_ns - remote_ns;
        have_offset = true;
    }
    return (remote_ns + clock_offset) / 1000;
}

/* ---- UxPlay's callbacks ---- */

static void conn_init(void *cls)
{
}

static void conn_destroy(void *cls)
{
    have_offset = false;
    if (hooks.disconnected)
        hooks.disconnected();
}

static void conn_reset(void *cls, int reason)
{
    if (hooks.log)
        hooks.log(LOGGER_INFO, reason == 1 ? "lost the connection with the sender" : "connection reset");
}

static void conn_feedback(void *cls)
{
}

static void report_client_request(void *cls, char *device_id, char *model, char *name, bool *admit)
{
    *admit = true;
    if (hooks.connected)
        hooks.connected(name ? name : "", model ? model : "");
}

static void video_process(void *cls, raop_ntp_t *ntp, video_decode_struct *data)
{
    if (data->is_h265 || !hooks.video)
        return;   /* never asked for: the receiver doesn't announce H.265 */
    hooks.video(data->data, data->data_len, to_local_us(data->ntp_time_local, data->ntp_time_remote));
}

static void audio_process(void *cls, raop_ntp_t *ntp, audio_decode_struct *data)
{
    if (hooks.audio)
        hooks.audio(data->data, data->data_len, to_local_us(data->ntp_time_local, data->ntp_time_remote));
}

static void audio_get_format(void *cls, unsigned char *ct, unsigned short *spf, bool *using_screen, bool *is_media,
                             uint64_t *audio_format)
{
    if (hooks.audio_format)
        hooks.audio_format(*ct, *spf);
}

static int video_set_codec_and_size(void *cls, video_codec_t codec, unsigned short width_source,
                                    unsigned short height_source, unsigned short x_offset, unsigned short y_offset,
                                    unsigned short width, unsigned short height)
{
    if (hooks.video_size)
        hooks.video_size(width_source, height_source);
    return 0;
}

static void video_reset(void *cls, reset_type_t type)
{
    have_offset = false;
    if (hooks.video_stopped)
        hooks.video_stopped();
}

static void mirror_video_running(void *cls, bool running)
{
    if (!running && hooks.video_stopped)
        hooks.video_stopped();
}

/* AirPlay's volume is in dB, -30 to 0, and -144 for silent. */
static void audio_set_volume(void *cls, float volume)
{
    if (!hooks.volume)
        return;
    float linear = volume <= -30.0f ? 0.0f : volume >= 0.0f ? 1.0f : (volume + 30.0f) / 30.0f;
    hooks.volume(linear * linear);
}

static double audio_set_client_volume(void *cls)
{
    return 0.0;   /* full volume until the sender says otherwise */
}

static void audio_set_metadata(void *cls, const void *buffer, int length)
{
    if (hooks.metadata)
        hooks.metadata((const uint8_t *)buffer, length);
}

static void audio_set_coverart(void *cls, const void *buffer, int length)
{
    if (hooks.coverart)
        hooks.coverart((const uint8_t *)buffer, length);
}

static void audio_stop_coverart(void *cls)
{
    if (hooks.coverart)
        hooks.coverart(NULL, 0);
}

static void audio_set_progress(void *cls, uint32_t *start, uint32_t *current, uint32_t *end)
{
    if (hooks.progress && start && current && end)
        hooks.progress(*start, *current, *end);
}

static void audio_flush(void *cls)
{
    if (hooks.flush)
        hooks.flush();
}

static void export_dacp_address(void *cls, const char *active_remote, const char *dacp_id, const char *address)
{
    if (hooks.remote && active_remote && dacp_id && address)
        hooks.remote(address, dacp_id, active_remote);
}

static void photo(void *cls, const char *data, int length)
{
    if (hooks.photo)
        hooks.photo((const uint8_t *)data, length);
}

static void video_stop(void *cls)
{
    if (hooks.photo_stop)   /* POST /stop: the sender stopped showing (photos here: no HLS) */
        hooks.photo_stop();
}

static void log_callback(void *cls, int level, const char *message)
{
    if (hooks.log)
        hooks.log(level, message);
}

/* What UxPlay calls but Moonlight 360 has no use for. */
static void ignore(void *cls) {}
static void ignore_dacp(void *cls, const char *dacp_id, const char *active_remote) {}
static void ignore_pin(void *cls, char *pin) {}
static void ignore_register(void *cls, const char *device_id, const char *pk, const char *name) {}
static bool check_register(void *cls, const char *pk) { return true; }
static const char *no_password(void *cls, int *length) { *length = 0; return NULL; }
static void ignore_reset(void *cls, int reason) {}
static void ignore_play(void *cls, const char *location, const float start) {}
static void ignore_float(void *cls, const float value) {}
static float ignore_playlist(void *cls) { return 0.0f; }
static void ignore_playback(void *cls, playback_info_t *info) {}
static void no_profile(void *cls, const char **profile) { *profile = NULL; }

/* The features the AirPlay service announces: uxplay.cpp's, less HLS (bits 0 and 4) and with mirroring, audio and
 * FairPlay as there. */
static void set_features(dnssd_t *d)
{
    static const struct { int bit, value; } features[] = {
        { 0, 0 }, { 1, 1 }, { 2, 1 }, { 3, 0 }, { 4, 0 }, { 5, 1 }, { 6, 1 }, { 7, 1 },
        { 8, 0 }, { 9, 1 }, { 10, 1 }, { 11, 1 }, { 12, 1 }, { 13, 1 }, { 14, 1 }, { 15, 1 },
        { 16, 1 }, { 17, 1 }, { 18, 1 }, { 19, 1 }, { 20, 1 }, { 21, 1 }, { 22, 1 }, { 23, 0 },
        { 24, 0 }, { 25, 1 }, { 26, 0 }, { 27, 1 }, { 28, 1 }, { 29, 0 }, { 30, 1 }, { 31, 0 },
    };
    for (size_t i = 0; i < sizeof features / sizeof features[0]; i++)
        dnssd_set_airplay_features(d, features[i].bit, features[i].value);
    for (int bit = 32; bit < 64; bit++)
        dnssd_set_airplay_features(d, bit, 0);
}

int airplay_server_start(const AirplayConfig *config, const AirplayHooks *h)
{
    if (raop)
        return 0;
    hooks = *h;
    have_offset = false;

    char mac_text[18];
    snprintf(mac_text, sizeof mac_text, "%02x:%02x:%02x:%02x:%02x:%02x", config->mac[0], config->mac[1],
             config->mac[2], config->mac[3], config->mac[4], config->mac[5]);

    extern const char *uxplay_model;
    uxplay_model = config->model && config->model[0] ? config->model : "AppleTV3,2";
    int error = 0;
    dnssd = dnssd_init(config->name, (int)strlen(config->name), (const char *)config->mac, 6, 0, &error);
    if (error || !dnssd) {
        printf("[E] airplay: dnssd_init failed: %d\n", error);
        dnssd = NULL;
        return -1;
    }
    set_features(dnssd);

    raop_callbacks_t cbs;
    memset(&cbs, 0, sizeof cbs);
    cbs.conn_init = conn_init;
    cbs.conn_destroy = conn_destroy;
    cbs.conn_reset = conn_reset;
    cbs.conn_feedback = conn_feedback;
    cbs.audio_process = audio_process;
    cbs.video_process = video_process;
    cbs.audio_flush = audio_flush;
    cbs.video_flush = ignore;
    cbs.video_pause = ignore;
    cbs.video_resume = ignore;
    cbs.audio_set_client_volume = audio_set_client_volume;
    cbs.audio_set_volume = audio_set_volume;
    cbs.audio_get_format = audio_get_format;
    cbs.audio_set_metadata = audio_set_metadata;
    cbs.audio_set_coverart = audio_set_coverart;
    cbs.audio_stop_coverart_rendering = audio_stop_coverart;
    cbs.audio_set_progress = audio_set_progress;
    cbs.audio_remote_control_id = ignore_dacp;
    cbs.report_client_request = report_client_request;
    cbs.display_pin = ignore_pin;
    cbs.register_client = ignore_register;
    cbs.check_register = check_register;
    cbs.passwd = no_password;
    cbs.export_dacp = ignore_dacp;
    cbs.export_dacp_address = export_dacp_address;
    cbs.photo = photo;
    cbs.video_reset = video_reset;
    cbs.video_set_codec_and_size = video_set_codec_and_size;
    cbs.mirror_video_running = mirror_video_running;
    cbs.get_custom_profile = no_profile;
    cbs.on_video_play = ignore_play;
    cbs.on_video_scrub = ignore_float;
    cbs.on_video_rate = ignore_float;
    cbs.on_video_stop = video_stop;
    cbs.on_video_playlist_remove = ignore_playlist;
    cbs.on_video_acquire_playback_info = ignore_playback;
    (void)ignore_reset;

    raop = raop_init(&cbs);
    if (!raop) {
        printf("[E] airplay: raop_init failed\n");
        airplay_server_stop();
        return -2;
    }
    raop_set_log_callback(raop, log_callback, NULL);
    raop_set_log_level(raop, LOGGER_INFO);
    if (raop_init2(raop, 1, mac_text, config->key_file ? config->key_file : "")) {
        printf("[E] airplay: raop_init2 failed\n");
        raop_destroy(raop);   /* uxplay.cpp frees it; destroy is what tears down what init made */
        raop = NULL;
        airplay_server_stop();
        return -3;
    }
    raop_set_plist(raop, "width", config->width);
    raop_set_plist(raop, "height", config->height);
    raop_set_plist(raop, "refreshRate", config->fps);
    raop_set_plist(raop, "maxFPS", config->fps);
    raop_set_plist(raop, "overscanned", 0);

    /* UxPlay's legacy ports (its -p): fixed, so a firewall or a log says the same every time. */
    unsigned short tcp[3] = { 7100, 7000, 7001 }, udp[3] = { 7011, 6001, 6000 };
    raop_set_tcp_ports(raop, tcp);
    raop_set_udp_ports(raop, udp);
    unsigned short raop_port = raop_get_port(raop);
    if (raop_start_httpd(raop, &raop_port) < 0) {
        printf("[E] airplay: the server couldn't listen on port %u\n", raop_port);
        airplay_server_stop();
        return -4;
    }
    raop_set_port(raop, raop_port);
    port = raop_port;
    raop_set_dnssd(raop, dnssd);

    if ((error = dnssd_register_raop(dnssd, raop_port)) != 0) {
        printf("[E] airplay: announcing the audio service failed: %d\n", error);
        airplay_server_stop();
        return -5;
    }
    if ((error = dnssd_register_airplay(dnssd, raop_port)) != 0) {
        printf("[E] airplay: announcing the AirPlay service failed: %d\n", error);
        airplay_server_stop();
        return -6;
    }
    printf("[I] airplay: \"%s\" on port %u, id %s, %s, offering %dx%d@%d, features 0x%llX\n", config->name, raop_port,
           mac_text, uxplay_model, config->width, config->height, config->fps,
           (unsigned long long)dnssd_get_airplay_features(dnssd));
    return 0;
}

void airplay_server_stop(void)
{
    if (dnssd) {
        dnssd_unregister_raop(dnssd);
        dnssd_unregister_airplay(dnssd);
    }
    if (raop) {
        raop_destroy(raop);
        raop = NULL;
    }
    if (dnssd) {
        dnssd_destroy(dnssd);
        dnssd = NULL;
    }
    port = 0;
}

bool airplay_server_running(void)
{
    return raop && raop_is_running(raop);
}

int airplay_server_port(void)
{
    return port;
}
