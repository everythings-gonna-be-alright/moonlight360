#include "ui/nowplaying.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "airplay/airplay.h"
#include "airplay/dacp.h"
#include "core/lang.h"
#include "ui/gfx.h"
#include "ui/icons.h"
#include "ui/image.h"
#include "ui/theme.h"

enum {
    COVER_PX = 96,              /* the cover on the card, and what it's decoded to */
    CARD_W = 456,               /* one width whatever the names: the card doesn't jump from track to track */
    PAD = 14,
    POPUP_FRAMES = 360,         /* 6 s at 60 Hz */
    POPUP_IN = 24, POPUP_OUT = 30,
    CONTROLS_H = 42,            /* the remote's row under the details, when the phone's remote is known */
};

/* The cover, decoded on a thread of its own: a JPEG takes a few tens of milliseconds, a hitch in a game if the
 * drawing thread did it. The drawing thread makes the GPU image of what it hands over. */
static GfxImage *cover;
static unsigned cover_number = (unsigned)-1;   /* the cover shown (or asked for) */
static atomic_bool decoding;
static uint8_t *decoded;                       /* RGBA ready for the GPU, or NULL */
static unsigned decoded_number;
static pthread_mutex_t decoded_lock = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    uint8_t *data;
    size_t size;
    unsigned number;
} CoverJob;

static void *decode_cover(void *arg)
{
    CoverJob *job = arg;
    uint8_t *rgba = image_decode_fit(job->data, job->size, COVER_PX, COVER_PX);
    if (!rgba)
        printf("[W] nowplaying: the cover art (%u bytes) didn't decode\n", (unsigned)job->size);
    pthread_mutex_lock(&decoded_lock);
    free(decoded);
    decoded = rgba;
    decoded_number = job->number;
    pthread_mutex_unlock(&decoded_lock);
    free(job->data);
    free(job);
    atomic_store(&decoding, false);
    return NULL;
}

static void refresh_cover(const AirplayMusic *m)
{
    pthread_mutex_lock(&decoded_lock);
    uint8_t *rgba = decoded;
    const unsigned number = decoded_number;
    decoded = NULL;
    pthread_mutex_unlock(&decoded_lock);
    if (rgba) {
        if (number == m->cover_number) {
            if (cover)
                gfx_image_free(cover);
            cover = gfx_image_create_rounded(rgba, COVER_PX, COVER_PX, 10.0f);
        }
        free(rgba);
    }
    if (m->cover_number == cover_number || atomic_load(&decoding))
        return;
    cover_number = m->cover_number;
    if (cover) {
        gfx_image_free(cover);
        cover = NULL;
    }
    CoverJob *job = malloc(sizeof *job);
    if (!job)
        return;
    job->data = airplay_copy_cover(&job->number, &job->size);
    if (!job->data) {
        free(job);
        return;
    }
    cover_number = job->number;
    atomic_store(&decoding, true);
    pthread_t thread;
    if (pthread_create(&thread, NULL, decode_cover, job) != 0) {
        atomic_store(&decoding, false);
        free(job->data);
        free(job);
        return;
    }
    pthread_detach(thread);
}

/* A title's credits ("Song (feat. X)", "Song [with X]", "Song feat. X") go to the artist's line: the card has room
 * for one line of title, and the song's own name is what reads at a glance. */
static void split_credits(const char *title, const char *artist, char *song, size_t song_size, char *by,
                          size_t by_size)
{
    static const char *const marks[] = { " (feat. ", " (ft. ", " (with ", " [feat. ", " [with ", " feat. ", " ft. " };
    snprintf(song, song_size, "%s", title);
    snprintf(by, by_size, "%s", artist);
    for (size_t i = 0; i < sizeof marks / sizeof marks[0]; i++) {
        const char *at = strstr(title, marks[i]);
        if (!at || at == title)
            continue;
        char credit[160];
        snprintf(credit, sizeof credit, "%s", at + (marks[i][1] == '(' || marks[i][1] == '[' ? 2 : 1));
        const size_t n = strlen(credit);
        if (n && (credit[n - 1] == ')' || credit[n - 1] == ']'))
            credit[n - 1] = 0;
        snprintf(song, song_size, "%.*s", (int)(at - title), title);
        if (artist[0])
            snprintf(by, by_size, "%s  \xC2\xB7  %s", artist, credit);
        else
            snprintf(by, by_size, "%s", credit);
        return;
    }
}

