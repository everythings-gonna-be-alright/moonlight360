#include "core/config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream/input.h"

/* "pc2=host|mac|app_id|name|app" and "pc2_recent1=id|name": a saved PC other than the one in use. */
static void read_pc(Config *c, const char *key, const char *value)
{
    SavedPc *pc = &c->pcs[key[2] - '1'];
    if (!key[3]) {
        char fields[5][64] = { "", "", "", "", "" };
        const char *p = value;
        for (int i = 0; i < 5 && p; i++) {
            const char *bar = i < 4 ? strchr(p, '|') : NULL;
            snprintf(fields[i], sizeof fields[i], "%.*s", bar ? (int)(bar - p) : (int)strlen(p), p);
            p = bar ? bar + 1 : NULL;
        }
        snprintf(pc->host, sizeof pc->host, "%s", fields[0]);
        snprintf(pc->mac, sizeof pc->mac, "%.17s", fields[1]);   /* "aa:bb:cc:dd:ee:ff" */
        pc->app_id = atoi(fields[2]);
        snprintf(pc->name, sizeof pc->name, "%s", fields[3]);
        snprintf(pc->app, sizeof pc->app, "%s", fields[4][0] ? fields[4] : "Desktop");
    } else if (!strncmp(key + 3, "_recent", 7) && key[10] >= '1' && key[10] < '1' + CONFIG_RECENT && !key[11]) {
        const char *bar = strchr(value, '|');
        if (bar) {
            pc->recent_id[key[10] - '1'] = atoi(value);
            snprintf(pc->recent_name[key[10] - '1'], sizeof pc->recent_name[0], "%s", bar + 1);
        }
    }
}

/* The saved list tidied: no empty entries before full ones, and none the same as the PC in use or each other. */
static void tidy_pcs(Config *c)
{
    int n = 0;
    for (int i = 0; i < CONFIG_PCS; i++) {
        bool keep = c->pcs[i].host[0] && strcmp(c->pcs[i].host, c->host) != 0;
        for (int k = 0; k < n && keep; k++)
            keep = strcmp(c->pcs[k].host, c->pcs[i].host) != 0;
        if (keep)
            c->pcs[n++] = c->pcs[i];
    }
    for (int i = n; i < CONFIG_PCS; i++)
        memset(&c->pcs[i], 0, sizeof c->pcs[i]);
}

static void current_to(const Config *c, SavedPc *pc)
{
    memset(pc, 0, sizeof *pc);
    snprintf(pc->host, sizeof pc->host, "%s", c->host);
    snprintf(pc->name, sizeof pc->name, "%s", c->host_name);
    snprintf(pc->mac, sizeof pc->mac, "%s", c->host_mac);
    snprintf(pc->app, sizeof pc->app, "%s", c->app);
    pc->app_id = c->app_id;
    memcpy(pc->recent_id, c->recent_id, sizeof pc->recent_id);
    memcpy(pc->recent_name, c->recent_name, sizeof pc->recent_name);
}

static void current_from(Config *c, const SavedPc *pc)
{
    snprintf(c->host, sizeof c->host, "%s", pc->host);
    snprintf(c->host_name, sizeof c->host_name, "%s", pc->name);
    snprintf(c->host_mac, sizeof c->host_mac, "%s", pc->mac);
    snprintf(c->app, sizeof c->app, "%s", pc->app[0] ? pc->app : "Desktop");
    c->app_id = pc->app_id;
    memcpy(c->recent_id, pc->recent_id, sizeof c->recent_id);
    memcpy(c->recent_name, pc->recent_name, sizeof c->recent_name);
}

int config_pcs(const Config *c, SavedPc *out)
{
    int n = 0;
    if (c->host[0])
        current_to(c, &out[n++]);
    for (int i = 0; i < CONFIG_PCS && c->pcs[i].host[0]; i++)
        if (strcmp(c->pcs[i].host, c->host) != 0)
            out[n++] = c->pcs[i];
    return n;
}

