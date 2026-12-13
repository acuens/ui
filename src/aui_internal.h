/*
 * aui_internal.h - internal structures of Acuens UI and the platform interface.
 * Not installed; the unit tests include it to reach the internals.
 */
#ifndef AUI_INTERNAL_H
#define AUI_INTERNAL_H

#include "../include/acuens_ui.h"

#include <stdlib.h>
#include <string.h>

/* AUI_NO_SIMD: the pure C99 build (scalar kernels, Newton square root) */
#if (defined(__SSE2__) || defined(_M_X64)) && !defined(AUI_NO_SIMD)
#include <emmintrin.h>
#define AUI_HAVE_SSE2 1
#endif
#if defined(__aarch64__) && !defined(AUI_NO_SIMD)
#define AUI_HAVE_NEON 1
#endif

#if defined(__GNUC__) || defined(__clang__)
#define AUI_UNUSED __attribute__((unused))
#else
#define AUI_UNUSED
#endif

#define AUI_MIN(a, b) ((a) < (b) ? (a) : (b))
#define AUI_MAX(a, b) ((a) > (b) ? (a) : (b))
#define AUI_CLAMP(v, lo, hi) ((v) < (lo) ? (lo) : (v) > (hi) ? (hi) : (v))
#define AUI_PATH_MAX 512

/* ------------------------------------------------------------------ math without libm */

static inline float aui_sqrtf(float x) {
    if (!(x > 0.0f)) return 0.0f;
#if defined(AUI_HAVE_SSE2)
    return _mm_cvtss_f32(_mm_sqrt_ss(_mm_set_ss(x)));
#elif defined(AUI_HAVE_NEON) && (defined(__GNUC__) || defined(__clang__))
    float r;
    __asm__("fsqrt %s0, %s1" : "=w"(r) : "w"(x));
    return r;
#else
    {   /* Newton-Raphson from a bit-level estimate: exact to 1 ulp after 4 steps */
        union { float f; uint32_t u; } v;
        float r;
        int i;
        v.f = x;
        v.u = (v.u >> 1) + 0x1FC00000u;
        r = v.f;
        for (i = 0; i < 4; i++) r = 0.5f * (r + x / r);
        return r;
    }
#endif
}

static inline float aui_floorf(float x) {
    float t;
    if (!(x > -2.0e9f && x < 2.0e9f)) return x; /* huge, inf or NaN */
    t = (float)(int32_t)x;
    return t > x ? t - 1.0f : t;
}
static inline float aui_ceilf(float x) { return -aui_floorf(-x); }
static inline float aui_roundf(float x) { return aui_floorf(x + 0.5f); }
static inline float aui_absf(float x) { return x < 0.0f ? -x : x; }
static inline int aui_ifloor(float x) { return (int)aui_floorf(x); }
static inline int aui_iceil(float x) { return (int)aui_ceilf(x); }
static inline int aui_iround(float x) { return (int)aui_floorf(x + 0.5f); }

/* sin and cos of radians, |error| < 2e-6 on [-pi, pi]; reduced for any finite x */
float aui_sinf(float x);
float aui_cosf(float x);
float aui_atan2f(float y, float x); /* |error| < 1e-6; 0 for (0, 0) */
#define AUI_PI 3.14159265358979f

/* ------------------------------------------------------------------ pixels */

/* A packed pixel holds the four bytes of the target in memory order, little-endian, so
 * byte k is channel k of the format. Colours are converted once per command. */
uint32_t aui_pack(aui_color c, int format);         /* straight, format order */
uint32_t aui_pack_premul(aui_color c, int format);  /* premultiplied, format order */

static inline uint32_t aui_div255(uint32_t x) { return (x + 128u + ((x + 128u) >> 8)) >> 8; }

/* ------------------------------------------------------------------ coverage */

typedef struct aui_seg { float x0, y0, x1, y1; } aui_seg;

/* Analytic area-coverage rasterization of closed outlines (non-zero, clamped), in pixel
 * coordinates. Writes rows [y0, y0 + h) and columns [x0, x0 + w) of the coverage to out.
 * acc: w * h floats of scratch. Each output pixel depends only on the segments and on x0
 * (the left end of the accumulation), never on which rows or how many columns are asked
 * for. Segment coordinates must lie within +-1e7. */
