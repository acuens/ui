/*
 * acuens_ui.h - Acuens UI 1.0, a pure C99 vector micro UI.
 *
 * One public header, aui_ prefix, no platform headers. Every frame the UI and its
 * widgets produce a flat display list of five frozen primitives (CLIP, RECT, PATH,
 * GLYPH, IMAGE); a CPU rasterizer (scalar reference, SSE2, AVX2 or NEON) turns the
 * changed parts of it into pixels. Fonts are the system's own .ttf / .ttc files,
 * parsed and rasterized here.
 *
 * Coordinates: widget and drawing calls take logical units (1 = one pixel at 100 %
 * scale); the context multiplies them by the scale of the window. Display list
 * commands, targets and dirty rectangles are in physical pixels.
 *
 * MIT License. See LICENSE.
 */
#ifndef ACUENS_UI_H
#define ACUENS_UI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AUI_VERSION "1.0.0"

/* ------------------------------------------------------------------ basic types */

typedef uint32_t aui_color; /* 0xRRGGBBAA, straight alpha */
#define AUI_HEX(rgb) ((((aui_color)(rgb)) << 8) | 0xFFu)
#define AUI_RGBA(r, g, b, a) \
    ((((aui_color)(r) & 0xFFu) << 24) | (((aui_color)(g) & 0xFFu) << 16) | (((aui_color)(b) & 0xFFu) << 8) | ((aui_color)(a) & 0xFFu))
#define AUI_ALPHA(c, a) (((c) & 0xFFFFFF00u) | ((aui_color)(a) & 0xFFu))

typedef struct aui_vec2 { float x, y; } aui_vec2;
typedef struct aui_rect { float x, y, w, h; } aui_rect;
typedef struct aui_irect { int32_t x, y, w, h; } aui_irect;

/* ------------------------------------------------------------------ display list */

typedef enum aui_cmd_type {
    AUI_CMD_CLIP = 1,  /* clip rectangle for the commands that follow */
    AUI_CMD_RECT = 2,  /* rounded rectangle: SDF anti-aliased fill and stroke */
    AUI_CMD_PATH = 3,  /* anti-aliased polyline / polygon, filled and/or stroked */
    AUI_CMD_GLYPH = 4, /* rectangle of the A8 glyph atlas, tinted */
    AUI_CMD_IMAGE = 5  /* RGBA8 image block: scaled, cropped, rounded, tinted */
} aui_cmd_type;

enum { AUI_PATH_CLOSED = 1, AUI_PATH_FILL = 2, AUI_PATH_STROKE = 4 };
/* A point whose x is AUI_PATH_MOVE starts a new subpath (holes of a filled outline). */
#define AUI_PATH_MOVE 3.0e38f
enum { AUI_FILTER_NEAREST = 0, AUI_FILTER_BILINEAR = 1 };
enum { AUI_IMAGE_REPEAT = 1 }; /* source coordinates wrap around the image */

typedef struct aui_cmd_rect {
    float x, y, w, h;
    float r[4];         /* corner radii: top-left, top-right, bottom-right, bottom-left */
    aui_color fill;     /* alpha 0: no fill */
    aui_color stroke;   /* alpha 0 or stroke_w 0: no stroke */
    float stroke_w;     /* inside the rectangle */
} aui_cmd_rect;

typedef struct aui_cmd_path {
    uint32_t pts_off, pts_len; /* slice of the list's point pool */
    float width;               /* stroke width */
    aui_color color;
    uint32_t flags;            /* AUI_PATH_* */
} aui_cmd_path;

typedef struct aui_cmd_glyph {
    int32_t x, y;           /* top-left of the destination, pixels */
    uint16_t u, v, w, h;    /* source rectangle in the atlas, pixels */
    aui_color color;
    uint32_t gen;           /* atlas content version of that rectangle */
} aui_cmd_glyph;

typedef struct aui_cmd_image {
    float x, y, w, h;           /* destination */
    float sx, sy, sw, sh;       /* source rectangle, image pixels */
    const uint8_t *pixels;      /* RGBA8, straight alpha */
    int32_t img_w, img_h;
    int32_t stride;             /* bytes per row */
    uint32_t gen;               /* content version: change it when the pixels change */
    float radius;               /* corner radius of the destination */
    aui_color tint;             /* multiplies every pixel; 0xFFFFFFFF leaves it */
    uint8_t filter;             /* AUI_FILTER_* */
    uint8_t flags;              /* AUI_IMAGE_* */
    uint16_t reserved;          /* 0 */
    uint32_t reserved2;         /* 0; no padding byte anywhere: the dirty tracker hashes the bytes */
} aui_cmd_image;

