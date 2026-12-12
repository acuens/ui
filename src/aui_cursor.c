/*
 * aui_cursor.c - the twelve pointer shapes: original vector geometry on a 28-unit canvas
 * (drawn within its central 24 units, room left for the outline), rasterized by the UI's own
 * rasterizer into premultiplied pixels that the platform shells turn into hardware cursors.
 * PROGRESS and WAIT turn with a phase in [0, 1): 16 frames, one every 50 ms.
 *
 * Light bodies with an ink outline read on paper, ink and bright images alike; the clay
 * accent marks what moves. Shapes are SVG path data; the turning arcs are generated.
 */
#include "aui_internal.h"

/* a part: its role, a stroke width in tenths of a unit, its path */
enum {
    BODY_OUTLINED, /* filled with the body colour, then outlined in ink */
    HALO,          /* stroked in the body colour: the light rim of a line */
    INK,           /* stroked in ink */
    ERR,           /* stroked in the "not allowed" red */
    BODY_FILL,     /* filled with the body colour */
    ACCENT_FILL    /* filled with the clay accent */
};
typedef struct cur_part { unsigned char role, w10; const char *d; } cur_part;
typedef struct cur_shape { unsigned char first, count, hx4, hy4; } cur_shape; /* hotspot in quarter units */

#define ARROW_D "M4 3V21l4.4-4.1 2.8 6.5 3-1.3-2.8-6.3 6-.1z"
#define IBEAM_D "M14 7V21M11 5.5h1.2c1 0 1.8.6 1.8 1.5 0-.9.8-1.5 1.8-1.5H17M11 22.5h1.2c1 0 1.8-.6 1.8-1.5 0 .9.8 1.5 1.8 1.5H17"
#define CROSS_D "M14 3.5V10.5M14 17.5v7M3.5 14h7M17.5 14h7"
#define NO_D "M6.5 14a7.5 7.5 0 1 0 15 0a7.5 7.5 0 1 0-15 0zM8.7 19.3 19.3 8.7"

static const cur_part PARTS[] = {
    /* 0 ARROW */ {BODY_OUTLINED, 16, ARROW_D},
    /* 1 IBEAM */ {HALO, 38, IBEAM_D}, {INK, 15, IBEAM_D},
    /* 3 HRESIZE */ {BODY_OUTLINED, 16, "M3.5 14l5-5v3h11V9l5 5-5 5v-3h-11v3z"},
    /* 4 HAND */
    {BODY_OUTLINED, 16, "M10 15.5V5.8a1.75 1.75 0 0 1 3.5 0v6.5a1.7 1.7 0 0 1 3.4.2a1.7 1.7 0 0 1 3.3.6a1.6 1.6 0 0 1 3 1V19"
                        "c0 3.6-2.7 5.5-6 5.5h-2.6c-2.2 0-3.6-.8-4.8-2.4l-3.3-4.6a1.6 1.6 0 0 1 2.4-2.1z"},
    /* 5 MOVE */
    {BODY_OUTLINED, 16, "M14 3l4 4h-2.5v5.5H21V10l4 4-4 4v-2.5h-5.5V21H18l-4 4-4-4h2.5v-5.5H7V18l-4-4 4-4v2.5h5.5V7H10z"},
    /* 6 VRESIZE */ {BODY_OUTLINED, 16, "M14 3.5l5 5h-3v11h3l-5 5-5-5h3v-11H9z"},
    /* 7 NESW */
    {BODY_OUTLINED, 16, "M6.58 21.42 6.58 14.35 8.7 16.47 16.47 8.7 14.35 6.58 21.42 6.58 21.42 13.65 19.3 11.53 11.53 19.3 13.65 21.42z"},
    /* 8 NWSE */
    {BODY_OUTLINED, 16, "M6.58 6.58 13.65 6.58 11.53 8.7 19.3 16.47 21.42 14.35 21.42 21.42 14.35 21.42 16.47 19.3 8.7 11.53 6.58 13.65z"},
    /* 9 CROSSHAIR */
    {HALO, 36, CROSS_D}, {INK, 15, CROSS_D}, {BODY_FILL, 0, "M11.6 14a2.4 2.4 0 1 0 4.8 0a2.4 2.4 0 1 0-4.8 0z"},
    {ACCENT_FILL, 0, "M12.5 14a1.5 1.5 0 1 0 3 0a1.5 1.5 0 1 0-3 0z"},
    /* 13 NOT_ALLOWED */ {INK, 52, NO_D}, {HALO, 36, NO_D}, {ERR, 22, NO_D},
    /* 16 PROGRESS: the arrow; its spinner is generated */
    {BODY_OUTLINED, 14, "M3 3v14.5l3.5-3.3 2.3 5.2 2.4-1-2.3-5.1 4.8-.1z"},
};

static const cur_shape SHAPES[AUI_CURSOR_COUNT] = {
    {0, 1, 16, 12},  /* ARROW: the tip */
    {1, 2, 56, 56},  /* IBEAM */
    {3, 1, 56, 56},  /* HRESIZE */
    {4, 1, 47, 16},  /* HAND: the fingertip */
    {5, 1, 56, 56},  /* MOVE */
    {6, 1, 56, 56},  /* VRESIZE */
    {7, 1, 56, 56},  /* NESW */
    {8, 1, 56, 56},  /* NWSE */
    {9, 4, 56, 56},  /* CROSSHAIR */
    {13, 3, 56, 56}, /* NOT_ALLOWED */
    {16, 1, 12, 12}, /* PROGRESS: the arrow's tip */
    {0, 0, 56, 56},  /* WAIT: all generated */
};

