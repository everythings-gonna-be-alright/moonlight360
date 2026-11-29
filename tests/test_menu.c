/* ui/menu.c: what the menus do with the controller's buttons, on the menu preview's stand-ins for the console
 * (dev/menu_preview/preview.c: its main is set aside, the rest is used as it is). The menu keeps its state in
 * statics, so each scenario is a run of its own: test_menu <scenario>, and tests/run.sh runs them all. */
#define main preview_main
#include "../dev/menu_preview/preview.c"
#undef main

#include "core/version.h"
#include "test.h"

/* One press, then a second and a half of frames with nothing held: Start streaming answers a press with a short
 * animation before it asks the app to connect. Returns the first thing the menu asked of the app. */
static MenuAction act(uint16_t buttons)
{
    InputState in;
    memset(&in, 0, sizeof in);
    in.connected[0] = true;
    in.pressed[0] = buttons;
    gfx_frame_begin(W, H);
    MenuAction action = menu_update(&in);
    memset(&in, 0, sizeof in);
    for (int frame = 0; frame < 90; frame++) {
        gfx_frame_begin(W, H);
        const MenuAction later = menu_update(&in);
        if (action == MENU_NONE)
            action = later;
    }
    return action;
}

static Config config = { .host = "192.168.1.100", .app = "Desktop", .width = 1920, .height = 1080, .fps = 60,
                         .bitrate_kbps = 35000, .codec = CODEC_MPEG2, .decode = true, .draw = true,
                         .audio_packet_ms = 20, .packet_size = 1392, .slices = 24, .airplay = true,
                         .airplay_width = 1440, .airplay_height = 1080, .airplay_fps = 60 };

/* The menu up and past its startup animation, which takes the first press whatever it is. */
static void open(bool notices)
{
    gfx_init();
    config_set_read_only(true);   /* the menu saves as it goes: never into a file here */
    menu_set_notices(notices);
    menu_open(&config, "moonlight.ini");
    act(INPUT_GAMEPAD_B);
}