void config_use_pc(Config *c, const char *host, const char *name)
{
    if (!host || !host[0])
        return;
    SavedPc next = { 0 };
    bool found = !strcmp(host, c->host);
    if (found)
        current_to(c, &next);
    for (int i = 0; i < CONFIG_PCS && !found; i++)
        if (!strcmp(c->pcs[i].host, host)) {
            next = c->pcs[i];
            found = true;
        }
    if (!found) {
        snprintf(next.host, sizeof next.host, "%s", host);
        snprintf(next.app, sizeof next.app, "Desktop");
    }
    if (name && name[0])
        snprintf(next.name, sizeof next.name, "%s", name);
    if (strcmp(host, c->host) != 0 && c->host[0]) {   /* the one in use goes to the front of the saved */
        memmove(&c->pcs[1], &c->pcs[0], sizeof c->pcs[0] * (CONFIG_PCS - 1));
        current_to(c, &c->pcs[0]);
    }
    current_from(c, &next);
    tidy_pcs(c);
}

void config_forget_pc(Config *c)
{
    SavedPc next = { 0 };
    tidy_pcs(c);
    if (c->pcs[0].host[0]) {
        next = c->pcs[0];
        memmove(&c->pcs[0], &c->pcs[1], sizeof c->pcs[0] * (CONFIG_PCS - 1));
        memset(&c->pcs[CONFIG_PCS - 1], 0, sizeof c->pcs[0]);
    }
    current_from(c, &next);
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s))
        s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1]))
        *--end = '\0';
    return s;
}