void aui_cover_fill(const aui_seg *segs, int n, int x0, int y0, int w, int h, uint8_t *out, int out_stride, float *acc);

/* ------------------------------------------------------------------ rasterizer internals */

typedef struct aui_scratch {
    float *acc;  size_t acc_cap;   /* floats */
    uint8_t *m0; size_t m0_cap;    /* bytes */
    uint8_t *m1; size_t m1_cap;
    uint32_t *px; size_t px_cap;   /* pixels */
    aui_seg *segs; size_t seg_cap; /* segments */
} aui_scratch;
void aui_scratch_free(aui_scratch *s);
void *aui_grow(void *p, size_t *cap, size_t want, size_t elem);

/* bboxes: optional array of command bounds (physical, already clipped), one per command */
void aui_raster_ex(const aui_target *t, const aui_cmd_list *cl, const aui_atlas_view *atlas, aui_irect clip,
                   const aui_irect *bboxes, aui_scratch *s);

/* span kernels, exposed for the SIMD-versus-scalar tests */
typedef struct aui_rrect_params {
    float cx, cy, hw, hh;  /* centre and half size */
    float r[4];            /* tl tr br bl */
    float sw;              /* stroke width, 0: none */
} aui_rrect_params;

typedef struct aui_kernels {
    void (*fill)(uint32_t *dst, int n, uint32_t c);
    void (*blend)(uint32_t *dst, int n, uint32_t cp);
    void (*blend_mask)(uint32_t *dst, const uint8_t *m, int n, uint32_t cp);
    void (*blend_mask2)(uint32_t *dst, const uint8_t *mf, const uint8_t *ms, int n, uint32_t fp, uint32_t sp);
    void (*blend_src)(uint32_t *dst, const uint32_t *src, const uint8_t *m, int n);
    void (*rrect_row)(uint8_t *fill, uint8_t *stroke, int x0, int n, float py, const aui_rrect_params *p);
    void (*bilinear_row)(uint32_t *out, const uint8_t *img, int stride, int iw, int ih, int64_t u, int64_t du,
                         int64_t v, int n, int swap_rb);
} aui_kernels;
const aui_kernels *aui_kernels_for(int level); /* NULL if the level is not built in */

/* ------------------------------------------------------------------ fonts */

typedef struct aui_mapped { const uint8_t *data; size_t size; void *h0, *h1; } aui_mapped;

typedef struct aui_font {
    const uint8_t *data;
    uint32_t size;
    uint32_t base;                          /* table directory of the face */
    uint32_t glyf, glyf_len, loca, loca_len, hmtx, hmtx_len;
    uint32_t cmap, cmap_len;                /* chosen subtable */
    int cmap_fmt, loca_long;
    int nglyphs, nhmetrics, upem;
    int ascender, descender, line_gap;      /* font units, descender negative */
    int digit_adv;                          /* widest advance of 0-9 */
    /* colour glyphs (0 without valid COLR and CPAL tables): COLR version 0, or the version 0
     * records every version 1 table starts with; palette 0 of CPAL */
    uint32_t colr, colr_len, cpal, cpal_len;
    uint32_t colr_bases, colr_layers;       /* record arrays, from the start of COLR */
    uint32_t cpal_colors;                   /* palette 0's first colour, from the start of CPAL */
    uint16_t colr_nbases, colr_nlayers, cpal_entries;
    aui_mapped map;                         /* file mapping, if any */
    aui_font_info info;
} aui_font;

/* parse a face of a .ttf / .ttc; returns 0 or a negative error */
int aui_ttf_open(aui_font *f, const uint8_t *data, size_t size, int face, const char *family);
int aui_ttf_faces(const uint8_t *data, size_t size);
int aui_ttf_family(const uint8_t *data, size_t size, int face, char *out, int cap);
uint32_t aui_ttf_glyph(const aui_font *f, uint32_t cp); /* 0: missing */
int aui_ttf_advance(const aui_font *f, uint32_t gid);   /* font units */