typedef struct aui_cmd {
    uint32_t type; /* aui_cmd_type */
    union {
        aui_irect clip;
        aui_cmd_rect rect;
        aui_cmd_path path;
        aui_cmd_glyph glyph;
        aui_cmd_image image;
    } u;
} aui_cmd;

typedef struct aui_cmd_list {
    aui_cmd *cmds;
    uint32_t count, cap;
    aui_vec2 *pts;      /* point pool of the PATH commands */
    uint32_t npts, pts_cap;
    uint32_t dropped;   /* commands refused at the hard limits */
} aui_cmd_list;

void aui_cmd_init(aui_cmd_list *cl);
void aui_cmd_free(aui_cmd_list *cl);
void aui_cmd_reset(aui_cmd_list *cl);
void aui_cmd_add_clip(aui_cmd_list *cl, aui_irect clip);
void aui_cmd_add_rect(aui_cmd_list *cl, const aui_cmd_rect *r);
void aui_cmd_add_path(aui_cmd_list *cl, const aui_vec2 *pts, uint32_t n, float width, aui_color color, uint32_t flags);
void aui_cmd_add_glyph(aui_cmd_list *cl, const aui_cmd_glyph *g);
void aui_cmd_add_image(aui_cmd_list *cl, const aui_cmd_image *im);

/* ------------------------------------------------------------------ rasterizer */

typedef enum aui_pixfmt { AUI_PIX_BGRA8 = 0, AUI_PIX_RGBA8 = 1 } aui_pixfmt;

typedef struct aui_target {
    uint8_t *pixels; /* opaque frame: alpha is always 255 */
    int32_t w, h;
    int32_t stride;  /* bytes per row */
    int32_t format;  /* aui_pixfmt */
} aui_target;

typedef struct aui_atlas_view { /* the glyph atlas the GLYPH commands sample */
    const uint8_t *a8;
    int32_t w, h, stride;
} aui_atlas_view;

/* Draws every command of cl that touches clip into t; pixels outside clip are not written. */
void aui_raster(const aui_target *t, const aui_cmd_list *cl, const aui_atlas_view *atlas, aui_irect clip);

enum { AUI_SIMD_SCALAR = 0, AUI_SIMD_SSE2 = 1, AUI_SIMD_AVX2 = 2, AUI_SIMD_NEON = 3 };
int aui_simd_best(void);         /* best level this CPU and build support */
int aui_simd_level(void);        /* level in use */
int aui_simd_set(int level);     /* forces a level (capped at the best); returns the level set */
const char *aui_simd_name(int level);

/* ------------------------------------------------------------------ dirty tracking */

typedef struct aui_damage aui_damage;
aui_damage *aui_damage_create(void);
void aui_damage_destroy(aui_damage *d);
/* Compares the tile hashes of cl with those of the previous call and returns the number of
 * dirty rectangles written to out (0: the frame is unchanged, nothing to draw or present). */
int aui_damage_compute(aui_damage *d, const aui_cmd_list *cl, int w, int h, aui_irect *out, int max_out);
void aui_damage_invalidate(aui_damage *d, aui_irect r); /* forces r dirty in the next compute */
void aui_damage_reset(aui_damage *d);                   /* next compute: everything dirty */
uint64_t aui_damage_frame_hash(const aui_damage *d);    /* hash of the last computed frame */

/* ------------------------------------------------------------------ context */

typedef struct aui_ctx aui_ctx;

aui_ctx *aui_create(void);
void aui_destroy(aui_ctx *ctx);

/* ------------------------------------------------------------------ fonts */

enum { AUI_FONT_UI = 0, AUI_FONT_MONO = 1 };
/* fonts per style: the first one and up to four fallbacks. aui_font_autodetect keeps the last
 * one for a colour emoji font (COLR / CPAL), so that text fonts cannot crowd it out. */
#define AUI_FONT_STACK 5

typedef struct aui_font_info {
    char path[512];
    char family[128];
    int face;          /* index in a .ttc, 0 in a .ttf */
    int glyphs;
    int units_per_em;
} aui_font_info;

/* Adds a .ttf or .ttc to a style's fallback stack. face: index in a collection, or -1 to
 * pick the face whose family name is family (NULL: the first face). Returns 0 on success. */
