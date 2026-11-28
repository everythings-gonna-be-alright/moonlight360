/* core/config.c: the settings file read and written. Run from the repository's top folder; writes under build/. */
#include "core/config.h"
#include "test.h"

#define PATH "build/test_config.ini"

static void write_file(const char *text)
{
    FILE *f = fopen(PATH, "w");
    fputs(text, f);
    fclose(f);
}

int main(void)
{
    Config c;
    /* No file: a new install's settings, and "no host yet". */
    remove(PATH);
    CHECK(!config_load(PATH, &c));
    CHECK_INT(c.width, 1920);
    CHECK_INT(c.height, 1080);
    CHECK_INT(c.fps, 60);
    CHECK_INT(c.bitrate_kbps, 35000);
    CHECK_INT(c.codec, CODEC_MPEG2);
    CHECK(!c.auto_update);          /* updates are off unless the user turns them on */
    CHECK(!c.update_asked);
    CHECK_STR(c.seen_version, "");
    CHECK(c.airplay);
    CHECK_INT(c.airplay_width, 1440);
    CHECK_INT(c.audio_packet_ms, 20);
    CHECK_INT(c.slices, 24);
    CHECK_STR(c.app, "Desktop");

    /* A file from before the MPEG-2 preset (releases up to 0.4.1 shipped one like this): what it leaves out is as
     * it was then, not the new preset, or its 720p at 8 Mbit/s would turn into MPEG-2 at that. */
    write_file("host=192.168.1.100\napp=Desktop\nwidth=1280\nheight=720\nfps=60\nbitrate=8000\nstats=1\n");
    CHECK(config_load(PATH, &c));
    CHECK_INT(c.codec, CODEC_H264);
    CHECK_INT(c.width, 1280);
    CHECK_INT(c.bitrate_kbps, 8000);
    write_file("host=10.0.0.2\n");
    CHECK(config_load(PATH, &c));
    CHECK_INT(c.codec, CODEC_H264);
    CHECK_INT(c.width, 1280);
    CHECK_INT(c.height, 720);
    CHECK_INT(c.bitrate_kbps, 8000);

    /* Comments, blank lines, spaces and keys it doesn't know are passed over. */
    write_file("# a comment\n; another\n\n  host = 10.0.0.3  \nno_such_key=5\nnonsense\ncodec=mpeg2\n");
    CHECK(config_load(PATH, &c));
    CHECK_STR(c.host, "10.0.0.3");
    CHECK_INT(c.codec, CODEC_MPEG2);

    /* Values the console can't take fall back to ones it can. */
    write_file("host=h\naudio_packet_ms=7\npacket_size=512\nslices=7\n");
    config_load(PATH, &c);
    CHECK_INT(c.audio_packet_ms, 20);
    CHECK_INT(c.packet_size, 1392);
    CHECK_INT(c.slices, 24);
    write_file("host=h\naudio_packet_ms=5\npacket_size=1024\nslices=48\n");
    config_load(PATH, &c);
    CHECK_INT(c.audio_packet_ms, 5);
    CHECK_INT(c.packet_size, 1024);
    CHECK_INT(c.slices, 48);

    /* What is saved is what is read back. */
    remove(PATH);
    config_load(PATH, &c);
    snprintf(c.host, sizeof c.host, "192.168.1.6");
    snprintf(c.app, sizeof c.app, "Red Dead Redemption 2");
    c.width = 1600;
    c.height = 900;
    c.fps = 30;
    c.bitrate_kbps = 22000;
    c.codec = CODEC_H264;
    c.fast_decode = true;
    c.auto_update = true;
    c.update_asked = true;
    snprintf(c.seen_version, sizeof c.seen_version, "0.5.1");
    c.airplay = false;
    snprintf(c.airplay_name, sizeof c.airplay_name, "Living room");
    c.airplay_width = 1920;
    c.airplay_height = 1080;
    c.airplay_fps = 30;
    c.airplay_delay_ms = 75;
    c.look = LOOK_CLASSIC;
    c.rumble = false;
    c.menu_combo = COMBO_LB_RB;
    c.app_id = 1234567;
    config_add_recent(&c, 11, "Forza Horizon 6");
    config_add_recent(&c, 22, "Cyberpunk 2077");
    CHECK(config_save(PATH, &c));
    Config d;
    CHECK(config_load(PATH, &d));
    CHECK_STR(d.host, "192.168.1.6");
    CHECK_STR(d.app, "Red Dead Redemption 2");
    CHECK_INT(d.width, 1600);
    CHECK_INT(d.height, 900);
    CHECK_INT(d.fps, 30);
    CHECK_INT(d.bitrate_kbps, 22000);
    CHECK_INT(d.codec, CODEC_H264);
    CHECK(d.fast_decode);
    CHECK(d.auto_update);
    CHECK(d.update_asked);
    CHECK_STR(d.seen_version, "0.5.1");
    CHECK(!d.airplay);
    CHECK_STR(d.airplay_name, "Living room");
    CHECK_INT(d.airplay_width, 1920);
    CHECK_INT(d.airplay_fps, 30);
    CHECK_INT(d.airplay_delay_ms, 75);
    CHECK_INT(d.look, LOOK_CLASSIC);
    CHECK(!d.rumble);
    CHECK_INT(d.menu_combo, COMBO_LB_RB);
    CHECK_INT(d.app_id, 1234567);
    CHECK_STR(d.recent_name[0], "Cyberpunk 2077");   /* the newest first */
    CHECK_INT(d.recent_id[0], 22);
    CHECK_STR(d.recent_name[1], "Forza Horizon 6");

    /* Recent apps: one streamed again moves to the front without a second entry; removing closes the gap. */
    config_add_recent(&d, 11, "Forza Horizon 6");
    CHECK_STR(d.recent_name[0], "Forza Horizon 6");
    CHECK_STR(d.recent_name[1], "Cyberpunk 2077");
    CHECK_STR(d.recent_name[2], "");
    config_remove_recent(&d, 0);
    CHECK_STR(d.recent_name[0], "Cyberpunk 2077");
    CHECK_STR(d.recent_name[1], "");

    /* An automatic test's settings never reach the file. */
    config_set_read_only(true);
    d.width = 640;
    CHECK(config_save(PATH, &d));
    config_set_read_only(false);
    config_load(PATH, &c);
    CHECK_INT(c.width, 1600);
    remove(PATH);
    return test_result();
}