#define AUI_COLR_LAYERS 128 /* layers drawn of one colour glyph (Segoe UI Emoji has up to 120) */
typedef struct aui_colr_layer {
    uint32_t gid;
    aui_color color;
    int use_fg; /* 1 when paletteIndex == 0xFFFF: the text's colour */
} aui_colr_layer;
/* Binary-searches COLR's base glyph records for gid. Writes up to max layers into out (NULL:
 * none, only counts) and returns the layer count, at most max: 0 if gid has no COLR version 0
 * entry, the font has no valid COLR / CPAL, or the entry is broken (a layer out of the table,
 * a layer glyph >= the glyph count, a palette index out of the palette). */
int aui_ttf_colr_layers(const aui_font *f, uint32_t gid, aui_colr_layer *out, int max);

typedef struct aui_glyph_bitmap {
    int w, h;          /* 0 for blank glyphs */
    int left, top;     /* bitmap origin relative to the pen on the baseline (y down) */
    uint8_t *a8;       /* w * h */
} aui_glyph_bitmap;
/* Outline of a glyph as line segments in pixels (y down, pen at 0,0 + dx), curves flattened
 * to < 0.1 px. Returns the segment count, or < 0 on a malformed glyph. *segs is grown. */
int aui_ttf_outline(const aui_font *f, uint32_t gid, float scale, float dx, aui_seg **segs, size_t *cap);
/* Rasterizes into bm (a8 allocated with malloc, at most 512 x 512). Returns 0 or < 0. */
int aui_ttf_raster(const aui_font *f, uint32_t gid, float px, float dx, aui_glyph_bitmap *bm, aui_scratch *s);

/* glyph atlas: A8, 1024 x 1024 growing to 2048 x 2048 (4 MiB), bands of 128 rows evicted
 * least recently used; never a band in use by the current frame */
#define AUI_ATLAS_MIN 1024
#define AUI_ATLAS_MAX 2048
#define AUI_BAND_H 128
#define AUI_ATLAS_BANDS (AUI_ATLAS_MAX / AUI_BAND_H)
#define AUI_GLYPH_SLOTS 8192
#define AUI_SHELVES 24

typedef struct aui_glyph_entry {
    uint64_t key;               /* 0: empty */
    uint16_t u, v, w, h;
    int16_t left, top;
    uint8_t band;
    uint8_t path;               /* too big for the atlas: drawn as a PATH */
    uint16_t pad;
    uint32_t gen;
} aui_glyph_entry;

typedef struct aui_shelf { uint16_t y, h, x; } aui_shelf;
typedef struct aui_band {
    aui_shelf shelf[AUI_SHELVES];
    int nshelf;
    int ycur;                   /* next free row inside the band */
    uint32_t last_use, gen;
    uint32_t glyphs;
    uint32_t used_px;
} aui_band;

typedef struct aui_atlas_t {
    uint8_t *px;
    int size;                   /* square */
    aui_band band[AUI_ATLAS_BANDS];
    aui_glyph_entry *slots;     /* AUI_GLYPH_SLOTS */
    uint32_t nslots_used;
    uint32_t gen_counter;
    uint32_t frame;
    uint32_t evictions;
    uint64_t hits, misses;
} aui_atlas_t;

int aui_atlas_init(aui_atlas_t *a);
void aui_atlas_free(aui_atlas_t *a);
/* finds or rasterizes the glyph; returns NULL when it cannot be placed this frame */
const aui_glyph_entry *aui_atlas_get(aui_atlas_t *a, const aui_font *f, int font_id, uint32_t gid, float px, int phase,
                                     aui_scratch *s);
size_t aui_atlas_used(const aui_atlas_t *a);
uint32_t aui_atlas_count(const aui_atlas_t *a);

#define AUI_CP_CACHE 1024
typedef struct aui_cp_entry { uint32_t cp; uint16_t font; uint16_t gid; } aui_cp_entry;

typedef struct aui_fonts {
    aui_font font[2][AUI_FONT_STACK];
    int count[2];
    aui_cp_entry cp_cache[2][AUI_CP_CACHE];
    aui_atlas_t atlas;
} aui_fonts;

/* style's font index and glyph for cp (fallback chain, cached); font -1: none at all. A
 * character shown as an emoji by default (U+1F300.., U+2705 ...) comes from a colour font
 * first, when one has colour layers for it. */
void aui_fonts_lookup(aui_fonts *fs, int style, uint32_t cp, int *font, uint32_t *gid);
/* the same for cp followed by a variation selector, not cached: emoji 1 (U+FE0F), a font
 * with colour layers for cp first; 0 (U+FE0E), the first font that has cp */