int aui_font_add(aui_ctx *ctx, int style, const char *path, int face, const char *family);
/* Same from memory; data must outlive the context. */
int aui_font_add_memory(aui_ctx *ctx, int style, const uint8_t *data, size_t size, int face, const char *name);
/* Finds the system's fonts (LXGW WenKai first) for the styles that have none. Returns the
 * number of fonts loaded. */
int aui_font_autodetect(aui_ctx *ctx);
int aui_font_count(aui_ctx *ctx, int style);
const aui_font_info *aui_font_get(aui_ctx *ctx, int style, int index);

/* ------------------------------------------------------------------ theme */

typedef struct aui_theme {
    int dark;
    aui_color canvas, page, ink, ink2, muted, line, line_soft, hover, tag, accent, green, red;
} aui_theme;

const aui_theme *aui_theme_get(aui_ctx *ctx);
void aui_theme_set_dark(aui_ctx *ctx, int dark);

/* ------------------------------------------------------------------ input */

enum aui_key {
    AUI_KEY_NONE = 0,
    AUI_KEY_LEFT, AUI_KEY_RIGHT, AUI_KEY_UP, AUI_KEY_DOWN,
    AUI_KEY_HOME, AUI_KEY_END, AUI_KEY_PAGEUP, AUI_KEY_PAGEDOWN,
    AUI_KEY_BACKSPACE, AUI_KEY_DELETE, AUI_KEY_ENTER, AUI_KEY_ESCAPE, AUI_KEY_TAB, AUI_KEY_SPACE,
    AUI_KEY_PLUS, AUI_KEY_MINUS,
    AUI_KEY_F1, AUI_KEY_F2, AUI_KEY_F3, AUI_KEY_F4, AUI_KEY_F5, AUI_KEY_F6,
    AUI_KEY_F7, AUI_KEY_F8, AUI_KEY_F9, AUI_KEY_F10, AUI_KEY_F11, AUI_KEY_F12,
    AUI_KEY_0, AUI_KEY_1, AUI_KEY_2, AUI_KEY_3, AUI_KEY_4, AUI_KEY_5, AUI_KEY_6, AUI_KEY_7, AUI_KEY_8, AUI_KEY_9,
    AUI_KEY_A, AUI_KEY_B, AUI_KEY_C, AUI_KEY_D, AUI_KEY_E, AUI_KEY_F, AUI_KEY_G, AUI_KEY_H, AUI_KEY_I,
    AUI_KEY_J, AUI_KEY_K, AUI_KEY_L, AUI_KEY_M, AUI_KEY_N, AUI_KEY_O, AUI_KEY_P, AUI_KEY_Q, AUI_KEY_R,
    AUI_KEY_S, AUI_KEY_T, AUI_KEY_U, AUI_KEY_V, AUI_KEY_W, AUI_KEY_X, AUI_KEY_Y, AUI_KEY_Z,
    AUI_KEY_COUNT
};
/* AUI_MOD_CTRL is the shortcut modifier: Ctrl on Windows and Linux, Command on macOS. */
enum { AUI_MOD_SHIFT = 1, AUI_MOD_CTRL = 2, AUI_MOD_ALT = 4, AUI_MOD_SUPER = 8 };
enum { AUI_MOUSE_LEFT = 0, AUI_MOUSE_RIGHT = 1, AUI_MOUSE_MIDDLE = 2 };
/* The pointer shapes: vector drawings of the UI's own, made into the platform's hardware
 * cursors (aui_app.system_cursors 1: the system's). PROGRESS and WAIT are animated. */
enum {
    AUI_CURSOR_ARROW = 0, AUI_CURSOR_IBEAM, AUI_CURSOR_HRESIZE, AUI_CURSOR_HAND, AUI_CURSOR_MOVE,
    AUI_CURSOR_VRESIZE, AUI_CURSOR_NESW, AUI_CURSOR_NWSE, /* the window's edges and corners */
    AUI_CURSOR_CROSSHAIR, AUI_CURSOR_NOT_ALLOWED,
    AUI_CURSOR_PROGRESS, /* animated: an arrow and a turning clay comet */
    AUI_CURSOR_WAIT,     /* animated: a turning clay comet on a dark badge */
    AUI_CURSOR_COUNT
};
#define AUI_CURSOR_FRAMES 48 /* animation frames of PROGRESS and WAIT: 0.8 s a turn, 60 a second */