int main(int argc, char **argv)
{
    const char *scenario = argc > 1 ? argv[1] : "";
    if (!strcmp(scenario, "settings_sections")) {
        /* Settings: every section has its description, and the rail goes down them all, each frame drawn (0.6.0
         * had none for AirPlay, Advanced got NULL, and drawing it rebooted the console). */
        snprintf(config.seen_version, sizeof config.seen_version, "%s", APP_VERSION);
        open(false);
        act(INPUT_GAMEPAD_RIGHT_SHOULDER);                     /* Settings, on its sections */
        for (int section = 0; section < 9; section++) {    /* past the last of the seven: it stops there */
            act(INPUT_GAMEPAD_DPAD_DOWN);
            for (int frame = 0; frame < 4; frame++) {
                gfx_frame_begin(W, H);
                menu_draw(W, H);
            }
        }
        CHECK(true);   /* drawn all the way without a crash */
    } else if (!strcmp(scenario, "all_apps")) {
        /* Play, down to All apps, into the list, an app chosen: the cursor must be on Start streaming, so A
         * streams. Up to 0.5.0 it was left on All apps, and A opened the list again. */
        snprintf(config.seen_version, sizeof config.seen_version, "%s", APP_VERSION);
        open(false);
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_CONNECT);          /* Start streaming is where the cursor starts */
        CHECK_INT(act(INPUT_GAMEPAD_DPAD_DOWN), MENU_NONE);
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_NONE);             /* All apps: the list opens */
        CHECK_INT(act(INPUT_GAMEPAD_B), MENU_NONE);             /* backed out of: still on All apps */
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_NONE);             /* so A opens the list again */
        act(INPUT_GAMEPAD_DPAD_RIGHT);
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_NONE);             /* the second app chosen */
        char name[64];
        bool running;
        apps_get(1, name, sizeof name, &running);
        CHECK_STR(config.app, name);
        CHECK_INT(config.app_id, apps_id(1));
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_CONNECT);          /* on Start streaming */
    } else if (!strcmp(scenario, "whats_new_turn_on")) {
        /* A version's first start: What's new, then the offer of Automatic updates with Turn on under the cursor. */
        open(true);
        act(0);                                                  /* the panel comes up */
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_NONE);             /* Continue, not Start streaming behind it */
        CHECK_STR(config.seen_version, APP_VERSION);
        CHECK(!config.auto_update && !config.update_asked);
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_NONE);             /* Turn on */
        CHECK(config.auto_update);
        CHECK(config.update_asked);
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_CONNECT);          /* the menu has the buttons again */
    } else if (!strcmp(scenario, "whats_new_not_now")) {
        open(true);
        act(0);
        act(INPUT_GAMEPAD_A);
        CHECK_INT(act(INPUT_GAMEPAD_B), MENU_NONE);             /* Not now */
        CHECK(!config.auto_update);                              /* off stays off */
        CHECK(config.update_asked);                              /* and it isn't offered again */
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_CONNECT);
    } else if (!strcmp(scenario, "whats_new_choose_not_now")) {
        open(true);
        act(0);
        act(INPUT_GAMEPAD_A);
        act(INPUT_GAMEPAD_DPAD_RIGHT);                           /* the cursor onto Not now */
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_NONE);
        CHECK(!config.auto_update);
        CHECK(config.update_asked);
    } else if (!strcmp(scenario, "offer_only_once")) {
        /* Another version's first start for someone who already answered: What's new alone. */
        snprintf(config.seen_version, sizeof config.seen_version, "0.4.1");
        config.update_asked = true;
        open(true);
        act(0);
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_NONE);
        CHECK_STR(config.seen_version, APP_VERSION);
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_CONNECT);
        CHECK(!config.auto_update);
    } else if (!strcmp(scenario, "seen_already")) {
        /* The same version again: no panel. */
        snprintf(config.seen_version, sizeof config.seen_version, "%s", APP_VERSION);
        open(true);
        act(0);
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_CONNECT);
    } else if (!strcmp(scenario, "update_ready_restart")) {
        /* An update came down: Restart now is under the cursor and asks the app to restart into it. */
        snprintf(config.seen_version, sizeof config.seen_version, "%s", APP_VERSION);
        open(true);
        preview_update = (UpdateView){ .state = UPDATE_READY, .version = "9.9.9" };
        act(0);
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_UPDATE);
    } else if (!strcmp(scenario, "update_ready_later")) {
        snprintf(config.seen_version, sizeof config.seen_version, "%s", APP_VERSION);
        open(true);
        preview_update = (UpdateView){ .state = UPDATE_READY, .version = "9.9.9" };
        act(0);
        CHECK_INT(act(INPUT_GAMEPAD_B), MENU_NONE);             /* Later */
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_CONNECT);          /* and it doesn't ask again this run */
        act(0);
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_CONNECT);
    } else if (!strcmp(scenario, "notices_off")) {
        /* An automatic test: nobody to answer, so nothing is asked and nothing is marked as seen. */
        open(false);
        act(0);
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_CONNECT);
        CHECK_STR(config.seen_version, "");
    } else if (!strcmp(scenario, "switch_pc")) {
        /* Saved PCs: the finder lists the one in use, then the saved one, then the one the search found. Choosing
         * the saved one brings back its game; choosing the found one starts it fresh, with its name. */
        snprintf(config.seen_version, sizeof config.seen_version, "%s", APP_VERSION);
        snprintf(config.app, sizeof config.app, "Forza Horizon 6");
        snprintf(config.pcs[0].host, sizeof config.pcs[0].host, "192.168.1.30");
        snprintf(config.pcs[0].name, sizeof config.pcs[0].name, "office");
        snprintf(config.pcs[0].app, sizeof config.pcs[0].app, "Steam Big Picture");
        open(false);
        act(INPUT_GAMEPAD_X);                                    /* Change PC */
        act(INPUT_GAMEPAD_DPAD_DOWN);
        act(INPUT_GAMEPAD_A);                                    /* office */
        CHECK_STR(config.host, "192.168.1.30");
        CHECK_STR(config.app, "Steam Big Picture");
        CHECK_STR(config.host_name, "office");
        CHECK_STR(config.pcs[0].host, "192.168.1.100");          /* the one before kept, with its game */
        CHECK_STR(config.pcs[0].app, "Forza Horizon 6");
        act(INPUT_GAMEPAD_X);
        act(INPUT_GAMEPAD_DPAD_DOWN);
        act(INPUT_GAMEPAD_DPAD_DOWN);
        act(INPUT_GAMEPAD_A);                                    /* living-room, found by the search */
        CHECK_STR(config.host, "192.168.1.57");
        CHECK_STR(config.host_name, "living-room");
        CHECK_STR(config.app, "Desktop");
        SavedPc list[CONFIG_PCS + 1];
        CHECK_INT(config_pcs(&config, list), 3);
        CHECK_INT(act(INPUT_GAMEPAD_A), MENU_CONNECT);          /* on Start streaming, to the new PC */
    } else if (!strcmp(scenario, "exit")) {
        snprintf(config.seen_version, sizeof config.seen_version, "%s", APP_VERSION);
        open(false);
        CHECK_INT(act(INPUT_GAMEPAD_BACK), MENU_EXIT);
    } else {
        printf("  no scenario \"%s\"\n", scenario);
        return 2;
    }
    return test_result();
}
