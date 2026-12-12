/*
 * aui_cursor.c - the twelve pointer shapes, rasterized by the UI's own rasterizer into
 * premultiplied pixels that the platform shells turn into hardware cursors.
 *
 * The ten static outlines are the cursor paths of the mocu-xcursor theme, drawn
 * on its 24-unit grid and dedicated to the public domain under CC0 1.0 Universal; here they
 * are placed and scaled on a 32-unit canvas. Each is drawn as a light rim, filled and stroked
 * twice the rim's width so that exactly the rim shows outside, then as a dark body filled over
 * it. A soft shadow (the alpha, offset and blurred by three box passes) goes under the whole
 * cursor. PROGRESS and WAIT turn a fading clay comet on a dark badge: 48 frames, 0.8 s a
 * turn, 60 frames a second. The only strings in this file are SVG path data.
 */
#include "aui_internal.h"

#define CANVAS 32.0f /* the canvas in units; size / CANVAS pixels a unit */

/* mocu-xcursor (CC0 1.0): default */
#define ARROW_D "m1 1v13.75l3.94-1.63 1.72 4.16 1.84-0.78-1.71-4.15 3.94-1.63z"

/* a shape: its path on the 24-unit grid, its place on the canvas (canvas = o + k * source)
 * and its hotspot in source units */
typedef struct cur_shape { const char *d; float ox, oy, k, hx, hy; } cur_shape;

/* centred on the canvas point (15.5, 15.5): half a unit up and left, the shadow falls the
 * other way */
#define AT(cx, cy, k) 15.5f - (cx) * (k), 15.5f - (cy) * (k), (k), (cx), (cy)

static const cur_shape SHAPES[AUI_CURSOR_COUNT] = {
    {ARROW_D, 4.5f, 2.2f, 1.12f, 1, 1}, /* the tip at (5.62, 3.32) */
    {"m9 4v1h2v13h-2v1h5v-1h-2v-13h2v-1z", AT(11.5f, 11.5f, 1.05f)},           /* text */
    {"m8 6-6 5.5 6 5.5v-4h7v4l6-5.5-6-5.5v4h-7v-4z", AT(11.5f, 11.5f, 1.0f)}, /* ew-resize */
    {"m7 2a1 1 0 0 0-1 1v11h-1v-4.5l-2 2c-0.5 0.5-0.5 1-0.25 1.5l2 4h9.5l1.75-3.5v-3.5a1 1 0 0 0-1-1v2h-1v-3a1 1 0 0 0-1-1h-1"
     "v3h-1v-3a1 1 0 0 0-1-1h-1v4h-1v-7a1 1 0 0 0-1-1z",
     11.5f - 7 * 1.12f, 4.0f - 2 * 1.12f, 1.12f, 7, 2}, /* pointer: the fingertip at (11.5, 4) */
    {"m11 1-3.5 4h7l-3.5-4zm-6 6.5-4 3.5 4 3.5v-7zm12 0v7l4-3.5-4-3.5zm-6 0.5a3 3 0 0 0-3 3 3 3 0 0 0 3 3 3 3 0 0 0 3-3 3 3 0 0 0"
     "-3-3zm-3.5 9 3.5 4 3.5-4h-7z",
     AT(11.0f, 11.0f, 1.0f)},                                                   /* all-scroll */
    {"m6 15 5.5 6 5.5-6h-4v-7h4l-5.5-6-5.5 6h4v7z", AT(11.5f, 11.5f, 1.0f)},   /* ns-resize */
    {"m18 5v8l-3-3-5 5 3 3h-8v-8l3 3 5-5-3-3z", AT(11.5f, 11.5f, 1.0f)},       /* nesw-resize */
    {"m5 5v8l3-3 5 5-3 3h8v-8l-3 3-5-5 3-3z", AT(11.5f, 11.5f, 1.0f)},         /* nwse-resize */
    {"m11 3v8h-8v1h8v8h1v-8h8v-1h-8v-8z", AT(11.5f, 11.5f, 1.0f)},             /* crosshair */
    {"m12 3.25a8.75 8.75 0 0 0-8.75 8.75 8.75 8.75 0 0 0 8.75 8.75 8.75 8.75 0 0 0 8.75-8.75 8.75 8.75 0 0 0-8.75-8.75zm0 2.5a6.25"
     " 6.25 0 0 1 5.21 9.7l-8.66-8.66a6.25 6.25 0 0 1 3.45-1.04zm-5.21 2.8 8.66 8.66a6.25 6.25 0 0 1-3.45 1.04 6.25 6.25 0 0 1-5.21"
     "-9.7z",
     AT(12.0f, 12.0f, 1.0f)},           /* not-allowed */
    {ARROW_D, 2.8f, 2.0f, 1.0f, 1, 1},  /* PROGRESS: the arrow up left, a badge down right */
    {0, 0, 0, 1.0f, 15.5f, 15.5f},      /* WAIT: the badge alone, hotspot at its centre */
};