/* Fed by the platform shells (and by tests) between frames. Positions in physical pixels. */
void aui_in_mouse_move(aui_ctx *ctx, float x, float y);
void aui_in_mouse_button(aui_ctx *ctx, int button, int down);
void aui_in_mouse_leave(aui_ctx *ctx);
void aui_in_wheel(aui_ctx *ctx, float dx, float dy);   /* notches; positive dy scrolls up */
void aui_in_key(aui_ctx *ctx, int key, int down, int mods);
void aui_in_text(aui_ctx *ctx, const char *utf8);      /* committed text */
void aui_in_ime(aui_ctx *ctx, const char *utf8, int cursor); /* composition; "" ends it; cursor in bytes */
void aui_in_focus(aui_ctx *ctx, int focused);          /* losing the focus closes a popup menu */
void aui_in_drop(aui_ctx *ctx, const char *const *paths, int count);

aui_vec2 aui_mouse(aui_ctx *ctx);                      /* logical */
int aui_mouse_in(aui_ctx *ctx, aui_rect r);
int aui_key_pressed(aui_ctx *ctx, int key, int mods);  /* pressed this frame with exactly mods; consumes it */
int aui_dropped(aui_ctx *ctx, const char *const **paths); /* files dropped since the last frame */

/* ------------------------------------------------------------------ frame */

/* fb_w, fb_h: physical size; scale: physical pixels per logical unit; time: seconds. */
void aui_begin(aui_ctx *ctx, int fb_w, int fb_h, float scale, double time);
void aui_end(aui_ctx *ctx);
const aui_cmd_list *aui_cmds(aui_ctx *ctx);
aui_atlas_view aui_atlas(aui_ctx *ctx);
/* Rasterizes the regions of the frame that changed since the last render into t, which must
 * keep the previous frame's pixels. Returns the dirty rectangles written to out (0: none). */
int aui_render(aui_ctx *ctx, const aui_target *t, aui_irect *out, int max_out);
void aui_invalidate(aui_ctx *ctx, aui_rect r);        /* logical; redrawn next render */
void aui_invalidate_all(aui_ctx *ctx);
void aui_request_frame(aui_ctx *ctx, double delay);   /* ask for another frame after delay seconds */
double aui_next_frame(aui_ctx *ctx);                  /* seconds until a wanted frame, < 0: none */
float aui_scale(aui_ctx *ctx);
aui_vec2 aui_size(aui_ctx *ctx);                      /* logical size of the frame */
void aui_set_debug_dirty(aui_ctx *ctx, int on);       /* red frames around redrawn regions */
int aui_cursor(aui_ctx *ctx);                         /* AUI_CURSOR_* wanted by the frame */
void aui_set_cursor(aui_ctx *ctx, int cursor);        /* a widget or the application asks for one this frame */
/* Rasterizes one cursor frame (phase in [0, 1) for PROGRESS and WAIT), soft shadow included,
 * into size x size premultiplied pixels (AUI_PIX_BGRA8 or AUI_PIX_RGBA8, cleared first) and
 * gives its hotspot in pixels. The drawing is on a 32-unit canvas: size = 32 x the scale
 * (32 at least) matches the UI. */
void aui_cursor_raster(int cursor, int size, int dark, float phase, int format, uint8_t *out, int *hx, int *hy);
int aui_cursor_size(float scale);                     /* clamp(round(32 x scale), 32, 96) */
int aui_ime_rect(aui_ctx *ctx, aui_irect *caret);     /* 1: a text field wants IME at caret (physical) */
int aui_quit_requested(aui_ctx *ctx);
void aui_quit(aui_ctx *ctx);

typedef struct aui_stats {
    uint32_t cmds, glyph_cmds, path_pts, dropped;
    uint32_t dirty_rects;
    uint64_t dirty_px;
    double build_ms, raster_ms;
    uint32_t atlas_w, atlas_h, atlas_glyphs, atlas_evictions;
    size_t atlas_bytes, atlas_used;                   /* allocated / occupied by glyphs */
    uint64_t glyph_hits, glyph_misses;
    uint32_t frames;
} aui_stats;
void aui_get_stats(aui_ctx *ctx, aui_stats *s);

/* ------------------------------------------------------------------ drawing (logical units) */

enum {
    AUI_TEXT_LEFT = 0, AUI_TEXT_CENTER = 1, AUI_TEXT_RIGHT = 2,
    AUI_TEXT_MONO = 4,      /* monospace style: code, PID, paths, hashes, technical readouts */
    AUI_TEXT_TNUM = 8,      /* tabular digits: every digit takes the widest digit's advance */
    AUI_TEXT_ELLIPSIS = 16, /* cut with ... when wider than the box */
    AUI_TEXT_RICH = 32      /* aui_text_wrap: inline **strong**, ==highlight==, `code` spans */
};

