/* Checks the macroblock-at-a-time deblocking kernels (libavcodec/ppc/h264_xenon_deblock.h) against the C filters
 * FFmpeg applies edge by edge (h264dsp_template.c, copied here), on random pixels, thresholds and limits: every
 * variant of each kernel, with the whole picture compared afterwards so a byte written out of place shows too.
 * Built for PowerPC with AltiVec and run under QEMU by dev/vmx_test/run.sh. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libavcodec/ppc/h264_xenon_deblock.h"

static uint32_t seed = 12345;
static unsigned rnd(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed >> 8;
}

static int clip(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static int iabs(int v)
{
    return v < 0 ? -v : v;
}

/* FFmpeg's h264_loop_filter_luma: xs across the edge, ys along it, n pixels to each of tc0's four limits. */
static void ref_luma(uint8_t *pix, int xs, int ys, int n, int alpha, int beta, const int8_t *tc0)
{
    for (int i = 0; i < 4; i++) {
        const int tc_orig = tc0[i];
        if (tc_orig < 0) {
            pix += n * ys;
            continue;
        }
        for (int d = 0; d < n; d++, pix += ys) {
            const int p0 = pix[-xs], p1 = pix[-2 * xs], p2 = pix[-3 * xs], q0 = pix[0], q1 = pix[xs], q2 = pix[2 * xs];
            if (iabs(p0 - q0) < alpha && iabs(p1 - p0) < beta && iabs(q1 - q0) < beta) {
                int tc = tc_orig, delta;
                if (iabs(p2 - p0) < beta) {
                    if (tc_orig)
                        pix[-2 * xs] = p1 + clip(((p2 + ((p0 + q0 + 1) >> 1)) >> 1) - p1, -tc_orig, tc_orig);
                    tc++;
                }
                if (iabs(q2 - q0) < beta) {
                    if (tc_orig)
                        pix[xs] = q1 + clip(((q2 + ((p0 + q0 + 1) >> 1)) >> 1) - q1, -tc_orig, tc_orig);
                    tc++;
                }
                delta = clip((((q0 - p0) * 4) + (p1 - q1) + 4) >> 3, -tc, tc);
                pix[-xs] = clip(p0 + delta, 0, 255);
                pix[0] = clip(q0 - delta, 0, 255);
            }
        }
    }
}