/* the turning badges: centre, rim radius, body radius, the comet's middle radius and width */
static const float BADGE[2][6] = {{20.8f, 20.8f, 6.1f, 5.1f, 3.4f, 1.5f}, {15.5f, 15.5f, 9.2f, 8.1f, 5.6f, 2.2f}};

int aui_cursor_size(float scale) {
    int s = (int)(CANVAS * scale + 0.5f);
    return AUI_CLAMP(s, 32, 96);
}

int aui_cursor_anim_frame(double t) {
    double f = t / AUI_CURSOR_PERIOD;
    int i;
    if (!(f > -1e15 && f < 1e15)) return 0; /* NaN, infinities, absurd clocks */
    f -= (double)(long long)f;              /* the fraction of a turn, toward zero */
    if (f < 0) f += 1.0;
    i = (int)(f * AUI_CURSOR_FRAMES);
    return AUI_CLAMP(i, 0, AUI_CURSOR_FRAMES - 1);
}

/* a filled circle, chords within about 0.07 pixel */
static void disc(aui_cmd_list *cl, float u, float cx, float cy, float r, aui_color c) {
    aui_vec2 p[128];
    int n = (int)(AUI_PI * aui_sqrtf(r * u * 5.0f)) + 8, i;
    if (n > 128) n = 128;
    for (i = 0; i < n; i++) {
        float a = 2 * AUI_PI * (float)i / (float)n;
        p[i].x = (cx + r * aui_cosf(a)) * u;
        p[i].y = (cy + r * aui_sinf(a)) * u;
    }
    aui_cmd_add_path(cl, p, (uint32_t)n, 0, c, AUI_PATH_FILL);
}

/* the comet: a ring band that fades over 300 degrees behind its head, with a round head; each
 * pixel's coverage is computed from its distance to the circle and to the head (one pixel of
 * anti-aliasing), its colour runs from the tail colour to the head colour, source-over */