void aui_push_clip(aui_ctx *ctx, aui_rect r);
void aui_pop_clip(aui_ctx *ctx);
void aui_draw_rect(aui_ctx *ctx, aui_rect r, float radius, aui_color fill, aui_color stroke, float stroke_w);
void aui_draw_rect4(aui_ctx *ctx, aui_rect r, const float radii[4], aui_color fill, aui_color stroke, float stroke_w);
void aui_draw_line(aui_ctx *ctx, float x0, float y0, float x1, float y1, float width, aui_color c);
void aui_draw_path(aui_ctx *ctx, const aui_vec2 *pts, int n, float width, aui_color c, uint32_t flags);
/* Draws SVG path data d, authored on a (0, 0)-(viewbox, viewbox) square, fitted and centred
 * in r: M L H V C S Q T A Z, absolute and relative, compact forms included; curves flattened
 * to < 0.1 pixel into one PATH command. flags: AUI_PATH_FILL and / or AUI_PATH_STROKE (0:
 * stroke); stroke_w logical. Malformed data ends the path where it breaks; at most 4096
 * points. */
void aui_svg_path(aui_ctx *ctx, const char *d, float viewbox, aui_rect r, aui_color color, float stroke_w, uint32_t flags);

typedef struct aui_image {
    const uint8_t *pixels; /* RGBA8, straight alpha */
    int32_t w, h, stride;
    uint32_t gen;          /* content version */
} aui_image;
void aui_draw_image(aui_ctx *ctx, aui_rect dst, aui_rect src, const aui_image *img, int filter, float radius,
                    aui_color tint, int flags);
/* Box-filtered mip levels (level 0 is src itself, not copied). Returns the number of levels;
 * free with aui_image_mips_free. */
int aui_image_mips(const aui_image *src, aui_image *levels, int max_levels);
void aui_image_mips_free(aui_image *levels, int n);

/* Text: y is the top of the line box; returns the advance. size in logical units. */
float aui_text(aui_ctx *ctx, float x, float y, const char *s, int len, float size, aui_color c, int flags);
float aui_text_width(aui_ctx *ctx, const char *s, int len, float size, int flags);
float aui_line_height(aui_ctx *ctx, float size, int flags);
void aui_text_box(aui_ctx *ctx, aui_rect r, const char *s, float size, aui_color c, int flags);

/* Multi-line text. Lines break at '\n' ("\r\n") and, within max_w, between CJK characters and
 * emoji and after spaces; Latin words (letters, digits, _ . ') stay whole unless one alone is
 * wider than max_w. Closing punctuation never starts a line and opening punctuation never ends
 * one. Spaces at a wrapped line's start are dropped, those after '\n' kept. With AUI_TEXT_RICH:
 * **strong** (optical bold), ==highlight== (a capsule behind the text), `code` (monospace at
 * 0.9 x size in a capsule); \* \= \` \\ give the character itself and an unclosed marker is
 * plain text. Emoji in a colour font (COLR / CPAL) are drawn in their colours; variation
 * selectors and joiners take no room. */
typedef struct aui_text_metrics {
    float w, h; /* widest line and total height, logical */
    int lines;  /* lines laid out (0 for an empty string) */
} aui_text_metrics;

typedef struct aui_rich_style { /* a member left 0 takes the default */
    aui_color text;             /* the text colour; default c */
    aui_color strong;           /* default: text */
    aui_color hl_bg;            /* default: the theme's accent, 14 % (light) or 20 % (dark) opaque */
    aui_color hl_fg;            /* default: text */
    aui_color code_bg;          /* default: the theme's tag */
    aui_color code_border;      /* default: the theme's line */
    aui_color code_fg;          /* default: text */
    float line_h;               /* <= 0: aui_line_height(ctx, size, flags) */
    float para_gap;             /* added after each '\n' (>= 0) */
} aui_rich_style;

/* The layout of aui_text_wrap, without drawing: the same lines, width and height. */
aui_text_metrics aui_text_measure(aui_ctx *ctx, const char *s, float size, float max_w, int flags,
                                  const aui_rich_style *style);
/* Draws s from the top-left (x, y) within max_w (<= 0: breaks at '\n' only), each line aligned
 * by AUI_TEXT_LEFT / CENTER / RIGHT. style may be NULL. Returns the height used, logical. */
float aui_text_wrap(aui_ctx *ctx, float x, float y, float max_w, const char *s, float size, aui_color c, int flags,
                    const aui_rich_style *style);