/* FFmpeg's h264_loop_filter_luma_intra, sixteen pixels. */
static void ref_luma_intra(uint8_t *pix, int xs, int ys, int alpha, int beta)
{
    for (int d = 0; d < 16; d++, pix += ys) {
        const int p2 = pix[-3 * xs], p1 = pix[-2 * xs], p0 = pix[-xs], q0 = pix[0], q1 = pix[xs], q2 = pix[2 * xs];
        if (iabs(p0 - q0) < alpha && iabs(p1 - p0) < beta && iabs(q1 - q0) < beta) {
            if (iabs(p0 - q0) < ((alpha >> 2) + 2)) {
                if (iabs(p2 - p0) < beta) {
                    const int p3 = pix[-4 * xs];
                    pix[-xs] = (p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3;
                    pix[-2 * xs] = (p2 + p1 + p0 + q0 + 2) >> 2;
                    pix[-3 * xs] = (2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3;
                } else {
                    pix[-xs] = (2 * p1 + p0 + q1 + 2) >> 2;
                }
                if (iabs(q2 - q0) < beta) {
                    const int q3 = pix[3 * xs];
                    pix[0] = (p1 + 2 * p0 + 2 * q0 + 2 * q1 + q2 + 4) >> 3;
                    pix[xs] = (p0 + q0 + q1 + q2 + 2) >> 2;
                    pix[2 * xs] = (2 * q3 + 3 * q2 + q1 + q0 + p0 + 4) >> 3;
                } else {
                    pix[0] = (2 * q1 + q0 + p1 + 2) >> 2;
                }
            } else {
                pix[-xs] = (2 * p1 + p0 + q1 + 2) >> 2;
                pix[0] = (2 * q1 + q0 + p1 + 2) >> 2;
            }
        }
    }
}

/* FFmpeg's h264_loop_filter_chroma for 4:2:0 (two pixels to a limit) and its _intra (tc0 NULL). */
static void ref_chroma(uint8_t *pix, int xs, int ys, int alpha, int beta, const int8_t *tc0)
{
    for (int i = 0; i < 4; i++) {
        const int tc = tc0 ? tc0[i] : 1;
        if (tc <= 0) {
            pix += 2 * ys;
            continue;
        }
        for (int d = 0; d < 2; d++, pix += ys) {
            const int p0 = pix[-xs], p1 = pix[-2 * xs], q0 = pix[0], q1 = pix[xs];
            if (iabs(p0 - q0) < alpha && iabs(p1 - p0) < beta && iabs(q1 - q0) < beta) {
                if (tc0) {
                    const int delta = clip(((q0 - p0) * 4 + (p1 - q1) + 4) >> 3, -tc, tc);
                    pix[-xs] = clip(p0 + delta, 0, 255);
                    pix[0] = clip(q0 - delta, 0, 255);
                } else {
                    pix[-xs] = (2 * p1 + p0 + q1 + 2) >> 2;
                    pix[0] = (2 * q1 + q0 + p1 + 2) >> 2;
                }
            }
        }
    }
}

#define NOINLINE __attribute__((noinline))
#define LUMA(dir, e0, inner) \
static NOINLINE void luma_##dir##_##e0##inner(uint8_t *pix, ptrdiff_t stride, xv_u8 a0, xv_u8 b0, xv_u8 aI, xv_u8 bI, \
                                              xv_s8 tc) \
{ \
    xd_luma_##dir##_work(pix, stride, a0, b0, aI, bI, tc, e0, inner); \
}
LUMA(v, 1, 0) LUMA(v, 2, 0) LUMA(v, 0, 1) LUMA(v, 1, 1) LUMA(v, 2, 1) LUMA(v, 0, 2) LUMA(v, 1, 2) LUMA(v, 2, 2)
LUMA(h, 1, 0) LUMA(h, 2, 0) LUMA(h, 0, 1) LUMA(h, 1, 1) LUMA(h, 2, 1) LUMA(h, 0, 2) LUMA(h, 1, 2) LUMA(h, 2, 2)
typedef void (*LumaFn)(uint8_t *, ptrdiff_t, xv_u8, xv_u8, xv_u8, xv_u8, xv_s8);
static const LumaFn luma_fn[2][3][3] = {
    { { NULL, luma_v_01, luma_v_02 }, { luma_v_10, luma_v_11, luma_v_12 }, { luma_v_20, luma_v_21, luma_v_22 } },
    { { NULL, luma_h_01, luma_h_02 }, { luma_h_10, luma_h_11, luma_h_12 }, { luma_h_20, luma_h_21, luma_h_22 } },
};

#define CHROMA(dir, e0, inner) \
static NOINLINE void chroma_##dir##_##e0##inner(uint8_t *cb, uint8_t *cr, ptrdiff_t stride, xv_u8 a0, xv_u8 b0, \
                                                xv_u8 t0, xv_u8 aI, xv_u8 bI, xv_u8 tI) \
{ \
    xd_chroma_##dir##_work(cb, cr, stride, a0, b0, t0, aI, bI, tI, e0, inner); \
}
CHROMA(v, 1, 0) CHROMA(v, 2, 0) CHROMA(v, 0, 1) CHROMA(v, 1, 1) CHROMA(v, 2, 1)
CHROMA(h, 1, 0) CHROMA(h, 2, 0) CHROMA(h, 0, 1) CHROMA(h, 1, 1) CHROMA(h, 2, 1)
typedef void (*ChromaFn)(uint8_t *, uint8_t *, ptrdiff_t, xv_u8, xv_u8, xv_u8, xv_u8, xv_u8, xv_u8);
static const ChromaFn chroma_fn[2][3][2] = {
    { { NULL, chroma_v_01 }, { chroma_v_10, chroma_v_11 }, { chroma_v_20, chroma_v_21 } },
    { { NULL, chroma_h_01 }, { chroma_h_10, chroma_h_11 }, { chroma_h_20, chroma_h_21 } },
};

