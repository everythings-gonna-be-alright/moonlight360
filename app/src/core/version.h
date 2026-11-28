/* The app's version, and what it tells the user is new the first time that version runs (menu.c). Raise both with
 * a release, along with app/CMakeLists.txt's VERSION and CHANGELOG.md. */
#pragma once

#define APP_VERSION "0.5.1"

/* A line each, short enough for the What's new panel (two lines of 58 characters at most). APP_WHATS_NEW is what
 * this 0.x brought, shown to someone coming from an older one. APP_WHATS_NEW_FIXES is this patch's, shown to
 * everyone, and alone to someone who already ran this 0.x. A 0.x.0 release has no fixes of its own: say there what
 * else is new, or give one line. */
#define APP_WHATS_NEW \
    "AirPlay: mirror an iPhone, iPad or Mac to the TV. On the phone open Screen Mirroring and choose Moonlight 360.", \
    "H.264 decodes faster: 18 to 27% less time a frame for streams with deblocking, 7% for the leanest.", \
    "New installs start at MPEG-2, 1080p, 60 fps and 35 Mbps, the best picture the console keeps up with.", \
    "Updates: the app can fetch its own new versions from GitHub (Settings, Advanced)."

#define APP_WHATS_NEW_FIXES \
    "After you choose a game in All apps, the cursor is on Start streaming.", \
    "A controller that kept vibrating now stops: when the stream menu opens, when the stream ends, and after 10 " \
    "seconds without a word about it from the PC."
