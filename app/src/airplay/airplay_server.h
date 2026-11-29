/* The AirPlay receiver: UxPlay's server and mDNS announcer behind a few hooks. Plain C with no console calls, so
 * dev/airplay_test runs it on the desktop too. The hooks are called on the server's own threads. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    /* A sender connected (its name, as the phone or Mac calls itself), or went away. */
    void (*connected)(const char *name, const char *model);
    void (*disconnected)(void);
    /* Mirroring: the size the sender's screen is sent at, then H.264 access units in Annex B (start codes, with SPS
     * and PPS in front where the sender changed them). ntp_us: the sender's clock, mapped to ours, in microseconds. */
    void (*video_size)(int width, int height);
    void (*video)(const uint8_t *data, int length, uint64_t ntp_us);
    /* Mirroring stopped (the sender's video ended; audio may go on). */
    void (*video_stopped)(void);
    /* Audio, decrypted: ct 2 ALAC, 4 AAC-LC, 8 AAC-ELD (mirroring's); samples_per_frame as the sender said. */
    void (*audio_format)(int ct, int samples_per_frame);
    void (*audio)(const uint8_t *data, int length, uint64_t ntp_us);
    /* The sender's volume, 0 (silent) to 1. */
    void (*volume)(float volume);
    /* Music (AirPlay audio, not mirroring): the track's DMAP-tagged details (title, artist, album), its cover art
     * (JPEG or PNG bytes; length 0: none), and where it is (RTP times at 44.1 kHz: its start, now, its end). Any
     * may be NULL. flush: playback paused or the sender jumped in the track. */
    void (*metadata)(const uint8_t *data, int length);
    void (*coverart)(const uint8_t *data, int length);
    void (*progress)(uint32_t start, uint32_t current, uint32_t end);
    void (*flush)(void);
    /* The sender's remote control (DACP): its address, its DACP-ID and the Active-Remote code commands carry. */
    void (*remote)(const char *address, const char *dacp_id, const char *active_remote);
    /* A photo the sender shows here (JPEG bytes), and the end of showing them (photo_stop). */
    void (*photo)(const uint8_t *data, int length);
    void (*photo_stop)(void);
    /* UxPlay's log lines. */
    void (*log)(int level, const char *message);
} AirplayHooks;

typedef struct {
    const char *name;         /* shown in the sender's AirPlay list */
    uint8_t mac[6];           /* the receiver's ID; the same one every time, or senders see a new device */
    const char *key_file;     /* where the receiver's Ed25519 key is kept ("" to derive it from mac) */
    int width, height, fps;   /* the screen the sender is told about */
    const char *model;        /* the Apple TV model announced, "AppleTV3,2" if NULL (TEST: apmodel=) */
} AirplayConfig;

/* Starts the server and announces it on the LAN. 0, or a negative error. */
int airplay_server_start(const AirplayConfig *config, const AirplayHooks *hooks);
void airplay_server_stop(void);
bool airplay_server_running(void);
/* The TCP port it took (7000 if free). */
int airplay_server_port(void);