typedef union {
    xv_u8 v;
    uint8_t b[16];
} Vec;

static xv_u8 splat(int value)
{
    Vec t;
    memset(t.b, value, 16);
    return t.v;
}

/* Pixels that give the filters work: a slow drift with small steps, a jump now and then, or plain noise. */
static void fill(uint8_t *p, int w, int h, int stride, int kind)
{
    for (int y = 0; y < h; y++) {
        int v = rnd() & 255;
        for (int x = 0; x < w; x++) {
            if (kind == 0)
                v = rnd() & 255;
            else if (rnd() % (kind == 1 ? 9 : 40) == 0)
                v = rnd() & 255;
            else
                v = clip(v + (int)(rnd() % (kind == 1 ? 9 : 5)) - (kind == 1 ? 4 : 2), 0, 255);
            p[y * stride + x] = v;
        }
    }
    if (kind == 2)   /* and down the columns, for the horizontal edges */
        for (int y = 1; y < h; y++)
            for (int x = 0; x < w; x++)
                if (rnd() % 12)
                    p[y * stride + x] = clip(p[(y - 1) * stride + x] + (int)(rnd() % 5) - 2, 0, 255);
}

enum { LW = 64, LH = 48, LS = 64, CW = 48, CH = 32, CS = 48 };
static uint8_t luma_a[LS * LH + 32] __attribute__((aligned(16))), luma_b[LS * LH + 32] __attribute__((aligned(16)));
static uint8_t luma_0[LS * LH + 32], cb_0[CS * CH + 32];   /* before filtering: to count the cases with work in them */
static uint8_t cb_a[CS * CH + 32] __attribute__((aligned(16))), cb_b[CS * CH + 32] __attribute__((aligned(16)));
static uint8_t cr_a[CS * CH + 32] __attribute__((aligned(16))), cr_b[CS * CH + 32] __attribute__((aligned(16)));

static int random_alpha(void)
{
    const unsigned r = rnd() % 8;
    return r == 0 ? 0 : r == 1 ? 255 : r < 5 ? 4 + rnd() % 40 : rnd() % 256;
}

static int random_beta(void)
{
    const unsigned r = rnd() % 8;
    return r == 0 ? 0 : r < 6 ? 2 + rnd() % 17 : rnd() % 256;
}