bool config_load(const char *path, Config *c)
{
    memset(c, 0, sizeof *c);
    strcpy(c->app, "Desktop");
    /* A new install's stream: MPEG-2 at 1080p, 60 fps and 35 Mbit/s, the best picture the console keeps up with
     * (8 to 9 ms a frame of the 16.7 there are; streams of 2026-11-28). A settings file from before this preset
     * that leaves any of it out meant the older defaults: see below. */
    c->width = 1920;
    c->height = 1080;
    c->fps = 60;
    c->bitrate_kbps = 35000;
    c->stats_mode = STATS_COMPACT;
    c->decode = true;
    c->draw = true;
    c->audio_output = true;
    c->keepalive_pps = 0;
    c->input = true;
    /* 20 ms, not Moonlight's 5: the host's default audio stream is ~300 packets a second of under 90 bytes, and
     * within a second of receiving it the console's Wi-Fi stops receiving anything until a reboot (2026-11-22:
     * with audio withheld a stream ran fine; it died the moment audio was let through; with 20 ms packets,
     * ~75 a second, it ran). */
    c->audio_packet_ms = 20;
    c->audio_on_host = false;
    c->low_latency = true;
    c->fast_decode = false;
    c->net_priority = 2;
    c->decode_priority = 0;
    c->packet_size = 1392;
    c->slices = 24;
    c->codec = CODEC_MPEG2;
    c->logging = false;
    c->ui_sounds = true;
    c->theme = 0;
    c->play_moon = false;
    c->language = 0;   /* LANG_AUTO */
    c->auto_update = false;
    c->update_asked = false;
    c->seen_version[0] = 0;
    c->auto_resume = false;
    c->show_recent = true;
    c->airplay = true;
    snprintf(c->airplay_name, sizeof c->airplay_name, "Moonlight 360");
    c->airplay_width = 1440;
    c->airplay_height = 1080;
    c->airplay_fps = 60;
    c->airplay_delay_ms = 0;
    c->airplay_music_games = true;
    c->airplay_track_popups = true;
    c->menu_combo = COMBO_BACK;
    c->hud_corner = HUD_TOP_LEFT;
    c->hud_size = HUD_MEDIUM;
    c->rumble = true;
    c->pointer_speed = 1;
    c->wake_on_lan = false;
    c->host_mac[0] = 0;
    c->app_id = 0;
    for (int i = 0; i < CONFIG_RECENT; i++) {
        c->recent_id[i] = 0;
        c->recent_name[i][0] = 0;
    }

    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    /* A file is there: what it leaves out of the stream's settings is as it was when the file was written, 720p
     * at 8 Mbit/s in H.264 (releases up to 0.4.1 shipped a file without a codec line). The app writes every key
     * when it saves, so this only meets hand-made files and those older ones. */
    c->width = 1280;
    c->height = 720;
    c->bitrate_kbps = 8000;
    c->codec = CODEC_H264;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char *s = trim(line);
        if (!*s || *s == '#' || *s == ';')
            continue;
        char *eq = strchr(s, '=');
        if (!eq)
            continue;
        *eq = '\0';
        char *key = trim(s), *value = trim(eq + 1);
        if (!strcmp(key, "host"))
            snprintf(c->host, sizeof c->host, "%s", value);
        else if (!strcmp(key, "app"))
            snprintf(c->app, sizeof c->app, "%s", value);
        else if (!strcmp(key, "width"))
            c->width = atoi(value);
        else if (!strcmp(key, "height"))
            c->height = atoi(value);
        else if (!strcmp(key, "fps"))
            c->fps = atoi(value);
        else if (!strcmp(key, "bitrate"))
            c->bitrate_kbps = atoi(value);
        else if (!strcmp(key, "stats"))
        {
            const int mode = atoi(value);
            c->stats_mode = mode < STATS_OFF ? STATS_OFF : mode >= STATS_MODES ? STATS_DETAILED : mode;
        }
        else if (!strcmp(key, "fast_decode"))
            c->fast_decode = atoi(value) != 0;
        else if (!strcmp(key, "decode"))
            c->decode = atoi(value) != 0;
        else if (!strcmp(key, "draw"))
            c->draw = atoi(value) != 0;
        else if (!strcmp(key, "logging"))
            c->logging = atoi(value) != 0;
        else if (!strcmp(key, "sounds"))
            c->ui_sounds = atoi(value) != 0;
        else if (!strcmp(key, "theme"))
            c->theme = atoi(value);
        else if (!strcmp(key, "look"))
            ;   /* "look": the Classic look is gone (0.6.0), and so is the choice */
        else if (!strcmp(key, "language")) {
            static const char *const names[] = { "auto", "en", "uk", "fr", "es" };
            c->language = 0;
            for (int i = 0; i < 5; i++)
                if (!strcmp(value, names[i]))
                    c->language = i;
        }
        else if (!strcmp(key, "play_picture"))
            c->play_moon = !strcmp(value, "moon");
        else if (!strcmp(key, "auto_resume"))
            c->auto_resume = atoi(value) != 0;
        else if (!strcmp(key, "show_recent"))
            c->show_recent = atoi(value) != 0;
        else if (!strcmp(key, "airplay"))
            c->airplay = atoi(value) != 0;
        else if (!strcmp(key, "airplay_name") && value[0])
            snprintf(c->airplay_name, sizeof c->airplay_name, "%s", value);
        else if (!strcmp(key, "airplay_height"))
            c->airplay_height = atoi(value) == 720 ? 720 : 1080;
        else if (!strcmp(key, "airplay_width"))
            c->airplay_width = atoi(value);
        else if (!strcmp(key, "airplay_fps"))
            c->airplay_fps = atoi(value) == 30 ? 30 : 60;
        else if (!strcmp(key, "airplay_music_in_games"))
            c->airplay_music_games = atoi(value) != 0;
        else if (!strcmp(key, "airplay_track_popups"))
            c->airplay_track_popups = atoi(value) != 0;
        else if (!strcmp(key, "airplay_delay_ms")) {
            const int ms = atoi(value);
            c->airplay_delay_ms = ms < 0 ? 0 : ms > 250 ? 250 : ms;
        }
        else if (!strcmp(key, "menu_combo")) {
            const int v = atoi(value);
            c->menu_combo = v >= 0 && v < MENU_COMBOS ? v : COMBO_BACK;
        }
        else if (!strcmp(key, "hud_corner")) {
            const int v = atoi(value);
            c->hud_corner = v >= 0 && v < HUD_CORNERS ? v : HUD_TOP_LEFT;
        } else if (!strcmp(key, "hud_size")) {
            const int v = atoi(value);
            c->hud_size = v >= 0 && v < HUD_SIZES ? v : HUD_MEDIUM;
        } else if (!strcmp(key, "rumble"))
            c->rumble = atoi(value) != 0;
        else if (!strcmp(key, "pointer_speed")) {
            const int v = atoi(value);
            c->pointer_speed = v >= 0 && v < POINTER_SPEEDS ? v : 1;
        }
        else if (!strcmp(key, "wake_on_lan"))
            c->wake_on_lan = atoi(value) != 0;
        else if (!strcmp(key, "host_name"))
            snprintf(c->host_name, sizeof c->host_name, "%s", value);
        else if (!strncmp(key, "pc", 2) && key[2] >= '1' && key[2] < '1' + CONFIG_PCS)
            read_pc(c, key, value);
        else if (!strcmp(key, "host_mac"))
            snprintf(c->host_mac, sizeof c->host_mac, "%s", value);
        else if (!strcmp(key, "app_id"))
            c->app_id = atoi(value);
        else if (!strncmp(key, "recent", 6) && key[6] >= '1' && key[6] < '1' + CONFIG_RECENT && !key[7]) {
            /* "recent1=12345|Name" */
            const int i = key[6] - '1';
            const char *bar = strchr(value, '|');
            if (bar) {
                c->recent_id[i] = atoi(value);
                snprintf(c->recent_name[i], sizeof c->recent_name[i], "%s", bar + 1);
            }
        }
        else if (!strcmp(key, "low_latency"))
            c->low_latency = atoi(value) != 0;
        else if (!strcmp(key, "audio_on_host"))
            c->audio_on_host = atoi(value) != 0;
        else if (!strcmp(key, "audio_packet_ms")) {
            int v = atoi(value);
            c->audio_packet_ms = (v == 5 || v == 10) ? v : 20;
        }
        else if (!strcmp(key, "keepalive"))
            c->keepalive_pps = atoi(value);
        else if (!strcmp(key, "packet_size"))
        {
            int v = atoi(value);
            c->packet_size = v == 1024 ? 1024 : 1392; /* 512/256 flood the Wi-Fi with tiny packets: reset */
        }
        else if (!strcmp(key, "slices")) {
            int v = atoi(value);
            c->slices = (v == 6 || v == 12 || v == 48) ? v : 24;
        }
        else if (!strcmp(key, "codec"))
            c->codec = !strcmp(value, "mpeg2") ? CODEC_MPEG2 : CODEC_H264;
        else if (!strcmp(key, "auto_update"))
            c->auto_update = atoi(value) != 0;
        else if (!strcmp(key, "update_asked"))
            c->update_asked = atoi(value) != 0;
        else if (!strcmp(key, "seen_version"))
            snprintf(c->seen_version, sizeof c->seen_version, "%s", value);
    }
    fclose(f);
    config_airplay_picture(c);
    tidy_pcs(c);
    return c->host[0] != '\0';
}