/* ------------------------------------------------------------------ layout */

enum { AUI_ROW = 0, AUI_COL = 1 };
aui_rect aui_cut_top(aui_rect *r, float h);
aui_rect aui_cut_bottom(aui_rect *r, float h);
aui_rect aui_cut_left(aui_rect *r, float w);
aui_rect aui_cut_right(aui_rect *r, float w);
aui_rect aui_inset(aui_rect r, float dx, float dy);
/* Splits r along dir: sizes > 0 are fixed, sizes < 0 share the rest by weight (-1, -2, ...). */
void aui_flex(aui_rect r, int dir, const float *sizes, int n, float gap, aui_rect *out);

/* ------------------------------------------------------------------ widgets */

typedef uint32_t aui_id;
aui_id aui_id_of(aui_ctx *ctx, const char *s); /* "label##key": only "label" is shown */

/* Built-in icons: SVG paths on a 24 x 24 grid, drawn within its [2, 22] square. */
enum aui_icon {
    AUI_ICON_SEARCH, AUI_ICON_CLOSE, AUI_ICON_PAUSE, AUI_ICON_PLAY, AUI_ICON_TREE, AUI_ICON_FOLDER,
    AUI_ICON_SUN, AUI_ICON_MOON, AUI_ICON_CHEVRON_RIGHT, AUI_ICON_CHEVRON_DOWN, AUI_ICON_SORT_UP,
    AUI_ICON_SORT_DOWN, AUI_ICON_FIT, AUI_ICON_ACTUAL, AUI_ICON_FRAME, AUI_ICON_FILE,
    AUI_ICON_MINIMIZE, AUI_ICON_MAXIMIZE, AUI_ICON_RESTORE, /* window controls, on whole pixels */
    /* navigation and layout */
    AUI_ICON_CHEVRON_LEFT, AUI_ICON_CHEVRON_UP, AUI_ICON_ARROW_LEFT, AUI_ICON_ARROW_RIGHT, AUI_ICON_ARROW_UP,
    AUI_ICON_ARROW_DOWN, AUI_ICON_MENU, AUI_ICON_MORE_H, AUI_ICON_MORE_V, AUI_ICON_SIDEBAR, AUI_ICON_EXTERNAL,
    /* system and processes */
    AUI_ICON_CPU, AUI_ICON_MEMORY, AUI_ICON_NETWORK, AUI_ICON_TERMINAL, AUI_ICON_POWER, AUI_ICON_REFRESH,
    AUI_ICON_LOCK, AUI_ICON_UNLOCK, AUI_ICON_SETTINGS, AUI_ICON_FILTER, AUI_ICON_PIN, AUI_ICON_INFO,
    AUI_ICON_WARNING, AUI_ICON_ERROR, AUI_ICON_CHECK,
    /* images and media */
    AUI_ICON_ZOOM_IN, AUI_ICON_ZOOM_OUT, AUI_ICON_ROTATE_LEFT, AUI_ICON_ROTATE_RIGHT, AUI_ICON_FULLSCREEN,
    AUI_ICON_IMAGE, AUI_ICON_VIDEO, AUI_ICON_AUDIO,
    /* files and editing */
    AUI_ICON_FOLDER_OPEN, AUI_ICON_COPY, AUI_ICON_TRASH, AUI_ICON_DOWNLOAD, AUI_ICON_UPLOAD, AUI_ICON_PLUS,
    AUI_ICON_MINUS, AUI_ICON_EYE,
    AUI_ICON_COUNT
};
/* stroke_w logical; 0: grows with the icon (1.5 at 16 units, 1.8 at 24) */
void aui_icon(aui_ctx *ctx, int icon, aui_rect r, aui_color c, float stroke_w);
const char *aui_icon_name(int icon); /* short ASCII name ("zoom-in"), "" for none */

enum { AUI_BTN_PRIMARY, AUI_BTN_SECONDARY, AUI_BTN_SUBTLE, AUI_BTN_DANGER };
int aui_button(aui_ctx *ctx, aui_rect r, const char *label, int variant, int disabled);
int aui_icon_button(aui_ctx *ctx, aui_rect r, int icon, const char *id, int variant, int disabled, int on);
float aui_button_width(aui_ctx *ctx, const char *label);

int aui_tabs(aui_ctx *ctx, aui_rect r, const char *const *labels, int n, int *active);
float aui_tabs_width(aui_ctx *ctx, const char *const *labels, int n);

