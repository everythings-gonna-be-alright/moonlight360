/* The app's version, and what it tells the user is new the first time that version runs (menu.c). Raise both with
 * a release, along with app/CMakeLists.txt's VERSION and CHANGELOG.md. */
#pragma once

#define APP_VERSION "0.6.0"

/* A line each, "Headline: what it says" (the panel shows the headline in white, the rest under it), the rest two
 * lines of 65 characters at most, four or five lines in all.
 * APP_WHATS_NEW is what this 0.x brought, shown to someone coming from an older one. APP_WHATS_NEW_FIXES is this
 * patch's, shown to everyone, and alone to someone who already ran this 0.x: each of its lines ends with a comma.
 * A 0.x.0 release has none of its own. */
#define APP_WHATS_NEW \
    N_("Music from your phone: choose Moonlight 360 as the speaker. It plays on during games, and LT, RT and RS " \
       "control it."), \
    N_("Saved PCs: switch between your PCs, each with its own games (X on Play, or Settings, PC)."), \
    N_("Three new languages: the menus in Ukrainian, French and Spanish (Settings, Look, Language)."), \
    N_("Smoother mirroring: a short heavy moment no longer makes the phone drop frames."), \
    N_("Rumble that won't stop: a controller now stops vibrating when the stream menu opens, when the stream " \
       "ends, or after 10 quiet seconds.")

#define APP_WHATS_NEW_FIXES