/* Small text: the menus' 80% font (sharp at that one scale). */
static void small(int32_t x, int32_t y, uint32_t argb, const char *text)
{
    gfx_scale_begin(0.8f, (float)x, (float)y);
    gfx_text(x, y, 1, argb, text);
    gfx_scale_end();
}

static float ease_out(float t)
{
    return 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
}

static uint32_t since;   /* when the card came up (a new track, or a control used) */

bool nowplaying_controls(const InputState *input)
{
    AirplayMusic m;
    airplay_get_music(&m);
    if (!m.on || !dacp_available())
        return false;
    /* LT and RT are analogue: a press is the first frame past half way. RS (the stick pressed in) is a button. */
    static bool lt_down, rt_down;
    bool lt = false, rt = false, rs = false;
    for (int i = 0; i < INPUT_PADS; i++) {
        if (!input->connected[i])
            continue;
        lt |= input->pad[i].left_trigger > 128;
        rt |= input->pad[i].right_trigger > 128;
        rs |= (input->pressed[i] & INPUT_GAMEPAD_RIGHT_THUMB) != 0;
    }
    const bool previous = lt && !lt_down, next = rt && !rt_down;
    lt_down = lt;
    rt_down = rt;
    if (!previous && !next && !rs)
        return false;
    dacp_send(rs ? DACP_PLAY_PAUSE : next ? DACP_NEXT : DACP_PREVIOUS);
    since = gfx_frame();   /* the card comes up to show what happened */
    return true;
}