static void comet(uint8_t *out, int size, int bgra, float u, const float *bd, float phase, aui_color tailc, aui_color headc) {
    float cx = bd[0] * u, cy = bd[1] * u, rm = bd[4] * u, ht = 0.5f * bd[5] * u;
    float head = 2 * AUI_PI * phase - 0.5f * AUI_PI, hx = cx + rm * aui_cosf(head), hy = cy + rm * aui_sinf(head);
    int ct[2][3] = {{(int)(tailc >> 24), (int)(tailc >> 16 & 255), (int)(tailc >> 8 & 255)},
                    {(int)(headc >> 24), (int)(headc >> 16 & 255), (int)(headc >> 8 & 255)}};
    int x0 = AUI_MAX(0, aui_ifloor(cx - rm - ht - 1)), x1 = AUI_MIN(size, aui_ifloor(cx + rm + ht + 2));
    int y0 = AUI_MAX(0, aui_ifloor(cy - rm - ht - 1)), y1 = AUI_MIN(size, aui_ifloor(cy + rm + ht + 2)), x, y, k;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++) {
            float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy, ex = (float)x + 0.5f - hx, ey = (float)y + 0.5f - hy;
            float band = AUI_CLAMP(ht + 0.5f - aui_absf(aui_sqrtf(dx * dx + dy * dy) - rm), 0.0f, 1.0f);
            float cap = AUI_CLAMP(ht + 0.5f - aui_sqrtf(ex * ex + ey * ey), 0.0f, 1.0f), tail = 0, cov, m;
            uint8_t *p = out + ((size_t)y * (size_t)size + (size_t)x) * 4;
            uint32_t s;
            if (band > 0) {
                float lag = head - aui_atan2f(dy, dx); /* how far behind the head, clockwise */
                lag -= 2 * AUI_PI * aui_floorf(lag / (2 * AUI_PI));
                if (lag < 5.2f) {
                    float t = 1.0f - lag / 5.2f;
                    tail = t * t;
                }
            }
            cov = AUI_MAX(band * tail, cap);
            if (cov <= 0) continue;
            m = AUI_MAX(tail, cap);
            s = (uint32_t)(cov * 255.0f + 0.5f);
            for (k = 0; k < 3; k++) {
                uint32_t c = (uint32_t)((float)ct[0][k] + (float)(ct[1][k] - ct[0][k]) * m + 0.5f);
                int ch = bgra ? 2 - k : k;
                p[ch] = (uint8_t)aui_div255(c * s + p[ch] * (255u - s));
            }
            p[3] = (uint8_t)aui_div255(255u * s + p[3] * (255u - s));
        }
}

/* one pass of a sliding box average along rows (step 1) or columns (step size) */
static void box(const uint8_t *src, uint8_t *dst, int size, int rad, int vertical) {
    int k = 2 * rad + 1, i, j;
    for (i = 0; i < size; i++) {
        const uint8_t *s = vertical ? src + i : src + (size_t)i * (size_t)size;
        uint8_t *d = vertical ? dst + i : dst + (size_t)i * (size_t)size;
        size_t st = vertical ? (size_t)size : 1;
        uint32_t sum = 0;
        for (j = 0; j < rad && j < size; j++) sum += s[(size_t)j * st];
        for (j = 0; j < size; j++) {
            if (j + rad < size) sum += s[(size_t)(j + rad) * st];
            d[(size_t)j * st] = (uint8_t)((sum + (uint32_t)k / 2) / (uint32_t)k);
            if (j - rad >= 0) sum -= s[(size_t)(j - rad) * st];
        }
    }
}

/* the soft shadow: the alpha moved by (1, 1.8) units, three box passes each way (close to a
 * Gaussian), black at `opacity`, under the cursor: the colours stay, only alpha grows */
static void shadow(uint8_t *out, int size, float u, uint32_t opacity) {
    uint8_t sbuf[96 * 96], tbuf[96 * 96], *heap = NULL, *sh = sbuf, *tmp = tbuf;
    int dx = aui_iround(1.0f * u), dy = aui_iround(1.8f * u), rad = AUI_CLAMP(aui_iround(1.25f * u), 1, 8), x, y, pass;
    size_t i, n = (size_t)size * (size_t)size;
    if (size > 96) {
        heap = malloc(n * 2);
        if (!heap) return;
        sh = heap;
        tmp = heap + n;
    }
    for (y = 0; y < size; y++)
        for (x = 0; x < size; x++) {
            int sx = x - dx, sy = y - dy;
            sh[(size_t)y * (size_t)size + (size_t)x] =
                sx >= 0 && sy >= 0 && sx < size && sy < size ? out[((size_t)sy * (size_t)size + (size_t)sx) * 4 + 3] : 0;
        }
    for (pass = 0; pass < 3; pass++) {
        box(sh, tmp, size, rad, 0);
        box(tmp, sh, size, rad, 1);
    }
    for (i = 0; i < n; i++) {
        uint32_t fa = out[i * 4 + 3], sa = aui_div255((uint32_t)sh[i] * opacity);
        out[i * 4 + 3] = (uint8_t)(fa + aui_div255((255u - fa) * sa));
    }
    free(heap);
}