void aui_fonts_find(aui_fonts *fs, int style, uint32_t cp, int emoji, int *font, uint32_t *gid);
void aui_fonts_free(aui_fonts *fs);

/* ------------------------------------------------------------------ platform interface */

int aui_plat_map(const char *path, aui_mapped *m);
void aui_plat_unmap(aui_mapped *m);
/* existing font files for a style, best first (LXGW WenKai, then the system's fallbacks) */
int aui_plat_font_candidates(int style, char (*paths)[AUI_PATH_MAX], int max);

/* ------------------------------------------------------------------ context */

#define AUI_CLIP_STACK 32
#define AUI_KEYQ 64
#define AUI_TEXTQ 512
#define AUI_MAX_DIRTY 32
#define AUI_MAX_FOCUS 64
#define AUI_MENU_MAX 24
#define AUI_DROP_MAX 16
#define AUI_DRAG_MAX 8                   /* title bar rectangles a frame */
#define AUI_EXCL_MAX 64                  /* excluded widgets a frame */

typedef struct aui_keyev { uint8_t type; uint8_t key; uint8_t mods; uint8_t used; uint16_t off, len; } aui_keyev;
enum { AUI_KEV_KEY = 1, AUI_KEV_TEXT = 2 };

struct aui_ctx {
    aui_cmd_list cl;
    aui_damage *damage;
    aui_scratch scratch;
    aui_fonts fonts;
    aui_theme theme;

    int fb_w, fb_h;
    float scale;
    double time, last_time;
    aui_irect clip_stack[AUI_CLIP_STACK];
    int nclip;
    aui_irect *bboxes;
    size_t bbox_cap;
    struct aui_atom *atoms;              /* multi-line text: one per character */
    size_t atom_cap;

    /* input, physical pixels */
    float mx, my, pmx, pmy;
    int mouse_inside;
    uint8_t down[3], pressed[3], released[3];
    int clicks;                          /* 2 on a double click */
    double last_click_time;
    float last_click_x, last_click_y;
    float wheel_x, wheel_y;
    aui_keyev kq[AUI_KEYQ];
    int nkq;
    char tq[AUI_TEXTQ];
    int ntq;
    char ime[128];
    int ime_cursor;
    int focused_window;
    int key_down[AUI_KEY_COUNT];
    int mods;

    /* widgets */
    aui_id hot, active, focus, last_focus;
    aui_id focus_order[AUI_MAX_FOCUS];
    int nfocus;
    aui_id prev_focus_order[AUI_MAX_FOCUS];
    int nprev_focus;
    int focus_visible;
    int tab_dir;                         /* 1 / -1: move focus this frame */
    int cursor;
    int ime_want;
    aui_irect ime_caret;
    int blocked;                         /* an overlay takes the input */

    /* popup menu, drawn by the UI */
    aui_menu_item menu[AUI_MENU_MAX];
    char menu_text[AUI_MENU_MAX][96];    /* label before the tab */
    char menu_key[AUI_MENU_MAX][32];     /* shortcut hint after it */
    int menu_n, menu_open, menu_request;
    int menu_hover;                      /* highlighted item, -1: none */
    int menu_press;                      /* item under the left button's press, -1: none */
    float menu_x, menu_y;                /* physical: where it was asked for */
    aui_rect menu_box;                   /* logical: where it is drawn */
    int menu_result, menu_pending;

    /* tooltip: one target at a time, (rectangle, text) hashed into tip_id */
    uint32_t tip_id;                     /* target the pointer rests on, 0: none */
    uint32_t tip_mute;                   /* rectangle hash a press muted until the pointer leaves it */
    int tip_mute_next;                   /* a press this frame: mute the target under it */
    int tip_hit;                         /* this frame, the pointer was on a tooltip target */
    int tip_visible;
    double tip_since, tip_delay;         /* hover start (frame time) and the delay for this target */
    double tip_last_shown;               /* last time a tooltip was on screen */
    aui_rect tip_rect;                   /* logical: the target */
    aui_rect tip_box;                    /* logical: the card, where it was drawn last */
    char tip_text[128], tip_key[32];     /* text before the tab, shortcut hint after it */