int main(void)
{
    int failures = 0;
    long checked = 0, changed = 0;
    for (int iter = 0; iter < 60000; iter++) {
        const int dir = iter & 1, kind = (iter >> 1) % 3;
        const int e0 = rnd() % 3, inner = rnd() % 3;
        const int alpha0 = random_alpha(), beta0 = random_beta(), alphaI = random_alpha(), betaI = random_beta();
        Vec tc;
        if (!e0 && !inner)
            continue;
        for (int i = 0; i < 16; i++)
            tc.b[i] = rnd() % 5 == 0 ? 0xFF : rnd() % 3 == 0 ? 0 : rnd() % 26;
        fill(luma_a, LW, LH, LS, kind);
        memcpy(luma_b, luma_a, sizeof(luma_a));
        memcpy(luma_0, luma_a, sizeof(luma_a));
        {
            uint8_t *const pa = luma_a + 16 * LS + 16, *const pb = luma_b + 16 * LS + 16;
            const int xs = dir ? LS : 1, ys = dir ? 1 : LS;
            if (e0 == 1)
                ref_luma(pa, xs, ys, 4, alpha0, beta0, (int8_t *)tc.b);
            else if (e0 == 2)
                ref_luma_intra(pa, xs, ys, alpha0, beta0);
            for (int e = 1; e < 4; e++)
                if (inner == 2 || (inner == 1 && e == 2))
                    ref_luma(pa + 4 * e * xs, xs, ys, 4, alphaI, betaI, (int8_t *)tc.b + 4 * e);
            luma_fn[dir][e0][inner](pb, LS, splat(alpha0), splat(beta0), splat(alphaI), splat(betaI), (xv_s8)tc.v);
        }
        checked++;
        changed += memcmp(luma_a, luma_0, sizeof(luma_a)) != 0;
        if (memcmp(luma_a, luma_b, sizeof(luma_a))) {
            if (failures++ < 10) {
                int at = 0;
                while (luma_a[at] == luma_b[at])
                    at++;
                printf("luma %s e0 %d inner %d: differs first at x %d, y %d (C %d, vector %d); alpha %d/%d beta %d/%d\n",
                       dir ? "horizontal" : "vertical", e0, inner, at % LS - 16, at / LS - 16, luma_a[at], luma_b[at],
                       alpha0, alphaI, beta0, betaI);
            }
        }
    }
    for (int iter = 0; iter < 60000; iter++) {
        const int dir = iter & 1, kind = (iter >> 1) % 3, at = 16 + 8 * ((iter >> 3) & 1);
        const int e0 = rnd() % 3, inner = rnd() % 2;
        /* each plane its own thresholds and limits, as when Cb's and Cr's quantisers differ */
        int alpha[2][2], beta[2][2];
        int8_t tcs[2][2][4];
        Vec a0, b0, t0, aI, bI, tI;
        if (!e0 && !inner)
            continue;
        for (int plane = 0; plane < 2; plane++)
            for (int edge = 0; edge < 2; edge++) {
                alpha[plane][edge] = random_alpha();
                beta[plane][edge] = random_beta();
                for (int i = 0; i < 4; i++)
                    tcs[plane][edge][i] = rnd() % 4 == 0 ? 0 : 1 + rnd() % 26;
            }
        for (int plane = 0; plane < 2; plane++)
            for (int i = 0; i < 8; i++) {
                a0.b[8 * plane + i] = alpha[plane][0];
                b0.b[8 * plane + i] = beta[plane][0];
                t0.b[8 * plane + i] = tcs[plane][0][i / 2];
                aI.b[8 * plane + i] = alpha[plane][1];
                bI.b[8 * plane + i] = beta[plane][1];
                tI.b[8 * plane + i] = tcs[plane][1][i / 2];
            }
        fill(cb_a, CW, CH, CS, kind);
        fill(cr_a, CW, CH, CS, kind);
        memcpy(cb_b, cb_a, sizeof(cb_a));
        memcpy(cb_0, cb_a, sizeof(cb_a));
        memcpy(cr_b, cr_a, sizeof(cr_a));
        for (int plane = 0; plane < 2; plane++) {
            uint8_t *const p = (plane ? cr_a : cb_a) + 16 * CS + at;
            const int xs = dir ? CS : 1, ys = dir ? 1 : CS;
            if (e0)
                ref_chroma(p, xs, ys, alpha[plane][0], beta[plane][0], e0 == 2 ? NULL : tcs[plane][0]);
            if (inner)
                ref_chroma(p + 4 * xs, xs, ys, alpha[plane][1], beta[plane][1], tcs[plane][1]);
        }
        chroma_fn[dir][e0][inner](cb_b + 16 * CS + at, cr_b + 16 * CS + at, CS, a0.v, b0.v, t0.v, aI.v, bI.v, tI.v);
        checked++;
        changed += memcmp(cb_a, cb_0, sizeof(cb_a)) != 0;
        if (memcmp(cb_a, cb_b, sizeof(cb_a)) || memcmp(cr_a, cr_b, sizeof(cr_a))) {
            if (failures++ < 10)
                printf("chroma %s e0 %d inner %d at %d: differs\n", dir ? "horizontal" : "vertical", e0, inner, at);
        }
    }
    printf("deblocking kernels: %ld cases (the filters changed pixels in %ld), %d differ: %s\n", checked, changed,
           failures, failures ? "FAIL" : "PASS");
    return failures != 0;
}