int aui_cursor_size(float scale) {
    int s = (int)(28.0f * scale + 0.5f);
    return AUI_CLAMP(s, 32, 96);
}

/* an arc of the circle (cx, cy, r) from angle a0 over len radians, stroked; units to pixels by u */
static void arc_stroke(aui_cmd_list *cl, float u, float cx, float cy, float r, float a0, float len, float w, aui_color c) {
    aui_vec2 p[130];
    int n = (int)(aui_absf(len) * r * u / 1.2f) + 2, i; /* chords of about 1.2 pixels */
    if (n > 128) n = 128;
    for (i = 0; i <= n; i++) {
        float a = a0 + len * (float)i / (float)n;
        p[i].x = (cx + r * aui_cosf(a)) * u;
        p[i].y = (cy + r * aui_sinf(a)) * u;
    }
    aui_cmd_add_path(cl, p, (uint32_t)n + 1, w * u, c, AUI_PATH_STROKE);
}

/* the turning part: a ring (ink edge, light track) with clay arcs on it */
static void spinner(aui_cmd_list *cl, float u, float cx, float cy, float r, float w, float phase, int two, const aui_color *col) {
    float a = 2 * AUI_PI * phase;
    arc_stroke(cl, u, cx, cy, r, 0, 2 * AUI_PI, w + 1.4f, col[1]);
    arc_stroke(cl, u, cx, cy, r, 0, 2 * AUI_PI, w, col[0]);
    if (two) { /* WAIT: two arcs, opposite, breathing between about 54 and 97 degrees */
        float len = AUI_PI * (0.30f + 0.12f * aui_sinf(4 * AUI_PI * phase));
        arc_stroke(cl, u, cx, cy, r, a, len, w, col[2]);
        arc_stroke(cl, u, cx, cy, r, a + AUI_PI, len, w, col[2]);
    } else { /* PROGRESS: one 240-degree arc */
        arc_stroke(cl, u, cx, cy, r, a - 0.5f * AUI_PI, 4.0f * AUI_PI / 3.0f, w, col[2]);
    }
}

void aui_cursor_raster(int cursor, int size, int dark, float phase, int format, uint8_t *out, int *hx, int *hy) {
    static const aui_color LIGHT[4] = {AUI_HEX(0xfaf8f4), AUI_HEX(0x181715), AUI_HEX(0xa84c12), AUI_HEX(0xa3321f)};
    static const aui_color DARK[4] = {AUI_HEX(0xf4f1ea), AUI_HEX(0x0b0d0e), AUI_HEX(0xd68a50), AUI_HEX(0xe0806a)};
    const aui_color *col = dark ? DARK : LIGHT; /* body, ink, accent, red */
    const cur_shape *sh;
    aui_cmd_list cl;
    aui_target t;
    aui_irect all;
    float u;
    int i;
    if (!out || size <= 0 || size > 1024) return;
    memset(out, 0, (size_t)size * (size_t)size * 4);
    if (cursor < 0 || cursor >= AUI_CURSOR_COUNT) cursor = AUI_CURSOR_ARROW;
    sh = &SHAPES[cursor];
    u = (float)size / 28.0f;
    phase -= aui_floorf(phase);
    if (!(phase >= 0.0f && phase < 1.0f)) phase = 0;
    aui_cmd_init(&cl);
    for (i = sh->first; i < sh->first + sh->count; i++) {
        const cur_part *p = &PARTS[i];
        float w = (float)p->w10 * 0.1f * u;
        switch (p->role) {
        case BODY_OUTLINED:
            aui_svg_emit(&cl, p->d, 0, 0, u, 0, col[0], AUI_PATH_FILL);
            aui_svg_emit(&cl, p->d, 0, 0, u, w, col[1], AUI_PATH_STROKE);
            break;
        case HALO: aui_svg_emit(&cl, p->d, 0, 0, u, w, col[0], AUI_PATH_STROKE); break;
        case INK: aui_svg_emit(&cl, p->d, 0, 0, u, w, col[1], AUI_PATH_STROKE); break;
        case ERR: aui_svg_emit(&cl, p->d, 0, 0, u, w, col[3], AUI_PATH_STROKE); break;
        case BODY_FILL: aui_svg_emit(&cl, p->d, 0, 0, u, 0, col[0], AUI_PATH_FILL); break;
        default: aui_svg_emit(&cl, p->d, 0, 0, u, 0, col[2], AUI_PATH_FILL); break;
        }
    }
    if (cursor == AUI_CURSOR_PROGRESS) spinner(&cl, u, 19.5f, 19.5f, 4.4f, 2.6f, phase, 0, col);
    if (cursor == AUI_CURSOR_WAIT) spinner(&cl, u, 14, 14, 7.5f, 3.2f, phase, 1, col);
    t.pixels = out;
    t.w = t.h = size;
    t.stride = size * 4;
    t.format = format == AUI_PIX_RGBA8 ? AUI_PIX_RGBA8 : AUI_PIX_BGRA8;
    all.x = all.y = 0;
    all.w = all.h = size;
    /* on a cleared target, source-over leaves exactly the premultiplied colours */
    aui_raster(&t, &cl, NULL, all);
    aui_cmd_free(&cl);
    if (hx) *hx = AUI_CLAMP((int)((float)sh->hx4 * 0.25f * u), 0, size - 1);
    if (hy) *hy = AUI_CLAMP((int)((float)sh->hy4 * 0.25f * u), 0, size - 1);
}