void nowplaying_draw_popup(bool in_game, bool visible, bool pinned)
{
    static unsigned seen_track = (unsigned)-1;
    AirplayMusic m;
    airplay_get_music(&m);
    if (!m.on) {
        seen_track = (unsigned)-1;   /* the next sender's first track shows */
        return;
    }
    refresh_cover(&m);
    if (m.track != seen_track) {
        seen_track = m.track;
        since = visible ? gfx_frame() : gfx_frame() - POPUP_FRAMES;   /* hidden: as if it had been shown */
    }
    if (!visible || !m.title[0])
        return;
    if (pinned && gfx_frame() - since > POPUP_IN)   /* held up (the stream menu open): stays at full */
        since = gfx_frame() - POPUP_IN;
    const uint32_t age = gfx_frame() - since;
    if (age >= POPUP_FRAMES)
        return;
    const bool controls = dacp_available();
    /* In: slides from the right and fades in. Out: fades, drifting a little to the right. */
    const float in = age < POPUP_IN ? ease_out((float)age / POPUP_IN) : 1.0f;
    const float out = age > POPUP_FRAMES - POPUP_OUT ? (float)(POPUP_FRAMES - age) / POPUP_OUT : 1.0f;
    const float alpha = in * out;
    const uint32_t a = (uint32_t)(alpha * 255.0f);
#define FADED(c) ((((uint32_t)(((c) >> 24) * a / 255)) << 24) | ((c) & 0xFFFFFF))
    const int32_t h = COVER_PX + 2 * PAD + (controls ? CONTROLS_H : 0);
    const int32_t x = THEME_RIGHT - CARD_W + (int32_t)(32.0f * (1.0f - in)) + (int32_t)(12.0f * (1.0f - out));
    const int32_t y = in_game ? 36 : THEME_PANEL_Y;

    /* The card: a soft shadow, a hairline edge, the surface a shade lighter than the menu's panels. */
    gfx_shadow((float)x, (float)y + 8.0f, CARD_W, (float)h, 22.0f, 28.0f, FADED(0x8C000000));
    gfx_rect((float)x, (float)y, CARD_W, (float)h, 22.0f, FADED(THEME_BORDER));
    gfx_rect((float)x + 1.0f, (float)y + 1.0f, CARD_W - 2.0f, (float)h - 2.0f, 21.0f, FADED(0xF61C1C20));

    /* The cover, or the speaker on a tile. */
    const float ix = (float)(x + PAD), iy = (float)(y + PAD);
    if (cover) {
        gfx_image(cover, ix, iy, COVER_PX, COVER_PX, FADED(0xFFFFFFFF));
    } else {
        gfx_rect(ix, iy, COVER_PX, COVER_PX, 12.0f, FADED(THEME_BORDER));
        icon_draw(ICON_SPEAKER, ix + (COVER_PX - ICON_SIZE) / 2.0f, iy + (COVER_PX - ICON_SIZE) / 2.0f,
                  FADED(THEME_TEXT_3));
    }

    const int32_t tx = x + PAD + COVER_PX + 16, tw = x + CARD_W - PAD - 4 - tx;
    /* The label: a small level meter (moving while sound comes), "NOW PLAYING" and the phone. */
    for (int i = 0; i < 3; i++) {
        static const float speed[3] = { 0.21f, 0.33f, 0.27f }, offset[3] = { 0.0f, 1.7f, 3.1f };
        const float level = m.playing ? 0.35f + 0.65f * (0.5f + 0.5f * sinf((float)gfx_frame() * speed[i] + offset[i]))
                                      : 0.25f;
        const float bh = 12.0f * level;
        gfx_rect((float)(tx + i * 5), (float)(y + PAD + 14) - bh, 3.0f, bh, 1.5f, FADED(THEME_TEXT_2));
    }
    char label[128], fitted[160];
    if (m.sender[0])
        snprintf(label, sizeof label, "%s  \xC2\xB7  %s", T("NOW PLAYING"), m.sender);
    else
        snprintf(label, sizeof label, "%s", T("NOW PLAYING"));
    gfx_fit_width(fitted, sizeof fitted, label, 1, (int32_t)((float)(tw - 22) / 0.8f));
    small(tx + 22, y + PAD + 1, FADED(THEME_TEXT_3), fitted);

    char song[128], by[300];
    split_credits(m.title, m.artist, song, sizeof song, by, sizeof by);
    gfx_fit_width(fitted, sizeof fitted, song, 1, tw);
    gfx_text(tx, y + PAD + 26, 1, FADED(THEME_TEXT), fitted);
    if (by[0]) {
        gfx_fit_width(fitted, sizeof fitted, by, 1, tw);
        gfx_text(tx, y + PAD + 50, 1, FADED(THEME_TEXT_2), fitted);
    }

    /* Where it is in the track: a hairline under the names, the part played brighter. */
    if (m.duration_s > 0.0f) {
        const float k = m.position_s / m.duration_s, by = (float)(y + PAD + COVER_PX - 6);
        gfx_rect((float)tx, by, (float)tw, 3.0f, 1.5f, FADED(THEME_TRACK));
        gfx_rect((float)tx, by, (float)tw * (k > 1.0f ? 1.0f : k), 3.0f, 1.5f, FADED(THEME_TEXT_2));
    }
    /* The phone's remote: which controller buttons go back to it. */
    if (controls) {
        const int32_t cy = y + PAD + COVER_PX + CONTROLS_H / 2 + 4;
        gfx_rect((float)(x + PAD), (float)(cy - CONTROLS_H / 2 + 2), CARD_W - 2.0f * PAD, 1.0f, 0.0f,
                 FADED(THEME_DIVIDER));
        static const char *const keys[3] = { "LT", "RS", "RT" };
        const char *labels[3] = { T("Previous"), T("Play/Pause"), T("Next") };
        int32_t widths[3], total = 0;
        for (int i = 0; i < 3; i++) {
            widths[i] = (int32_t)(gfx_text_width(keys[i], 1) * 0.8f) + 14 + 8 +
                        (int32_t)(gfx_text_width(labels[i], 1) * 0.8f);
            total += widths[i];
        }
        const int32_t gap = (CARD_W - 2 * PAD - total) / 2;
        int32_t kx = x + PAD;
        for (int i = 0; i < 3; i++) {
            const int32_t kw = (int32_t)(gfx_text_width(keys[i], 1) * 0.8f) + 14;
            gfx_rect((float)kx, (float)(cy - 11), (float)kw, 22.0f, 6.0f, FADED(THEME_BORDER));
            small(kx + 7, cy - 8, FADED(THEME_TEXT_2), keys[i]);
            small(kx + kw + 8, cy - 8, FADED(THEME_TEXT_3), labels[i]);
            kx += widths[i] + gap;
        }
    }
#undef FADED
}