enum { AUI_TONE_NEUTRAL, AUI_TONE_ACCENT, AUI_TONE_GREEN, AUI_TONE_RED };
void aui_badge(aui_ctx *ctx, aui_rect r, const char *text, int tone, int flags);
float aui_badge_width(aui_ctx *ctx, const char *text, int flags);

/* single-line text input; buf is owned by the caller */
typedef struct aui_input_state {
    char *buf;
    int cap;          /* bytes, including the terminating 0 */
    int len;          /* bytes */
    int cursor;       /* byte offset, always on a code point boundary */
    int anchor;       /* selection is [min(anchor, cursor), max(...)) */
    float scroll;     /* logical */
    int flags;        /* AUI_INPUT_SEARCH: magnifier on the left, clear button on the right */
} aui_input_state;
enum { AUI_INPUT_SEARCH = 1 };
enum { AUI_INPUT_CHANGED = 1, AUI_INPUT_SUBMIT = 2 };
int aui_input(aui_ctx *ctx, aui_rect r, aui_input_state *st, const char *placeholder);

/* virtual table */
#define AUI_VT_MAX_COLS 12
typedef struct aui_vtable_col {
    const char *title;
    float width, min_width;
    int flags;        /* AUI_TEXT_RIGHT, AUI_TEXT_MONO, AUI_TEXT_TNUM */
} aui_vtable_col;
typedef struct aui_vtable_row { int depth, has_children, expanded; } aui_vtable_row;
typedef struct aui_vtable_desc {
    int rows, ncols;
    const aui_vtable_col *cols;
    float row_height;                       /* logical; 0: 28 */
    void *user;
    /* writes the cell's UTF-8 text into buf; returns an AUI_TONE_* for its colour */
    int (*cell)(void *user, int row, int col, char *buf, int cap);
    void (*row_info)(void *user, int row, aui_vtable_row *info); /* optional: tree rows */
} aui_vtable_desc;
typedef struct aui_vtable_state {
    float scroll, scroll_target;            /* logical pixels from the top */
    int sel;                                /* selected row, -1: none */
    int sort_col, sort_desc;                /* sort_col -1: unsorted */
    float col_w[AUI_VT_MAX_COLS];           /* 0: take the column's width */
    int drag_col;                           /* column being resized, -1 */
    float drag_x0, drag_w0;
    int drag_thumb;
    float drag_y0, drag_scroll0;
    int hover_row;
} aui_vtable_state;
enum { AUI_VT_SORT = 1, AUI_VT_TOGGLE = 2, AUI_VT_SELECT = 4, AUI_VT_CONTEXT = 8, AUI_VT_ACTIVATE = 16 };
typedef struct aui_vtable_result { int events, row, col; } aui_vtable_result;
void aui_vtable_init(aui_vtable_state *st);
int aui_vtable(aui_ctx *ctx, aui_rect r, aui_vtable_state *st, const aui_vtable_desc *d, aui_vtable_result *res);

/* sparkline: values[(head + i) % count] for i = 0 .. count-1, oldest first */
void aui_sparkline(aui_ctx *ctx, aui_rect r, const float *values, int count, int head, float vmin, float vmax,
                   aui_color color, const char *label, const char *readout);

/* image viewport: zoom 10 % - 1600 % around the pointer, drag to pan, F: fit, 1: 1:1 */
typedef struct aui_imageview_state {
    float zoom, pan_x, pan_y; /* image pixel at the view's centre: (pan_x, pan_y) */
    int fit;                  /* 1: follow the view's size */
    int dragging;
    float drag_x, drag_y;
} aui_imageview_state;
void aui_imageview_init(aui_imageview_state *st);
void aui_imageview(aui_ctx *ctx, aui_rect r, aui_imageview_state *st, const aui_image *levels, int nlevels);
void aui_imageview_zoom(aui_imageview_state *st, aui_rect r, const aui_image *img, float zoom, float ax, float ay);

/* Tooltip for the logical rectangle r: shown after a short hover delay (~0.45 s, 0.10 s when
 * another tooltip was just showing) once the pointer rests in r, drawn by the UI over
 * everything except an open popup menu, and clamped inside the window. text may carry a
 * shortcut hint after a tab ("Toggle grid\tCtrl+D"). A press, an open menu or the window
 * losing the focus hides it; once shown it costs no frame at all while the pointer rests.
 * Call it every frame, after the widget it describes. */
void aui_tooltip(aui_ctx *ctx, aui_rect r, const char *text);