static bool read_only;

void config_set_read_only(bool on)
{
    read_only = on;
}

bool config_save(const char *path, const Config *c)
{
    if (read_only)   /* an automatic test's overrides (main.c) never reach the file */
        return true;
    FILE *f = fopen(path, "w");
    if (!f) {
        printf("[E] config: cannot write %s\n", path);
        return false;
    }
    fprintf(f,
            "# Moonlight 360 settings (also editable in the app)\n"
            "# host: the IP address of the PC running Sunshine\n"
            "host=%s\n"
            "# app: the Sunshine app to start, as named in its web UI\n"
            "app=%s\n"
            "width=%d\n"
            "height=%d\n"
            "fps=%d\n"
            "# kbps\n"
            "bitrate=%d\n"
            "# stats: the HUD while streaming, 0 off, 1 compact, 2 detailed\n"
            "stats=%d\n"
            "# 1 skips H.264's deblocking filter: faster decoding, slightly blockier picture\n"
            "fast_decode=%d\n"
            "# audio_packet_ms: 20, 10 or 5. 10 and 5 (Moonlight's usual) hang the console's Wi-Fi until a reboot,\n"
            "# so on Wi-Fi the app asks for 20 in their place\n"
            "audio_packet_ms=%d\n"
            "# audio_on_host=1 plays sound on the PC (the host still sends the audio stream)\n"
            "audio_on_host=%d\n"
            "# low_latency=1: draws each frame as soon as it is decoded (up to a refresh sooner on the TV)\n"
            "low_latency=%d\n"
            "# test switches: decode=0 receives video without decoding it, draw=0 decodes but never draws\n"
            "# packet_size: 1392 or 1024 bytes. Keep 1392 on Wi-Fi: smaller packets mean more packets per second, and\n"
            "# thousands of small packets a second make the console's Wi-Fi stop receiving until reboot\n"
            "decode=%d\n"
            "draw=%d\n"
            "packet_size=%d\n"
            "# slices: 6, 12, 24 or 48 a frame. With more slices than the 6 decode threads, a thread that finishes\n"
            "# an easy slice takes the next one, so a frame with all its detail in one place decodes faster\n"
            "slices=%d\n"
            "# codec: h264 or mpeg2. MPEG-2 is lighter to decode but needs a Sunshine host with mpeg2_mode = 2 and a\n"
            "# higher bitrate for the same picture; any other host sends H.264\n"
            "codec=%s\n"
            "# logging=1 writes moonlight360.log beside the .xex, for finding problems\n"
            "logging=%d\n"
            "# sounds=1: soft clicks in the menus\n"
            "sounds=%d\n"
            "# theme: the menus' accent colour, 0 orange, 1 blue, 2 violet, 3 pink\n"
            "theme=%d\n"
            "# auto_resume=1: on start, reconnect to the last app straight away\n"
            "auto_resume=%d\n"
            "# hud_corner: where the stats HUD sits, 0 top left, 1 top right, 2 bottom left, 3 bottom right\n"
            "hud_corner=%d\n"
            "# hud_size: the stats HUD's size, 0 small (70%%), 1 medium (80%%), 2 large (100%%)\n"
            "hud_size=%d\n"
            "# rumble=0: the PC's controller rumble isn't passed on to the pads\n"
            "rumble=%d\n"
            "# wake_on_lan=1: wake the PC with a magic packet to host_mac (the PC reports it) before connecting\n"
            "wake_on_lan=%d\n"
            "host_mac=%s\n"
            "# app_id: the host's id for app (for its cover); recent1-4: apps streamed lately, \"id|name\"\n"
            "app_id=%d\n"
            "# show_recent=0 hides the Play tab's Recent row\n"
            "show_recent=%d\n"
            "# menu_combo: held a second while streaming, opens the stream menu: 0 Back, 1 Start, 2 Back + Start,\n"
            "# 3 LB + RB\n"
            "menu_combo=%d\n"
            "# pointer_speed: mouse mode's pointer, 0 slow, 1 normal, 2 fast\n"
            "pointer_speed=%d\n",
            c->host, c->app, c->width, c->height, c->fps, c->bitrate_kbps, c->stats_mode,
            c->fast_decode ? 1 : 0, c->audio_packet_ms, c->audio_on_host ? 1 : 0, c->low_latency ? 1 : 0, c->decode ? 1 : 0, c->draw ? 1 : 0, c->packet_size, c->slices,
            c->codec == CODEC_MPEG2 ? "mpeg2" : "h264", c->logging ? 1 : 0, c->ui_sounds ? 1 : 0, c->theme, c->auto_resume ? 1 : 0, c->hud_corner, c->hud_size,
            c->rumble ? 1 : 0, c->wake_on_lan ? 1 : 0, c->host_mac, c->app_id,
            c->show_recent ? 1 : 0, c->menu_combo, c->pointer_speed);
    fprintf(f, "# airplay=0: no AirPlay receiver (phones and Macs can't mirror to the console)\nairplay=%d\n",
            c->airplay ? 1 : 0);
    fprintf(f, "# airplay_name: what phones see in Screen Mirroring; airplay_width x airplay_height 1440x1080 (the\n"
               "# setting's 1440), 1920x1080 (1920) or 1280x720 (720) and airplay_fps 60 or 30: the screen offered to them;\n"
               "# airplay_delay_ms: their sound held back to meet the picture\n"
               "airplay_name=%s\nairplay_width=%d\nairplay_height=%d\nairplay_fps=%d\nairplay_delay_ms=%d\n",
            c->airplay_name, c->airplay_width, c->airplay_height, c->airplay_fps, c->airplay_delay_ms);
    fprintf(f, "# airplay_music_in_games=0: the receiver stops during a game (no phone's music mixed into its sound)\n"
               "airplay_music_in_games=%d\n", c->airplay_music_games ? 1 : 0);
    fprintf(f, "# airplay_track_popups=0: no card for a phone's new track during a game\nairplay_track_popups=%d\n",
            c->airplay_track_popups ? 1 : 0);
    fprintf(f, "# play_picture: what Fresh's Play shows on the right, cover or moon\nplay_picture=%s\n",
            c->play_moon ? "moon" : "cover");
    static const char *const languages[] = { "auto", "en", "uk", "fr", "es" };
    fprintf(f, "# language: the menus', auto (the console's), en, uk, fr or es\nlanguage=%s\n",
            languages[c->language >= 0 && c->language < 5 ? c->language : 0]);
    fprintf(f, "# auto_update=1: on start, look for a newer version on GitHub and download it; update_asked and\n"
               "# seen_version: What's new has offered that once, and the version it was last shown for\n"
               "auto_update=%d\nupdate_asked=%d\nseen_version=%s\n",
            c->auto_update ? 1 : 0, c->update_asked ? 1 : 0, c->seen_version);
    for (int i = 0; i < CONFIG_RECENT && c->recent_name[i][0]; i++)
        fprintf(f, "recent%d=%d|%s\n", i + 1, c->recent_id[i], c->recent_name[i]);
    fprintf(f, "# host_name: what the PC in use calls itself. pc1-6: the other saved PCs, \"host|mac|app_id|name|app\",\n"
               "# and their recent apps, pc1_recent1-4 \"id|name\"\n"
               "host_name=%s\n", c->host_name);
    for (int i = 0, n = 0; i < CONFIG_PCS; i++) {
        const SavedPc *pc = &c->pcs[i];
        if (!pc->host[0] || !strcmp(pc->host, c->host))
            continue;
        n++;
        fprintf(f, "pc%d=%s|%s|%d|%s|%s\n", n, pc->host, pc->mac, pc->app_id, pc->name, pc->app);
        for (int k = 0; k < CONFIG_RECENT && pc->recent_name[k][0]; k++)
            fprintf(f, "pc%d_recent%d=%d|%s\n", n, k + 1, pc->recent_id[k], pc->recent_name[k]);
    }
    fclose(f);
    return true;
}