void aui_cursor_raster(int cursor, int size, int dark, float phase, int format, uint8_t *out, int *hx, int *hy) {
    /* body, rim, the "not allowed" red, the comet's tail and head, the shadow's opacity */
    static const aui_color LIGHT[6] = {AUI_HEX(0x181715), AUI_HEX(0xfaf8f4), AUI_HEX(0xb53622), AUI_HEX(0xc65d1e), AUI_HEX(0xdf7530), 92};
    static const aui_color DARK[6] = {AUI_HEX(0x141619), AUI_HEX(0xf4f1ea), AUI_HEX(0xe06b58), AUI_HEX(0xe29258), AUI_HEX(0xe29258), 144};
    const aui_color *col = dark ? DARK : LIGHT;
    const cur_shape *sh;
    aui_cmd_list cl;
    aui_target t;
    aui_irect all;
    float u, rim;
    int spin;
    if (!out || size <= 0 || size > 1024) return;
    memset(out, 0, (size_t)size * (size_t)size * 4);
    if (cursor < 0 || cursor >= AUI_CURSOR_COUNT) cursor = AUI_CURSOR_ARROW;
    sh = &SHAPES[cursor];
    spin = cursor == AUI_CURSOR_PROGRESS ? 0 : cursor == AUI_CURSOR_WAIT ? 1 : -1;
    u = (float)size / CANVAS;
    rim = (dark ? 1.15f : 1.05f) * u;
    phase -= aui_floorf(phase);
    if (!(phase >= 0.0f && phase < 1.0f)) phase = 0;
    aui_cmd_init(&cl);
    if (sh->d) { /* the rim first, filled and stroked at twice its width; the body filled over it */
        aui_svg_emit(&cl, sh->d, sh->ox * u, sh->oy * u, sh->k * u, 2 * rim, col[1], AUI_PATH_FILL | AUI_PATH_STROKE);
        aui_svg_emit(&cl, sh->d, sh->ox * u, sh->oy * u, sh->k * u, 0, cursor == AUI_CURSOR_NOT_ALLOWED ? col[2] : col[0],
                     AUI_PATH_FILL);
    }
    if (cursor == AUI_CURSOR_CROSSHAIR) disc(&cl, u, 15.5f, 15.5f, 0.9f, col[3]); /* a clay point where the lines cross */
    if (spin >= 0) {
        const float *bd = BADGE[spin];
        disc(&cl, u, bd[0], bd[1], bd[2], col[1]);
        disc(&cl, u, bd[0], bd[1], bd[3], col[0]);
    }
    t.pixels = out;
    t.w = t.h = size;
    t.stride = size * 4;
    t.format = format == AUI_PIX_RGBA8 ? AUI_PIX_RGBA8 : AUI_PIX_BGRA8;
    all.x = all.y = 0;
    all.w = all.h = size;
    /* on a cleared target, source-over leaves exactly the premultiplied colours */
    aui_raster(&t, &cl, NULL, all);
    aui_cmd_free(&cl);
    if (spin >= 0) comet(out, size, t.format == AUI_PIX_BGRA8, u, BADGE[spin], phase, col[3], col[4]);
    shadow(out, size, u, col[5]);
    /* the hotspot: the pixel that holds the tip, the fingertip or the centre */
    if (hx) *hx = AUI_CLAMP(aui_ifloor((sh->ox + sh->hx * sh->k) * u), 0, size - 1);
    if (hy) *hy = AUI_CLAMP(aui_ifloor((sh->oy + sh->hy * sh->k) * u), 0, size - 1);
}