/* popup menu at the pointer, drawn by the UI on every platform. A label may carry a shortcut
 * hint after a tab ("Copy\tCtrl+C"), shown right-aligned. Mouse, or Up / Down / Enter / Space
 * / Escape; a click outside or the window losing the focus closes it. */
enum { AUI_MENU_SEPARATOR = 1, AUI_MENU_DISABLED = 2, AUI_MENU_DANGER = 4 };
typedef struct aui_menu_item { int id; const char *label; int flags; } aui_menu_item;
void aui_popup_menu(aui_ctx *ctx, const aui_menu_item *items, int n);
int aui_menu_result(aui_ctx *ctx); /* id chosen since the last frame, -1: none */

/* ------------------------------------------------------------------ window frame */

/* Without system decorations (aui_app.decorated 0, the default) the UI draws the whole window:
 * a 1-pixel border, the title bar the application lays out, and the minimize, maximize and
 * close buttons. The platform shell asks aui_window_hit what the pointer is on, so that
 * moving, resizing from the edges and corners, double-click to maximize and snapping remain
 * the system's own. */
enum aui_hit {
    AUI_HIT_CLIENT = 0,
    AUI_HIT_CAPTION,
    AUI_HIT_LEFT, AUI_HIT_RIGHT, AUI_HIT_TOP, AUI_HIT_BOTTOM,
    AUI_HIT_TOPLEFT, AUI_HIT_TOPRIGHT, AUI_HIT_BOTTOMLEFT, AUI_HIT_BOTTOMRIGHT
};
enum { AUI_WIN_NONE = 0, AUI_WIN_MINIMIZE = 1, AUI_WIN_MAXIMIZE = 2, AUI_WIN_RESTORE = 3, AUI_WIN_CLOSE = 4 };

int aui_window_maximized(aui_ctx *ctx);
int aui_window_focused(aui_ctx *ctx);
void aui_window_action(aui_ctx *ctx, int action);       /* AUI_WIN_*, carried out by the shell */
/* This frame's title bar (logical): its empty parts move the window. Declare it before the
 * widgets in it: buttons, icon buttons, tabs and text fields inside it exclude themselves;
 * aui_window_exclude_rect excludes anything else interactive. */
void aui_window_drag_rect(aui_ctx *ctx, aui_rect r);
void aui_window_exclude_rect(aui_ctx *ctx, aui_rect r);
/* What the point (x, y), physical, is on, by the regions of the last finished frame: 10-unit
 * corners and 6-unit edges (none when maximized or decorated; 4 units at the top over an
 * excluded widget), then excluded widgets, then the title bar, else the client area. */
int aui_window_hit(aui_ctx *ctx, float x, float y);
/* Cuts minimize, maximize (or restore) and close off the right end of *bar and draws them. */
void aui_window_controls(aui_ctx *ctx, aui_rect *bar);

/* ------------------------------------------------------------------ platform shell */

typedef struct aui_app {
    const char *title;              /* UTF-8 */
    int width, height;              /* logical size of the window */
    void *user;
    void (*frame)(aui_ctx *ctx, void *user);
    void (*on_drop_files)(aui_ctx *ctx, void *user, const char *const *paths, int count);
    int exit_after_frames;          /* > 0: close after that many frames (smoke tests) */
    int decorated;                  /* 0: the UI draws the whole window (default); 1: system frame */
    int system_cursors;             /* 0: the UI's vector cursors (default); 1: the system's */
} aui_app;

/* Opens the window and runs until it is closed. Returns 0 after a clean close. */
int aui_run(aui_ctx *ctx, const aui_app *app);

/* Windows: UTF-8 argv and stdout/stderr to the parent console (GUI program); others: no-op. */
void aui_main_args(int *argc, char ***argv);
double aui_time(void);                       /* monotonic seconds */
size_t aui_mem_rss(void);                    /* resident memory of the process, bytes */
int aui_write_file(const char *path, const void *data, size_t n); /* UTF-8 path; 0 on success */
int aui_make_dir(const char *path);          /* 0 if it exists afterwards */
const char *aui_platform_name(void);

/* ------------------------------------------------------------------ UTF-8 */

/* Decodes one code point (RFC 3629); invalid sequences yield U+FFFD and consume the maximal
 * invalid subpart (at least one byte). Returns the bytes consumed, 0 at the end. */
int aui_utf8_decode(const char *s, int len, uint32_t *cp);
int aui_utf8_encode(uint32_t cp, char out[4]);

#ifdef __cplusplus
}
#endif
#endif /* ACUENS_UI_H */
