/* The app's version, and what it tells the user is new the first time that version runs (menu.c). Raise both with
 * a release, along with app/CMakeLists.txt's VERSION and CHANGELOG.md. */
#pragma once

#define APP_VERSION "0.6.0"

/* A line each, short enough for the What's new panel (two lines of 58 characters at most, eight lines in all).
 * APP_WHATS_NEW is what this 0.x brought, shown to someone coming from an older one. APP_WHATS_NEW_FIXES is this
 * patch's, shown to everyone, and alone to someone who already ran this 0.x: each of its lines ends with a comma.
 * A 0.x.0 release has none of its own. */
#define APP_WHATS_NEW \
    N_("Saved PCs: switch between your PCs, each with its own games (X on Play, or Settings, PC)."), \
    N_("The menus in Ukrainian, French and Spanish (Settings, Look, Language)."), \
    N_("A controller that kept vibrating now stops: when the stream menu opens, when the stream ends, and after 10 " \
       "seconds without a word about it from the PC."), \
    N_("After you choose a game in All apps, the cursor is on Start streaming.")

#define APP_WHATS_NEW_FIXES
