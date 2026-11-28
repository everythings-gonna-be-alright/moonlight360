/* Updating the app from its GitHub releases: looks for a newer version, downloads its .xex beside this one, checks
 * it, and on the user's word restarts into it; the new .xex then puts itself in this one's place. Off unless the
 * Automatic updates setting is on or the user asks in Settings. */
#pragma once
#include <stdbool.h>

typedef enum {
    UPDATE_IDLE,         /* nothing asked yet */
    UPDATE_CHECKING,     /* asking GitHub for the latest release */
    UPDATE_CURRENT,      /* this version is the latest */
    UPDATE_DOWNLOADING,  /* a newer one is coming down; percent says how far */
    UPDATE_READY,        /* downloaded and checked: update_install restarts into it */
    UPDATE_FAILED,       /* text says why */
} UpdateState;

typedef struct {
    UpdateState state;
    char version[16];    /* the newer version, "0.5.1" (DOWNLOADING, READY) */
    int percent;
    char text[120];      /* a line for the settings row */
} UpdateView;

/* First thing in main: when this is a downloaded update starting (moonlight360_update.xex), copies itself over the
 * .xex it replaces and starts that (doesn't return then). On any other start, clears what an update left behind. */
void update_install_self(void);
/* Looks for a newer release and downloads it, on a thread of its own; nothing if one is at it or one is ready. */
void update_start(void);
/* Stops a check or download under way (a stream starts: it should have the network to itself). */
void update_cancel(void);
void update_get_view(UpdateView *view);
/* READY: remembers this .xex's name for the new one and starts it. Call when the app has shut down; returns only
 * if the start failed. */
void update_install(void);
/* TEST ("updatefrom=0.4.0" in the dev server's arguments): compare releases with this version, not the app's own,
 * so the download and its checks run against a release that exists. What it downloads is never installed. */
void update_set_test_version(const char *version);
/* TEST ("updatewrongroots=1"): trust only an authority GitHub doesn't use, so the certificate check has to refuse
 * GitHub. Shows that the check is made; it can only make an update fail. */
void update_set_test_wrong_roots(bool on);