    /* window frame: drawn by the UI unless decorated; hit regions in physical pixels, built
     * during a frame and committed by aui_end for the shell's hit tests between frames */
    int decorated, maximized, win_action;
    aui_rect drag_build[AUI_DRAG_MAX], excl_build[AUI_EXCL_MAX];
    int ndrag_build, nexcl_build;
    aui_rect hit_drag[AUI_DRAG_MAX], hit_excl[AUI_EXCL_MAX];
    int nhit_drag, nhit_excl;

    /* drops */
    char *drop[AUI_DROP_MAX];
    int ndrop;

    /* clipboard: the platform's, or a private one (tests, headless) */
    void *plat;
    void (*clip_set)(void *plat, const char *utf8);
    char *(*clip_get)(void *plat); /* malloc'd UTF-8 or NULL */
    char *clip_local;

    /* clip emission */
    aui_irect clip_cur;
    int clip_emitted;
    double edit_time;                    /* caret blink phase */

    /* frame pacing */
    double want_frame;                   /* absolute time of a wanted frame, < 0: none */
    int quit;
    int debug_dirty;
    aui_irect debug_prev[AUI_MAX_DIRTY];
    int ndebug_prev;
    aui_stats stats;
    double build_t0;
    uint32_t frame_no;
};

/* SVG path data flattened into one PATH command of cl: path units times scale, plus (ox, oy),
 * physical; flags AUI_PATH_FILL / AUI_PATH_STROKE (0: stroke) */
void aui_svg_emit(aui_cmd_list *cl, const char *d, float ox, float oy, float scale, float stroke_w, aui_color color,
                  uint32_t flags);
/* the animated cursors: one turn in AUI_CURSOR_PERIOD seconds, AUI_CURSOR_FRAMES frames, so
 * 60 frames a second; the frame for a time since the animation began, in [0, FRAMES) */
#define AUI_CURSOR_PERIOD 0.80
int aui_cursor_anim_frame(double elapsed);
const char *aui_icon_svg(int icon); /* the built-in icon's parts, "" for the window controls */
void aui_icon_draw(aui_ctx *ctx, int icon, aui_rect r, aui_color c, float sw);

/* the window action asked for by the last frame (AUI_WIN_*), cleared; for the platform shells */
int aui_ctx_take_window_action(aui_ctx *ctx);
uint32_t aui_hash(const void *p, size_t n, uint32_t seed);
int aui_damage_compute_ex(aui_damage *d, const aui_cmd_list *cl, int w, int h, aui_irect *out, int max_out,
                          aui_irect *bboxes);

/* X11 wire encoding (aui_plat_x11.c), exposed for the tests */
typedef struct aui_x11_cookie { uint8_t data[64]; int len; } aui_x11_cookie;
typedef struct aui_x11_event {
    int type, detail;
    int x, y, width, height, count;
    int root_x, root_y;                  /* pointer events: position on the root window */
    uint32_t state, window, time, atom, format, data[5];
    uint32_t requestor, selection, target, property;
} aui_x11_event;
int aui_x11_parse_display(const char *display, char *path, size_t cap, int *disp, int *screen);
int aui_x11_find_cookie(const uint8_t *xauth, size_t n, const char *host, int disp, aui_x11_cookie *out);
int aui_x11_encode_setup(uint8_t *out, size_t cap, const aui_x11_cookie *ck);
int aui_x11_encode_put_image(uint8_t *out, size_t cap, uint32_t drawable, uint32_t gc, int w, int h, int x, int y, int depth);
int aui_x11_rows_per_request(uint32_t max_request_units, int width);
int aui_x11_decode_event(const uint8_t *ev, aui_x11_event *e); /* ev: 32 bytes */
uint32_t aui_x11_keysym_text(uint32_t keysym, int mods);
int aui_x11_keysym_key(uint32_t keysym);

/* text editing primitives of aui_input, exposed for the tests */
int aui_utf8_prev(const char *s, int pos);
int aui_utf8_next(const char *s, int len, int pos);
int aui_edit_insert(aui_input_state *st, const char *text, int n); /* replaces the selection */
int aui_edit_delete(aui_input_state *st, int dir);                 /* -1 backspace, 1 delete */
void aui_edit_move(aui_input_state *st, int to, int select);

#endif /* AUI_INTERNAL_H */