void config_add_recent(Config *c, int id, const char *name)
{
    int keep_id[CONFIG_RECENT];
    char keep_name[CONFIG_RECENT][64];
    int n = 0;
    for (int i = 0; i < CONFIG_RECENT && c->recent_name[i][0] && n < CONFIG_RECENT - 1; i++)
        if (strcmp(c->recent_name[i], name) != 0) {
            keep_id[n] = c->recent_id[i];
            snprintf(keep_name[n], sizeof keep_name[n], "%s", c->recent_name[i]);
            n++;
        }
    c->recent_id[0] = id;
    snprintf(c->recent_name[0], sizeof c->recent_name[0], "%.63s", name);   /* longer names are cut */
    for (int i = 0; i < CONFIG_RECENT - 1; i++) {
        c->recent_id[i + 1] = i < n ? keep_id[i] : 0;
        if (i < n)
            snprintf(c->recent_name[i + 1], sizeof c->recent_name[i + 1], "%.63s", keep_name[i]);
        else
            c->recent_name[i + 1][0] = 0;
    }
}

void config_remove_recent(Config *c, int i)
{
    if (i < 0 || i >= CONFIG_RECENT)
        return;
    for (int k = i; k < CONFIG_RECENT - 1; k++) {
        c->recent_id[k] = c->recent_id[k + 1];
        memcpy(c->recent_name[k], c->recent_name[k + 1], sizeof c->recent_name[k]);
    }
    c->recent_id[CONFIG_RECENT - 1] = 0;
    c->recent_name[CONFIG_RECENT - 1][0] = 0;
}

uint16_t menu_combo_buttons(int combo)
{
    switch (combo) {
    case COMBO_START: return INPUT_GAMEPAD_START;
    case COMBO_BACK_START: return INPUT_GAMEPAD_BACK | INPUT_GAMEPAD_START;
    case COMBO_LB_RB: return INPUT_GAMEPAD_LEFT_SHOULDER | INPUT_GAMEPAD_RIGHT_SHOULDER;
    default: return INPUT_GAMEPAD_BACK;
    }
}

const char *menu_combo_name(int combo)
{
    static const char *const names[MENU_COMBOS] = { "Back", "Start", "Back + Start", "LB + RB" };
    return names[combo >= 0 && combo < MENU_COMBOS ? combo : COMBO_BACK];
}

void config_airplay_picture(Config *c)
{
    if (c->airplay_height == 720) {
        c->airplay_width = 1280;
    } else {
        c->airplay_height = 1080;
        c->airplay_width = c->airplay_width == 1920 ? 1920 : 1440;   /* 1440 too for a file from before the width */
    }
}
