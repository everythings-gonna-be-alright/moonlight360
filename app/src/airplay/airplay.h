/* AirPlay on the console: the receiver (airplay/airplay_server.c) announced while the AirPlay tab is open, its
 * mirrored H.264 through video.c's decoder (frame threads) and its sound through FFmpeg's AAC and ALAC decoders into
 * audio.c. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/config.h"

typedef enum {
    AIRPLAY_OFF,
    AIRPLAY_READY,       /* announced, waiting for a sender */
    AIRPLAY_CONNECTED,   /* a sender is connected (sound only, or setting up) */
    AIRPLAY_MIRRORING,   /* its screen is coming */
    AIRPLAY_FAILED,      /* couldn't start: text says why */
} AirplayState;

typedef struct {
    AirplayState state;
    char name[64];        /* what senders see */
    char address[16];     /* the console's IPv4 address */
    char sender[64];      /* the connected phone's or Mac's name */
    char model[32];       /* its model, as it says: "iPhone17,1", "iPad13,4", "MacBookPro18,1" */
    char text[128];       /* AIRPLAY_FAILED: why */
    int width, height;    /* the mirrored picture's size, once known */
    float decode_ms;      /* average decode time a frame over the last second */
    float fps;            /* frames decoded a second */
} AirplayView;

/* The mirrored stream's last second, for the HUD (Y while mirroring). */
typedef struct {
    int width, height, threads;   /* the picture as decoded, and the decoder's frame threads */
    float received_fps;           /* frames that came from the phone */
    float decoded_fps;            /* frames out of the decoder */
    int kbit_s;
    float submit_avg_ms, submit_max_ms;   /* handing a frame to the decoder: long when all its threads are busy */
    int queued_peak;              /* frames waiting for the decoder at most (QUEUE_MAX: the network waits too) */
    float waited_max_ms;          /* longest a frame waited for the decoder */
    float delay_ms;               /* shown this long after the phone meant it */
    unsigned dropped;             /* frames decoded but never shown, since mirroring started */
    bool valid;
} AirplayStats;
void airplay_get_stats(AirplayStats *stats);

/* Music from a phone (AirPlay audio, not mirroring): what's playing, for the Now playing screen. */
typedef struct {
    bool on;                  /* a sender is playing music here (connected, its sound not mirroring's) */
    bool playing;             /* sound is coming (not paused) */
    char title[128], artist[128], album[128];
    char sender[64];
    unsigned track;           /* changes with each new track */
    unsigned cover_number;    /* changes with each new cover (airplay_copy_cover) */
    bool has_cover;
    float position_s, duration_s;   /* 0 duration: not known */
} AirplayMusic;
void airplay_get_music(AirplayMusic *music);
/* The cover art's bytes (JPEG or PNG) as they are now and their number: a malloc'd copy, NULL with none. */
uint8_t *airplay_copy_cover(unsigned *number, size_t *size);
/* A photo the phone shows on the TV: whether one is showing, and its number (changes with each photo). */
bool airplay_photo_showing(unsigned *number);
/* The photo's bytes (JPEG) as they are now and their number: a malloc'd copy, NULL with none. */
uint8_t *airplay_copy_photo(unsigned *number, size_t *size);
/* The controller put it away (it shows again with the phone's next photo). */
void airplay_hide_photo(void);

/* False while a game streams: a phone's mirrored video is dropped (music still plays). */
void airplay_set_video_allowed(bool allowed);
/* Whether video was dropped since the last call: a phone tried to mirror during a game. */
bool airplay_take_video_refused(void);

/* Starts the receiver with the AirPlay settings (does nothing if it runs). The state says how it went. */
void airplay_start(const Config *config);
/* Stops it, ending any mirroring. */
void airplay_stop(void);
/* Ends the sender's session but keeps the receiver up for the next. */
void airplay_disconnect(void);
void airplay_get_view(AirplayView *view);
/* TEST: record this many seconds of the phone's landscape stream to airplay_record.log (0: none; removes an old one). */
void airplay_set_record(int seconds);
/* TEST: the Apple TV model the receiver announces ("" for its own, AppleTV3,2). */
void airplay_set_test_model(const char *model);
/* TEST: at most this many frames wait to be decoded (0: the usual 8). */
void airplay_set_queue_max(int frames);
/* TEST: the wait that counts as late for the deeper queue, ms (0: 150). */
void airplay_set_queue_limit(int ms);
/* DEBUG: hold the phone's frames this many ms before decoding, read the network freely (0: normal). */
void airplay_set_debug_buffer(int ms);
bool airplay_mirroring(void);
/* A sender is connected (mirroring or not). */
bool airplay_connected(void);
