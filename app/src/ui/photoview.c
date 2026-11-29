#include "ui/photoview.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "airplay/airplay.h"
#include "core/lang.h"
#include "ui/gfx.h"
#include "ui/image.h"
#include "ui/theme.h"
#include "ui/ui.h"

enum {
    MAX_W = 1920, MAX_H = 1080,   /* decoded no bigger than the TV's output */
    FADE = 24,                    /* a photo's fade in, 0.4 s */
    CAPTION = 240,                /* the line at the bottom: 4 s, then it fades */
};

/* Decoding a phone's JPEG takes a moment: a thread of its own, the drawing thread making the GPU image. */
static GfxImage *shown, *previous;           /* the photo, and the one it fades in over */
static int shown_w, shown_h, previous_w, previous_h;
static unsigned shown_number = (unsigned)-1, asked_number = (unsigned)-1;
static uint32_t shown_since;
static atomic_bool decoding;
static pthread_mutex_t decoded_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *decoded;
static int decoded_w, decoded_h;
static unsigned decoded_number;

typedef struct {
    uint8_t *data;
    size_t size;
    unsigned number;
} Job;

static void *decode(void *arg)
{
    Job *job = arg;
    int w = 0, h = 0;
    uint8_t *rgba = image_decode_within(job->data, job->size, MAX_W, MAX_H, &w, &h);
    if (!rgba)
        printf("[W] photoview: the photo (%u bytes) didn't decode\n", (unsigned)job->size);
    pthread_mutex_lock(&decoded_lock);
    free(decoded);
    decoded = rgba;
    decoded_w = w;
    decoded_h = h;
    decoded_number = job->number;
    pthread_mutex_unlock(&decoded_lock);
    free(job->data);
    free(job);
    atomic_store(&decoding, false);
    return NULL;
}

bool photoview_shown(void)
{
    unsigned number;
    return airplay_photo_showing(&number);
}

void photoview_update(const InputState *input)
{
    for (int i = 0; i < INPUT_PADS; i++)
        if (input->pressed[i] & (INPUT_GAMEPAD_B | INPUT_GAMEPAD_BACK)) {
            airplay_hide_photo();
            return;
        }
}

/* The photo's place: its own shape, as large as fits the screen. */
static void place(int w, int h, uint32_t width, uint32_t height, float *x, float *y, float *dw, float *dh)
{
    float k = (float)width / (float)w;
    if ((float)h * k > (float)height)
        k = (float)height / (float)h;
    *dw = (float)w * k;
    *dh = (float)h * k;
    *x = ((float)width - *dw) / 2.0f;
    *y = ((float)height - *dh) / 2.0f;
}

void photoview_draw(uint32_t width, uint32_t height)
{
    unsigned number;
    airplay_photo_showing(&number);
    /* A new photo: decode it (one at a time; a newer one waits for the decoder). */
    if (number != asked_number && !atomic_load(&decoding)) {
        Job *job = malloc(sizeof *job);
        if (job && (job->data = airplay_copy_photo(&job->number, &job->size)) != NULL) {
            asked_number = job->number;
            atomic_store(&decoding, true);
            pthread_t thread;
            if (pthread_create(&thread, NULL, decode, job) == 0) {
                pthread_detach(thread);
            } else {
                atomic_store(&decoding, false);
                free(job->data);
                free(job);
            }
        } else {
            free(job);
            asked_number = number;
        }
    }
    pthread_mutex_lock(&decoded_lock);
    uint8_t *rgba = decoded;
    const int w = decoded_w, h = decoded_h;
    const unsigned decoded_as = decoded_number;
    decoded = NULL;
    pthread_mutex_unlock(&decoded_lock);
    if (rgba) {
        if (previous)
            gfx_image_free(previous);
        previous = shown;
        previous_w = shown_w;
        previous_h = shown_h;
        shown = gfx_image_create(rgba, w, h);
        shown_w = w;
        shown_h = h;
        shown_number = decoded_as;
        shown_since = gfx_frame();
        free(rgba);
    }

    gfx_rect(0.0f, 0.0f, (float)width, (float)height, 0.0f, 0xFF000000);
    const uint32_t age = gfx_frame() - shown_since;
    const float t = shown ? (age >= FADE ? 1.0f : (float)age / FADE) : 0.0f;
    float x, y, dw, dh;
    if (previous && t < 1.0f) {
        place(previous_w, previous_h, width, height, &x, &y, &dw, &dh);
        gfx_image(previous, x, y, dw, dh, ((uint32_t)((1.0f - t) * 255.0f) << 24) | 0xFFFFFF);
    }
    if (shown) {
        /* In: a fade, and a slight zoom down to its place. */
        place(shown_w, shown_h, width, height, &x, &y, &dw, &dh);
        const float e = 1.0f - (1.0f - t) * (1.0f - t), grow = 1.0f + 0.03f * (1.0f - e);
        const float gx = x - dw * (grow - 1.0f) / 2.0f, gy = y - dh * (grow - 1.0f) / 2.0f;
        gfx_image(shown, gx, gy, dw * grow, dh * grow, ((uint32_t)(e * 255.0f) << 24) | 0xFFFFFF);
    } else {
        gfx_spinner((float)width / 2.0f, (float)height / 2.0f, 18.0f, THEME_TEXT_3);
    }
    if (shown && previous && t >= 1.0f) {
        gfx_image_free(previous);
        previous = NULL;
    }

    /* For a few seconds: whose photo, and how to leave. */
    if (age < CAPTION + FADE || !shown) {
        const float a = !shown || age < CAPTION ? 1.0f : 1.0f - (float)(age - CAPTION) / FADE;
        AirplayView v;
        airplay_get_view(&v);
        char line[128];
        if (v.sender[0])
            snprintf(line, sizeof line, T("Photo from %s"), v.sender);
        else
            snprintf(line, sizeof line, "%s", T("Photo from your phone"));
        const int32_t lw = gfx_text_width(line, 1) + gfx_text_width(T("Back"), 1) + 90;
        const float bx = ((float)width - (float)lw) / 2.0f, by = (float)height - 76.0f;
        const uint32_t alpha = (uint32_t)(a * 255.0f);
        gfx_rect(bx, by, (float)lw, 44.0f, 22.0f, ((alpha * 0xC0 / 255) << 24) | 0x101012);
        gfx_text((int32_t)bx + 20, (int32_t)by + 12, 1, (alpha << 24) | (THEME_TEXT & 0xFFFFFF), line);
        const int32_t hx = (int32_t)bx + 20 + gfx_text_width(line, 1) + 24;
        if (a > 0.5f)
            gfx_hint(hx, (int32_t)by + 22, 'B', T("Back"), THEME_TEXT_2);
    }
    (void)shown_number;
}
