/*
 * aui_ui.c - context, the two Acuens themes, input, text, layout and every widget.
 *
 * Immediate mode: the application calls the widget functions every frame; each widget
 * reads the frame's input and appends display list commands. Nothing here touches a pixel:
 * aui_render hands the commands to the rasterizer, region by changed region.
 */
#include "aui_internal.h"

#include <stdio.h>

/* ------------------------------------------------------------------ themes */

static const aui_theme THEME_LIGHT = {
    0,
    AUI_HEX(0xfaf8f4), AUI_HEX(0xf1ede5), AUI_HEX(0x181715), AUI_HEX(0x363430), AUI_HEX(0x7e7970), AUI_HEX(0xdcd6ca),
    AUI_HEX(0xe8e3d9), AUI_HEX(0xf5f1e9), AUI_HEX(0xefebe2), AUI_HEX(0xa84c12), AUI_HEX(0x3f6b3a), AUI_HEX(0xa3321f)};
static const aui_theme THEME_DARK = {
    1,
    AUI_HEX(0x111315), AUI_HEX(0x0b0d0e), AUI_HEX(0xf0eee8), AUI_HEX(0xc5c3bb), AUI_HEX(0x7b7a74), AUI_HEX(0x282c32),
    AUI_HEX(0x1f2328), AUI_HEX(0x16191d), AUI_HEX(0x1d2126), AUI_HEX(0xd68a50), AUI_HEX(0x8fbf86), AUI_HEX(0xe0806a)};

const aui_theme *aui_theme_get(aui_ctx *ctx) { return &ctx->theme; }

/* Widgets drawn earlier in a frame used the old state: whatever changes state asks for one
 * more frame, which the dirty tracker makes free when nothing changed after all. */
static void follow_up(aui_ctx *ctx) { aui_request_frame(ctx, 0); }

/* hides the tooltip and forgets its target; remembers when one was last on screen (the next
 * one comes quicker when the pointer slides on from it) */
static void tip_hide(aui_ctx *ctx) {
    if (ctx->tip_visible) ctx->tip_last_shown = ctx->time;
    ctx->tip_visible = 0;
    ctx->tip_id = 0;
}

void aui_theme_set_dark(aui_ctx *ctx, int dark) {
    if (ctx->theme.dark != !!dark) follow_up(ctx);
    ctx->theme = dark ? THEME_DARK : THEME_LIGHT;
}

static aui_color mix(aui_color a, aui_color b, float t) {
    aui_color r = 0;
    int k;
    if (t <= 0.0f) return a;
    if (t >= 1.0f) return b;
    for (k = 0; k < 32; k += 8) {
        float x = (float)((a >> k) & 0xFF), y = (float)((b >> k) & 0xFF);
        r |= (aui_color)(x + (y - x) * t + 0.5f) << k;
    }
    return r;
}

static aui_color fade(aui_color c, float a) { return AUI_ALPHA(c, (uint32_t)((float)(c & 0xFF) * a + 0.5f)); }

/* ------------------------------------------------------------------ UTF-8 */

int aui_utf8_decode(const char *s, int len, uint32_t *cp) {
    const uint8_t *p = (const uint8_t *)s;
    uint32_t c, b0;
    int n, i;
    uint8_t lo = 0x80, hi = 0xBF;
    if (!s || len <= 0) {
        *cp = 0;
        return 0;
    }
    b0 = p[0];
    if (b0 < 0x80) {
        *cp = b0;
        return 1;
    }
    if (b0 < 0xC2 || b0 > 0xF4) { /* continuation, overlong lead, or beyond U+10FFFF */
        *cp = 0xFFFD;
        return 1;
    }
    n = b0 < 0xE0 ? 2 : b0 < 0xF0 ? 3 : 4;
    if (b0 == 0xE0) lo = 0xA0;      /* overlong */
    if (b0 == 0xED) hi = 0x9F;      /* surrogates */
    if (b0 == 0xF0) lo = 0x90;      /* overlong */
    if (b0 == 0xF4) hi = 0x8F;      /* > U+10FFFF */
    c = b0 & (0x7Fu >> n);
    for (i = 1; i < n; i++) {
        uint8_t b;
        if (i >= len) {
            *cp = 0xFFFD;
            return i;
        }
        b = p[i];
        if (b < lo || b > hi) { /* maximal invalid subpart ends before b */
            *cp = 0xFFFD;
            return i;
        }
        c = c << 6 | (b & 0x3Fu);
        lo = 0x80;
        hi = 0xBF;
    }
    *cp = c;
    return n;
}

int aui_utf8_encode(uint32_t cp, char out[4]) {
    if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;
    if (cp > 0x10FFFF) cp = 0xFFFD;
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | cp >> 6);
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | cp >> 12);
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | cp >> 18);
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

int aui_utf8_prev(const char *s, int pos) {
    int k = 0;
    if (pos <= 0) return 0;
    pos--;
    while (pos > 0 && k < 3 && ((uint8_t)s[pos] & 0xC0) == 0x80) {
        pos--;
        k++;
    }
    return pos;
}

int aui_utf8_next(const char *s, int len, int pos) {
    uint32_t cp;
    int n;
    if (pos >= len) return len;
    n = aui_utf8_decode(s + pos, len - pos, &cp);
    return pos + (n > 0 ? n : 1);
}

/* ------------------------------------------------------------------ context */

aui_ctx *aui_create(void) {
    aui_ctx *ctx = calloc(1, sizeof *ctx);
    if (!ctx) return NULL;
    aui_cmd_init(&ctx->cl);
    ctx->damage = aui_damage_create();
    if (!ctx->damage || aui_atlas_init(&ctx->fonts.atlas)) {
        aui_destroy(ctx);
        return NULL;
    }
    ctx->theme = THEME_LIGHT;
    ctx->scale = 1.0f;
    ctx->want_frame = -1.0;
    ctx->menu_result = -1;
    ctx->menu_pending = -1;
    ctx->menu_hover = -1;
    ctx->menu_press = -1;
    ctx->tip_last_shown = -1e9;
    ctx->focused_window = 1;
    ctx->mx = ctx->my = -1e6f;
    return ctx;
}

void aui_destroy(aui_ctx *ctx) {
    int i;
    if (!ctx) return;
    aui_cmd_free(&ctx->cl);
    aui_damage_destroy(ctx->damage);
    aui_scratch_free(&ctx->scratch);
    aui_fonts_free(&ctx->fonts);
    free(ctx->bboxes);
    free(ctx->atoms);
    for (i = 0; i < ctx->ndrop; i++) free(ctx->drop[i]);
    free(ctx->clip_local);
    free(ctx);
}

/* ------------------------------------------------------------------ input */

void aui_in_mouse_move(aui_ctx *ctx, float x, float y) {
    ctx->mx = x;
    ctx->my = y;
    ctx->mouse_inside = 1;
}

void aui_in_mouse_button(aui_ctx *ctx, int button, int down) {
    if (button < 0 || button > 2) return;
    if (down && !ctx->down[button]) {
        /* a press hides the tooltip at once, and it stays away from what was pressed */
        tip_hide(ctx);
        ctx->tip_mute_next = 1;
        ctx->pressed[button] = 1;
        if (button == AUI_MOUSE_LEFT) {
            double now = aui_time();
            float dx = ctx->mx - ctx->last_click_x, dy = ctx->my - ctx->last_click_y;
            ctx->clicks = (now - ctx->last_click_time < 0.4 && dx * dx + dy * dy < 25.0f) ? ctx->clicks + 1 : 1;
            ctx->last_click_time = now;
            ctx->last_click_x = ctx->mx;
            ctx->last_click_y = ctx->my;
        }
    }
    if (!down && ctx->down[button]) ctx->released[button] = 1;
    ctx->down[button] = (uint8_t)(down != 0);
}

void aui_in_mouse_leave(aui_ctx *ctx) {
    ctx->mouse_inside = 0;
    ctx->mx = ctx->my = -1e6f;
}

void aui_in_wheel(aui_ctx *ctx, float dx, float dy) {
    ctx->wheel_x += dx;
    ctx->wheel_y += dy;
}

void aui_in_key(aui_ctx *ctx, int key, int down, int mods) {
    if (key <= 0 || key >= AUI_KEY_COUNT) return;
    ctx->key_down[key] = down;
    ctx->mods = mods;
    if (!down || ctx->nkq >= AUI_KEYQ) return;
    ctx->kq[ctx->nkq].type = AUI_KEV_KEY;
    ctx->kq[ctx->nkq].key = (uint8_t)key;
    ctx->kq[ctx->nkq].mods = (uint8_t)mods;
    ctx->kq[ctx->nkq].used = 0;
    ctx->nkq++;
}

void aui_in_text(aui_ctx *ctx, const char *utf8) {
    int n = (int)strlen(utf8);
    if (!n || ctx->nkq >= AUI_KEYQ || ctx->ntq + n >= AUI_TEXTQ) return;
    memcpy(ctx->tq + ctx->ntq, utf8, (size_t)n);
    ctx->kq[ctx->nkq].type = AUI_KEV_TEXT;
    ctx->kq[ctx->nkq].off = (uint16_t)ctx->ntq;
    ctx->kq[ctx->nkq].len = (uint16_t)n;
    ctx->kq[ctx->nkq].used = 0;
    ctx->nkq++;
    ctx->ntq += n;
}

void aui_in_ime(aui_ctx *ctx, const char *utf8, int cursor) {
    size_t n = strlen(utf8);
    if (n >= sizeof ctx->ime) n = sizeof ctx->ime - 1;
    while (n > 0 && ((uint8_t)utf8[n] & 0xC0) == 0x80) n--; /* whole code points only */
    memcpy(ctx->ime, utf8, n);
    ctx->ime[n] = 0;
    ctx->ime_cursor = AUI_CLAMP(cursor, 0, (int)n);
}

void aui_in_focus(aui_ctx *ctx, int focused) {
    ctx->focused_window = focused;
    if (!focused) {
        memset(ctx->down, 0, sizeof ctx->down);
        memset(ctx->key_down, 0, sizeof ctx->key_down);
        ctx->ime[0] = 0;
        /* a popup menu does not outlive the window's focus, as a system menu would not;
         * neither does a tooltip */
        ctx->menu_open = 0;
        ctx->menu_request = 0;
        ctx->menu_hover = ctx->menu_press = -1;
        tip_hide(ctx);
    }
}

void aui_in_drop(aui_ctx *ctx, const char *const *paths, int count) {
    int i;
    for (i = 0; i < count && ctx->ndrop < AUI_DROP_MAX; i++) {
        size_t n = strlen(paths[i]);
        char *p = malloc(n + 1);
        if (!p) break;
        memcpy(p, paths[i], n + 1);
        ctx->drop[ctx->ndrop++] = p;
    }
}

aui_vec2 aui_mouse(aui_ctx *ctx) {
    aui_vec2 v;
    v.x = ctx->mx / ctx->scale;
    v.y = ctx->my / ctx->scale;
    return v;
}

static int pt_in(aui_rect r, float x, float y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

int aui_mouse_in(aui_ctx *ctx, aui_rect r) {
    aui_vec2 m = aui_mouse(ctx);
    return ctx->mouse_inside && pt_in(r, m.x, m.y);
}

int aui_key_pressed(aui_ctx *ctx, int key, int mods) {
    int i;
    for (i = 0; i < ctx->nkq; i++) {
        aui_keyev *e = &ctx->kq[i];
        if (e->type == AUI_KEV_KEY && !e->used && e->key == key && e->mods == mods) {
            e->used = 1;
            return 1;
        }
    }
    return 0;
}

int aui_dropped(aui_ctx *ctx, const char *const **paths) {
    *paths = (const char *const *)ctx->drop;
    return ctx->ndrop;
}

/* ------------------------------------------------------------------ frame */

float aui_scale(aui_ctx *ctx) { return ctx->scale; }

aui_vec2 aui_size(aui_ctx *ctx) {
    aui_vec2 v;
    v.x = (float)ctx->fb_w / ctx->scale;
    v.y = (float)ctx->fb_h / ctx->scale;
    return v;
}

void aui_set_debug_dirty(aui_ctx *ctx, int on) { ctx->debug_dirty = on; }
int aui_cursor(aui_ctx *ctx) { return ctx->cursor; }
void aui_set_cursor(aui_ctx *ctx, int cursor) {
    if (cursor >= 0 && cursor < AUI_CURSOR_COUNT) ctx->cursor = cursor;
}
int aui_quit_requested(aui_ctx *ctx) { return ctx->quit; }
void aui_quit(aui_ctx *ctx) { ctx->quit = 1; }

int aui_ime_rect(aui_ctx *ctx, aui_irect *caret) {
    if (ctx->ime_want && caret) *caret = ctx->ime_caret;
    return ctx->ime_want;
}

void aui_request_frame(aui_ctx *ctx, double delay) {
    double t = ctx->time + (delay > 0 ? delay : 0);
    if (ctx->want_frame < 0 || t < ctx->want_frame) ctx->want_frame = t;
}

double aui_next_frame(aui_ctx *ctx) {
    double d;
    if (ctx->want_frame < 0) return -1.0;
    d = ctx->want_frame - aui_time();
    return d > 0 ? d : 0;
}

aui_atlas_view aui_atlas(aui_ctx *ctx) {
    aui_atlas_view v;
    v.a8 = ctx->fonts.atlas.px;
    v.w = v.h = v.stride = ctx->fonts.atlas.size;
    return v;
}

const aui_cmd_list *aui_cmds(aui_ctx *ctx) { return &ctx->cl; }

static void menu_keys(aui_ctx *ctx);

void aui_begin(aui_ctx *ctx, int fb_w, int fb_h, float scale, double time) {
    int i;
    if (!(scale > 0.25f && scale < 8.0f)) scale = 1.0f;
    if (fb_w != ctx->fb_w || fb_h != ctx->fb_h || scale != ctx->scale) aui_damage_reset(ctx->damage);
    ctx->build_t0 = aui_time();
    ctx->fb_w = fb_w;
    ctx->fb_h = fb_h;
    ctx->scale = scale;
    ctx->last_time = ctx->time;
    ctx->time = time;
    aui_cmd_reset(&ctx->cl);
    ctx->nclip = 0;
    ctx->clip_cur.x = ctx->clip_cur.y = 0;
    ctx->clip_cur.w = fb_w;
    ctx->clip_cur.h = fb_h;
    ctx->clip_emitted = 1; /* the full frame is the initial clip */
    ctx->fonts.atlas.frame++;
    ctx->hot = 0;
    ctx->cursor = AUI_CURSOR_ARROW;
    ctx->ime_want = 0;
    ctx->nfocus = 0;
    ctx->want_frame = -1.0;
    ctx->ndrag_build = ctx->nexcl_build = 0;
    ctx->tip_hit = 0;
    /* an open popup menu is modal: it takes this frame's keys before any widget sees them */
    ctx->blocked = ctx->menu_open;
    if (ctx->menu_open) menu_keys(ctx);
    ctx->menu_result = ctx->menu_pending;
    ctx->menu_pending = -1;
    ctx->frame_no++;
    /* Tab and Shift+Tab move the keyboard focus along last frame's focusable widgets */
    for (i = 0; i < ctx->nkq; i++) {
        aui_keyev *e = &ctx->kq[i];
        if (e->type == AUI_KEV_KEY && !e->used && e->key == AUI_KEY_TAB && (e->mods & ~AUI_MOD_SHIFT) == 0 &&
            ctx->nprev_focus > 0 && !ctx->menu_open) {
            int k, cur = -1, dir = (e->mods & AUI_MOD_SHIFT) ? -1 : 1;
            for (k = 0; k < ctx->nprev_focus; k++)
                if (ctx->prev_focus_order[k] == ctx->focus) cur = k;
            cur = cur < 0 ? (dir > 0 ? 0 : ctx->nprev_focus - 1) : (cur + dir + ctx->nprev_focus) % ctx->nprev_focus;
            ctx->focus = ctx->prev_focus_order[cur];
            ctx->focus_visible = 1;
            ctx->edit_time = time;
            e->used = 1;
        }
    }
}

static void draw_menu(aui_ctx *ctx);
static void menu_layout(aui_ctx *ctx);
static void draw_frame_border(aui_ctx *ctx);
static void draw_tooltip(aui_ctx *ctx);

void aui_end(aui_ctx *ctx) {
    int i, menu_was_open = ctx->menu_open;
    /* the pointer on no tooltip target this frame, or a menu on its way: no tooltip */
    if (!ctx->tip_hit || ctx->menu_request || ctx->menu_open) tip_hide(ctx);
    if (!ctx->tip_hit) ctx->tip_mute = 0;
    ctx->tip_mute_next = 0;
    /* over everything the widgets drew: the border, then a tooltip, then a popup menu */
    draw_frame_border(ctx);
    if (!ctx->menu_open && ctx->tip_visible) draw_tooltip(ctx);
    if (ctx->menu_open) draw_menu(ctx);
    if (ctx->menu_request) {
        ctx->menu_open = 1;
        ctx->menu_hover = ctx->menu_press = -1;
        ctx->menu_request = 0;
        menu_layout(ctx); /* its box is known from the moment it opens */
        aui_request_frame(ctx, 0);
    }
    /* the hit regions of this frame are the ones the shell's hit tests use until the next */
    memcpy(ctx->hit_drag, ctx->drag_build, sizeof(aui_rect) * (size_t)ctx->ndrag_build);
    memcpy(ctx->hit_excl, ctx->excl_build, sizeof(aui_rect) * (size_t)ctx->nexcl_build);
    ctx->nhit_drag = ctx->ndrag_build;
    ctx->nhit_excl = ctx->nexcl_build;
    /* a click on nothing focusable takes the focus away (not the click that closed a menu) */
    if (ctx->pressed[AUI_MOUSE_LEFT] && !ctx->active && !ctx->menu_open && !menu_was_open) ctx->focus = 0;
    if (ctx->focus) { /* focus on a widget that is gone */
        int found = 0;
        for (i = 0; i < ctx->nfocus; i++) found |= ctx->focus_order[i] == ctx->focus;
        if (!found) ctx->focus = 0;
    }
    if (!ctx->down[AUI_MOUSE_LEFT]) ctx->active = 0;
    memcpy(ctx->prev_focus_order, ctx->focus_order, sizeof ctx->focus_order);
    ctx->nprev_focus = ctx->nfocus;
    memset(ctx->pressed, 0, sizeof ctx->pressed);
    memset(ctx->released, 0, sizeof ctx->released);
    ctx->wheel_x = ctx->wheel_y = 0;
    ctx->nkq = 0;
    ctx->ntq = 0;
    for (i = 0; i < ctx->ndrop; i++) free(ctx->drop[i]);
    ctx->ndrop = 0;
    ctx->menu_result = -1;
    ctx->pmx = ctx->mx;
    ctx->pmy = ctx->my;
    ctx->stats.build_ms = (aui_time() - ctx->build_t0) * 1000.0;
    ctx->stats.frames++;
}

void aui_invalidate(aui_ctx *ctx, aui_rect r) {
    aui_irect p;
    p.x = aui_ifloor(r.x * ctx->scale);
    p.y = aui_ifloor(r.y * ctx->scale);
    p.w = aui_iceil((r.x + r.w) * ctx->scale) - p.x;
    p.h = aui_iceil((r.y + r.h) * ctx->scale) - p.y;
    aui_damage_invalidate(ctx->damage, p);
}

void aui_invalidate_all(aui_ctx *ctx) { aui_damage_reset(ctx->damage); }

static void fill_px(const aui_target *t, int x, int y, int w, int h, uint32_t c) {
    int i, j;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > t->w) w = t->w - x;
    if (y + h > t->h) h = t->h - y;
    for (j = 0; j < h; j++) {
        uint32_t *row = (uint32_t *)(void *)(t->pixels + (size_t)(y + j) * (size_t)t->stride) + x;
        for (i = 0; i < w; i++) row[i] = c;
    }
}

int aui_render(aui_ctx *ctx, const aui_target *t, aui_irect *out, int max_out) {
    aui_irect rects[AUI_MAX_DIRTY];
    aui_atlas_view av = aui_atlas(ctx);
    double t0 = aui_time();
    int n, i, k;
    uint64_t px = 0;
    void *bb;
    if (!t || !t->pixels) return 0;
    /* last frame's debug frames are painted over by the real content */
    for (i = 0; i < ctx->ndebug_prev; i++) aui_damage_invalidate(ctx->damage, ctx->debug_prev[i]);
    ctx->ndebug_prev = 0;
    bb = aui_grow(ctx->bboxes, &ctx->bbox_cap, (size_t)ctx->cl.count + 1, sizeof(aui_irect));
    if (!bb) return 0;
    ctx->bboxes = bb;
    n = aui_damage_compute_ex(ctx->damage, &ctx->cl, t->w, t->h, rects, max_out < AUI_MAX_DIRTY ? max_out : AUI_MAX_DIRTY,
                              ctx->bboxes);
    for (i = 0; i < n; i++) {
        aui_raster_ex(t, &ctx->cl, &av, rects[i], ctx->bboxes, &ctx->scratch);
        px += (uint64_t)rects[i].w * (uint64_t)rects[i].h;
    }
    if (ctx->debug_dirty) {
        uint32_t red = aui_pack(AUI_HEX(0xe5262b), t->format);
        int b = ctx->scale >= 1.5f ? 2 : 1;
        for (i = 0; i < n; i++) {
            aui_irect r = rects[i];
            fill_px(t, r.x, r.y, r.w, b, red);
            fill_px(t, r.x, r.y + r.h - b, r.w, b, red);
            fill_px(t, r.x, r.y, b, r.h, red);
            fill_px(t, r.x + r.w - b, r.y, b, r.h, red);
            if (ctx->ndebug_prev < AUI_MAX_DIRTY) ctx->debug_prev[ctx->ndebug_prev++] = r;
        }
    }
    for (k = 0; k < n && k < max_out; k++) out[k] = rects[k];
    ctx->stats.dirty_rects = (uint32_t)n;
    ctx->stats.dirty_px = px;
    ctx->stats.raster_ms = (aui_time() - t0) * 1000.0;
    return n;
}

void aui_get_stats(aui_ctx *ctx, aui_stats *s) {
    uint32_t i, g = 0;
    for (i = 0; i < ctx->cl.count; i++) g += ctx->cl.cmds[i].type == AUI_CMD_GLYPH;
    ctx->stats.cmds = ctx->cl.count;
    ctx->stats.glyph_cmds = g;
    ctx->stats.path_pts = ctx->cl.npts;
    ctx->stats.dropped = ctx->cl.dropped;
    ctx->stats.atlas_w = ctx->stats.atlas_h = (uint32_t)ctx->fonts.atlas.size;
    ctx->stats.atlas_bytes = (size_t)ctx->fonts.atlas.size * (size_t)ctx->fonts.atlas.size;
    ctx->stats.atlas_used = aui_atlas_used(&ctx->fonts.atlas);
    ctx->stats.atlas_glyphs = aui_atlas_count(&ctx->fonts.atlas);
    ctx->stats.atlas_evictions = ctx->fonts.atlas.evictions;
    ctx->stats.glyph_hits = ctx->fonts.atlas.hits;
    ctx->stats.glyph_misses = ctx->fonts.atlas.misses;
    *s = ctx->stats;
}

/* ------------------------------------------------------------------ emission helpers */

static float S(aui_ctx *ctx, float v) { return v * ctx->scale; }
static int hair(aui_ctx *ctx) { int h = (int)aui_floorf(ctx->scale + 0.25f); return h < 1 ? 1 : h; }

static aui_rect snap(aui_ctx *ctx, aui_rect r) { /* logical -> physical, edges on whole pixels */
    float s = ctx->scale, x0 = aui_roundf(r.x * s), y0 = aui_roundf(r.y * s);
    aui_rect p;
    p.x = x0;
    p.y = y0;
    p.w = aui_roundf((r.x + r.w) * s) - x0;
    p.h = aui_roundf((r.y + r.h) * s) - y0;
    return p;
}

static void sync_clip(aui_ctx *ctx) {
    if (!ctx->clip_emitted) {
        aui_cmd_add_clip(&ctx->cl, ctx->clip_cur);
        ctx->clip_emitted = 1;
    }
}

static aui_irect clip_isect(aui_irect a, aui_irect b) {
    int x0 = AUI_MAX(a.x, b.x), y0 = AUI_MAX(a.y, b.y);
    int x1 = AUI_MIN(a.x + a.w, b.x + b.w), y1 = AUI_MIN(a.y + a.h, b.y + b.h);
    aui_irect r;
    r.x = x0;
    r.y = y0;
    r.w = x1 > x0 ? x1 - x0 : 0;
    r.h = y1 > y0 ? y1 - y0 : 0;
    return r;
}

void aui_push_clip(aui_ctx *ctx, aui_rect r) {
    aui_rect p = snap(ctx, r);
    aui_irect c;
    c.x = (int)p.x;
    c.y = (int)p.y;
    c.w = (int)p.w;
    c.h = (int)p.h;
    if (ctx->nclip < AUI_CLIP_STACK) ctx->clip_stack[ctx->nclip] = ctx->clip_cur;
    ctx->nclip++;
    c = clip_isect(c, ctx->clip_cur);
    if (memcmp(&c, &ctx->clip_cur, sizeof c)) {
        ctx->clip_cur = c;
        ctx->clip_emitted = 0;
    }
}

void aui_pop_clip(aui_ctx *ctx) {
    aui_irect c;
    if (ctx->nclip <= 0) return;
    ctx->nclip--;
    if (ctx->nclip < AUI_CLIP_STACK) c = ctx->clip_stack[ctx->nclip];
    else return;
    if (memcmp(&c, &ctx->clip_cur, sizeof c)) {
        ctx->clip_cur = c;
        ctx->clip_emitted = 0;
    }
}

static int visible(aui_ctx *ctx, float x, float y, float w, float h) { /* physical */
    const aui_irect *c = &ctx->clip_cur;
    return x < (float)(c->x + c->w) && y < (float)(c->y + c->h) && x + w > (float)c->x && y + h > (float)c->y;
}

static void emit_rect(aui_ctx *ctx, aui_rect p, const float r[4], aui_color fill, aui_color stroke, float sw) {
    aui_cmd_rect q;
    int k;
    if (p.w <= 0 || p.h <= 0 || (!(fill & 0xFF) && (!(stroke & 0xFF) || sw <= 0))) return;
    if (!visible(ctx, p.x - 1, p.y - 1, p.w + 2, p.h + 2)) return;
    sync_clip(ctx);
    q.x = p.x;
    q.y = p.y;
    q.w = p.w;
    q.h = p.h;
    for (k = 0; k < 4; k++) q.r[k] = r ? r[k] : 0.0f;
    q.fill = fill;
    q.stroke = stroke;
    q.stroke_w = sw;
    aui_cmd_add_rect(&ctx->cl, &q);
}

void aui_draw_rect4(aui_ctx *ctx, aui_rect r, const float radii[4], aui_color fill, aui_color stroke, float stroke_w) {
    float pr[4];
    int k;
    for (k = 0; k < 4; k++) pr[k] = radii ? S(ctx, radii[k]) : 0.0f;
    emit_rect(ctx, snap(ctx, r), pr, fill, stroke, stroke_w > 0 ? (float)AUI_MAX(1, (int)aui_floorf(stroke_w * ctx->scale + 0.25f)) : 0);
}

void aui_draw_rect(aui_ctx *ctx, aui_rect r, float radius, aui_color fill, aui_color stroke, float stroke_w) {
    float rr[4];
    rr[0] = rr[1] = rr[2] = rr[3] = radius;
    aui_draw_rect4(ctx, r, rr, fill, stroke, stroke_w);
}

void aui_draw_path(aui_ctx *ctx, const aui_vec2 *pts, int n, float width, aui_color c, uint32_t flags) {
    aui_vec2 buf[256], *p = buf;
    float bx0 = 1e30f, by0 = 1e30f, bx1 = -1e30f, by1 = -1e30f, pad = S(ctx, width) * 0.5f + 1.0f;
    int i;
    if (n <= 0 || !(c & 0xFF)) return;
    if (n > 256) {
        p = malloc(sizeof(aui_vec2) * (size_t)n);
        if (!p) return;
    }
    for (i = 0; i < n; i++) {
        if (pts[i].x >= AUI_PATH_MOVE) {
            p[i] = pts[i];
            continue;
        }
        p[i].x = S(ctx, pts[i].x);
        p[i].y = S(ctx, pts[i].y);
        bx0 = AUI_MIN(bx0, p[i].x);
        by0 = AUI_MIN(by0, p[i].y);
        bx1 = AUI_MAX(bx1, p[i].x);
        by1 = AUI_MAX(by1, p[i].y);
    }
    if (bx0 <= bx1 && visible(ctx, bx0 - pad, by0 - pad, bx1 - bx0 + 2 * pad, by1 - by0 + 2 * pad)) {
        sync_clip(ctx);
        aui_cmd_add_path(&ctx->cl, p, (uint32_t)n, S(ctx, width), c, flags);
    }
    if (p != buf) free(p);
}

void aui_draw_line(aui_ctx *ctx, float x0, float y0, float x1, float y1, float width, aui_color c) {
    if (x0 == x1 || y0 == y1) { /* axis-aligned: a crisp rectangle */
        float h = (float)AUI_MAX(1, (int)aui_floorf(width * ctx->scale + 0.25f));
        aui_rect p;
        if (y0 == y1) {
            p.x = aui_roundf(AUI_MIN(x0, x1) * ctx->scale);
            p.w = aui_roundf(AUI_MAX(x0, x1) * ctx->scale) - p.x;
            p.y = aui_roundf(y0 * ctx->scale - h * 0.5f);
            p.h = h;
        } else {
            p.y = aui_roundf(AUI_MIN(y0, y1) * ctx->scale);
            p.h = aui_roundf(AUI_MAX(y0, y1) * ctx->scale) - p.y;
            p.x = aui_roundf(x0 * ctx->scale - h * 0.5f);
            p.w = h;
        }
        emit_rect(ctx, p, NULL, c, 0, 0);
    } else {
        aui_vec2 v[2];
        v[0].x = x0;
        v[0].y = y0;
        v[1].x = x1;
        v[1].y = y1;
        aui_draw_path(ctx, v, 2, width, c, AUI_PATH_STROKE);
    }
}

void aui_draw_image(aui_ctx *ctx, aui_rect dst, aui_rect src, const aui_image *img, int filter, float radius,
                    aui_color tint, int flags) {
    aui_cmd_image im;
    if (!img || !img->pixels) return;
    memset(&im, 0, sizeof im);
    im.x = S(ctx, dst.x);
    im.y = S(ctx, dst.y);
    im.w = S(ctx, dst.w);
    im.h = S(ctx, dst.h);
    if (!visible(ctx, im.x - 1, im.y - 1, im.w + 2, im.h + 2)) return;
    im.sx = src.x;
    im.sy = src.y;
    im.sw = src.w;
    im.sh = src.h;
    im.pixels = img->pixels;
    im.img_w = img->w;
    im.img_h = img->h;
    im.stride = img->stride;
    im.gen = img->gen;
    im.radius = S(ctx, radius);
    im.tint = tint;
    im.filter = (uint8_t)filter;
    im.flags = (uint8_t)flags;
    sync_clip(ctx);
    aui_cmd_add_image(&ctx->cl, &im);
}

/* physical-unit image (the image viewport positions images in device pixels) */
static void image_px(aui_ctx *ctx, float x, float y, float w, float h, aui_rect src, const aui_image *img, int filter,
                     int flags) {
    aui_cmd_image im;
    if (!visible(ctx, x - 1, y - 1, w + 2, h + 2)) return;
    memset(&im, 0, sizeof im);
    im.x = x;
    im.y = y;
    im.w = w;
    im.h = h;
    im.sx = src.x;
    im.sy = src.y;
    im.sw = src.w;
    im.sh = src.h;
    im.pixels = img->pixels;
    im.img_w = img->w;
    im.img_h = img->h;
    im.stride = img->stride;
    im.gen = img->gen;
    im.tint = 0xFFFFFFFFu;
    im.filter = (uint8_t)filter;
    im.flags = (uint8_t)flags;
    sync_clip(ctx);
    aui_cmd_add_image(&ctx->cl, &im);
}

int aui_image_mips(const aui_image *src, aui_image *levels, int max_levels) {
    int n = 0;
    if (!src || !src->pixels || max_levels <= 0) return 0;
    levels[n++] = *src;
    while (n < max_levels && (levels[n - 1].w > 1 || levels[n - 1].h > 1)) {
        const aui_image *a = &levels[n - 1];
        int w = AUI_MAX(1, a->w / 2), h = AUI_MAX(1, a->h / 2), x, y, k;
        uint8_t *px = malloc((size_t)w * (size_t)h * 4);
        if (!px) break;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                /* average of the (up to) 2 x 2 source pixels, weighted by alpha */
                uint32_t sum[4] = {0, 0, 0, 0}, cnt = 0;
                int sx, sy;
                for (sy = 2 * y; sy < AUI_MIN(2 * y + 2, a->h); sy++)
                    for (sx = 2 * x; sx < AUI_MIN(2 * x + 2, a->w); sx++) {
                        const uint8_t *p = a->pixels + (size_t)sy * (size_t)a->stride + (size_t)sx * 4;
                        for (k = 0; k < 3; k++) sum[k] += (uint32_t)p[k] * p[3];
                        sum[3] += p[3];
                        cnt++;
                    }
                for (k = 0; k < 3; k++) px[((size_t)y * (size_t)w + (size_t)x) * 4 + (size_t)k] = (uint8_t)(sum[3] ? (sum[k] + sum[3] / 2) / sum[3] : 0);
                px[((size_t)y * (size_t)w + (size_t)x) * 4 + 3] = (uint8_t)((sum[3] + cnt / 2) / cnt);
            }
        levels[n].pixels = px;
        levels[n].w = w;
        levels[n].h = h;
        levels[n].stride = w * 4;
        levels[n].gen = a->gen;
        n++;
    }
    return n;
}

void aui_image_mips_free(aui_image *levels, int n) {
    int i;
    for (i = 1; i < n; i++) free((void *)levels[i].pixels);
}

/* ------------------------------------------------------------------ text */

static const aui_font *style_font(aui_ctx *ctx, int style) {
    aui_fonts *fs = &ctx->fonts;
    if (fs->count[style]) return &fs->font[style][0];
    if (fs->count[!style]) return &fs->font[!style][0];
    return NULL;
}

static const aui_font *font_at(aui_ctx *ctx, int id) { return &ctx->fonts.font[id / AUI_FONT_STACK][id % AUI_FONT_STACK]; }

float aui_line_height(aui_ctx *ctx, float size, int flags) {
    (void)ctx;
    (void)flags;
    return aui_roundf(size * 1.4f);
}

/* the glyph outline as a filled PATH, for glyphs too big for the atlas or when it is full */
static void glyph_as_path(aui_ctx *ctx, const aui_font *f, uint32_t gid, float px, float pen, float base, aui_color c) {
    aui_scratch *s = &ctx->scratch;
    int n = aui_ttf_outline(f, gid, px / (float)f->upem, pen, &s->segs, &s->seg_cap), i, k = 0;
    aui_vec2 *pts;
    if (n <= 0) return;
    pts = malloc(sizeof(aui_vec2) * (size_t)n * 3);
    if (!pts) return;
    for (i = 0; i < n; i++) {
        const aui_seg *g = &s->segs[i];
        if (i == 0 || g->x0 != s->segs[i - 1].x1 || g->y0 != s->segs[i - 1].y1) {
            if (i) {
                pts[k].x = AUI_PATH_MOVE;
                pts[k++].y = 0;
            }
            pts[k].x = g->x0;
            pts[k++].y = g->y0 + base;
        }
        pts[k].x = g->x1;
        pts[k++].y = g->y1 + base;
    }
    sync_clip(ctx);
    aui_cmd_add_path(&ctx->cl, pts, (uint32_t)k, 0, c, AUI_PATH_FILL);
    free(pts);
}

/* format characters without a glyph or an advance: variation selectors (U+FE0F emoji, U+FE0E
 * text), zero-width space, joiners and direction marks, word joiner, byte order mark, tags */
static int zero_width(uint32_t cp) {
    return cp >= 0x200B && ((cp >= 0xFE00 && cp <= 0xFE0F) || (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x2060 && cp <= 0x2064) ||
           cp == 0xFEFF || (cp >= 0xE0020 && cp <= 0xE007F));
}

/* U+FE0E or U+FE0F encoded at pos (EF B8 8E / 8F), else 0: the variation selector after a character */
static uint32_t selector_at(const char *s, int pos, int len) {
    const unsigned char *p = (const unsigned char *)s + pos;
    return pos + 3 <= len && p[0] == 0xEF && p[1] == 0xB8 && (p[2] & 0xFE) == 0x8E ? 0xFE00u | (p[2] & 0x0Fu) : 0;
}

/* the font and glyph of cp, given the character after it (a variation selector or not) */
static const aui_font *char_font(aui_ctx *ctx, int style, uint32_t cp, uint32_t next, int *font, uint32_t *gid) {
    if (next == 0xFE0F || next == 0xFE0E) aui_fonts_find(&ctx->fonts, style, cp, next == 0xFE0F, font, gid);
    else aui_fonts_lookup(&ctx->fonts, style, cp, font, gid);
    return *font < 0 ? NULL : font_at(ctx, *font);
}

/* one glyph with its pen at gx on the baseline: from the atlas, or a PATH when too big for it */
static void put_glyph(aui_ctx *ctx, const aui_font *f, int font, uint32_t gid, float px, float gx, float base, aui_color c) {
    float fl = aui_floorf(gx);
    int phase = (int)((gx - fl) * 4.0f) & 3;
    const aui_glyph_entry *e = aui_atlas_get(&ctx->fonts.atlas, f, font, gid, px, phase, &ctx->scratch);
    if (!e || e->path) {
        if (visible(ctx, gx - px, base - px * 1.5f, px * 3, px * 3)) glyph_as_path(ctx, f, gid, aui_roundf(px * 4) / 4, gx, base, c);
    } else if (e->w) {
        aui_cmd_glyph g;
        g.x = (int32_t)fl + e->left;
        g.y = (int32_t)base + e->top;
        g.u = e->u;
        g.v = e->v;
        g.w = e->w;
        g.h = e->h;
        g.color = c;
        g.gen = e->gen;
        if (visible(ctx, (float)g.x, (float)g.y, (float)g.w, (float)g.h)) {
            sync_clip(ctx);
            aui_cmd_add_glyph(&ctx->cl, &g);
        }
    }
}

/* a glyph of a colour font: its COLR layers bottom to top, each an ordinary glyph in its
 * palette colour (with the alpha of c) or in c; without layers the glyph itself in c */
static void put_layers(aui_ctx *ctx, const aui_font *f, int font, uint32_t gid, float px, float gx, float base, aui_color c) {
    aui_colr_layer l[AUI_COLR_LAYERS];
    int n = aui_ttf_colr_layers(f, gid, l, AUI_COLR_LAYERS), k;
    if (n <= 0) put_glyph(ctx, f, font, gid, px, gx, base, c);
    for (k = 0; k < n; k++)
        put_glyph(ctx, f, font, l[k].gid, px, gx, base,
                  l[k].use_fg ? c : AUI_ALPHA(l[k].color, aui_div255((l[k].color & 0xFFu) * (c & 0xFFu))));
}

/* a character's glyph; text: U+FE0E followed, no colours */
static void put_char(aui_ctx *ctx, const aui_font *f, int font, uint32_t gid, int text, float px, float gx, float base,
                     aui_color c) {
    if (f->colr && !text) put_layers(ctx, f, font, gid, px, gx, base, c);
    else put_glyph(ctx, f, font, gid, px, gx, base, c);
}

/* lays out (and with draw, emits) a run in physical pixels; returns the physical advance.
 * max_w > 0: stop where the rest would not fit, leaving room for an ellipsis. */
static float run(aui_ctx *ctx, float x, float base, const char *s, int len, float px, aui_color c, int flags, int draw,
                 float max_w, int *cut) {
    int style = (flags & AUI_TEXT_MONO) ? AUI_FONT_MONO : AUI_FONT_UI, pos = 0;
    const aui_font *pf = style_font(ctx, style);
    float pen = x, tab = 0;
    if (cut) *cut = len;
    if (!pf) return 0;
    if (flags & AUI_TEXT_TNUM) tab = (float)pf->digit_adv * px / (float)pf->upem;
    while (pos < len) {
        uint32_t cp, gid, next;
        int font, n = aui_utf8_decode(s + pos, len - pos, &cp);
        const aui_font *f;
        float adv, off = 0;
        if (n <= 0) break;
        if (zero_width(cp)) {
            pos += n;
            continue;
        }
        next = selector_at(s, pos + n, len);
        if (cp == '\n' || cp == '\r' || cp == '\t') cp = ' ';
        if (!(f = char_font(ctx, style, cp, next, &font, &gid))) break;
        adv = (float)aui_ttf_advance(f, gid) * px / (float)f->upem;
        if (tab > 0 && cp >= '0' && cp <= '9') {
            off = (tab - adv) * 0.5f;
            adv = tab;
        }
        if (max_w > 0 && pen + adv - x > max_w) {
            if (cut) *cut = pos;
            break;
        }
        if (draw && cp != ' ') put_char(ctx, f, font, gid, next == 0xFE0E, px, pen + off, base, c);
        pen += adv;
        pos += n;
    }
    return pen - x;
}

static float baseline_of(aui_ctx *ctx, float top_phys, float px, float lh_phys, int flags) {
    const aui_font *f = style_font(ctx, (flags & AUI_TEXT_MONO) ? AUI_FONT_MONO : AUI_FONT_UI);
    float k, asc, desc;
    if (!f) return top_phys + px;
    k = px / (float)f->upem;
    asc = (float)f->ascender * k;
    desc = (float)-f->descender * k;
    return aui_roundf(top_phys + (lh_phys - (asc + desc)) * 0.5f + asc);
}

static int slen(const char *s, int len) {
    if (len >= 0) return len;
    {
        const char *h = strstr(s, "##"); /* "label##key": the key is not shown */
        return h ? (int)(h - s) : (int)strlen(s);
    }
}

float aui_text(aui_ctx *ctx, float x, float y, const char *s, int len, float size, aui_color c, int flags) {
    float px = S(ctx, size), lh = S(ctx, aui_line_height(ctx, size, flags));
    float base = baseline_of(ctx, aui_roundf(S(ctx, y)), px, lh, flags);
    return run(ctx, S(ctx, x), base, s, slen(s, len), px, c, flags, 1, 0, NULL) / ctx->scale;
}

float aui_text_width(aui_ctx *ctx, const char *s, int len, float size, int flags) {
    return run(ctx, 0, 0, s, slen(s, len), S(ctx, size), 0, flags, 0, 0, NULL) / ctx->scale;
}

void aui_text_box(aui_ctx *ctx, aui_rect r, const char *s, float size, aui_color c, int flags) {
    int len = slen(s, -1), cut;
    float px = S(ctx, size), lh = S(ctx, aui_line_height(ctx, size, flags)), w, x;
    float base = baseline_of(ctx, aui_roundf(S(ctx, r.y) + (S(ctx, r.h) - lh) * 0.5f), px, lh, flags);
    float bw = S(ctx, r.w);
    w = run(ctx, 0, 0, s, len, px, 0, flags, 0, 0, NULL);
    if (w > bw && (flags & AUI_TEXT_ELLIPSIS)) {
        static const char ell[] = "\xE2\x80\xA6";
        float ew = run(ctx, 0, 0, ell, 3, px, 0, flags, 0, 0, NULL);
        float used = run(ctx, 0, 0, s, len, px, 0, flags, 0, bw - ew, &cut);
        x = S(ctx, r.x);
        if ((flags & 3) == AUI_TEXT_RIGHT) x += bw - used - ew;
        run(ctx, x, base, s, cut, px, c, flags, 1, 0, NULL);
        run(ctx, x + used, base, ell, 3, px, c, flags & ~AUI_TEXT_TNUM, 1, 0, NULL);
        return;
    }
    x = S(ctx, r.x);
    if ((flags & 3) == AUI_TEXT_CENTER) x += aui_roundf((bw - w) * 0.5f);
    else if ((flags & 3) == AUI_TEXT_RIGHT) x += bw - w;
    run(ctx, x, base, s, len, px, c, flags, 1, 0, NULL);
}

/* ------------------------------------------------------------------ multi-line and rich text */

enum { SPAN_STRONG = 1, SPAN_HL = 2, SPAN_CODE = 4, SPAN_BOX = SPAN_HL | SPAN_CODE };
/* break classes: a space, a letter of a word, '\n'; else ideographic (breaks on both sides).
 * NOT_FIRST: closing punctuation, never a line's first; NOT_LAST: opening, never its last */
enum { BRK_SPACE = 1, BRK_WORD = 2, BRK_NL = 4, BRK_NOT_FIRST = 8, BRK_NOT_LAST = 16 };

typedef struct aui_atom {
    uint32_t cp;
    float w;                  /* advance, physical */
    uint8_t span, brk, vs, pad; /* vs: 1 U+FE0F follows, 2 U+FE0E */
} aui_atom;

static int brk_class(uint32_t cp) {
    static const uint16_t closing[] = {0xFF0C, 0x3002, 0x3001, 0xFF1B, 0xFF1A, 0xFF1F, 0xFF01, 0xFF09, 0x300B, 0x3011, 0x300D,
                                     0x300F, 0x201D};
    static const uint16_t opening[] = {0xFF08, 0x300A, 0x3010, 0x300C, 0x300E, 0x201C, 0x2018};
    size_t i;
    if (cp == ' ' || cp == '\t') return BRK_SPACE;
    if (cp < 0x80)
        return BRK_WORD | (cp && strchr(".,;:?!)]}%", (int)cp) ? BRK_NOT_FIRST : 0) | (cp && strchr("([{", (int)cp) ? BRK_NOT_LAST : 0);
    if (cp == 0x2019) return BRK_WORD | BRK_NOT_FIRST; /* also the apostrophe of "don't" */
    for (i = 0; i < sizeof closing / sizeof closing[0]; i++)
        if (cp == closing[i]) return BRK_NOT_FIRST;
    for (i = 0; i < sizeof opening / sizeof opening[0]; i++)
        if (cp == opening[i]) return BRK_NOT_LAST;
    if ((cp >= 0xC0 && cp < 0x250) || (cp >= 0x370 && cp < 0x530) || (cp >= 0x1E00 && cp < 0x1F00)) return BRK_WORD;
    return 0;
}

static int can_break(int a, int b) { /* between a character of class a and the next, of class b */
    if (b & BRK_SPACE) return 0;
    if (a & BRK_SPACE) return 1;
    if ((a & BRK_NOT_LAST) || (b & BRK_NOT_FIRST)) return 0;
    return !((a & BRK_WORD) && (b & BRK_WORD));
}

static int escapable(char ch) { return ch == '*' || ch == '=' || ch == '`' || ch == '\\'; }

/* where a span opened before p closes: the next "**" (kind '*'), "==" ('=') or "`", past
 * escapes and, for ** and ==, past code spans; -1: it does not */
static int span_close(const char *s, int len, int p, char kind) {
    while (p < len) {
        if (kind != '`' && s[p] == '\\' && p + 1 < len && escapable(s[p + 1])) {
            p += 2;
        } else if (s[p] == '`') {
            int q;
            if (kind == '`') return p;
            q = span_close(s, len, p + 1, '`');
            p = q < 0 ? p + 1 : q + 1;
        } else if (kind != '`' && s[p] == kind && p + 1 < len && s[p + 1] == kind) {
            return p;
        } else {
            p++;
        }
    }
    return -1;
}

/* s as atoms in ctx->atoms, the markers of rich text taken out; returns their count */
static int text_atoms(aui_ctx *ctx, const char *s, int len, int rich) {
    int pos = 0, n = 0, span = 0, ends[3] = {-1, -1, -1}; /* where strong, highlight, code close */
    aui_atom *a = aui_grow(ctx->atoms, &ctx->atom_cap, (size_t)len + 1, sizeof(aui_atom));
    if (!a) return 0;
    ctx->atoms = a;
    while (pos < len) {
        uint32_t cp;
        char ch = s[pos];
        int k;
        if (rich && (span & SPAN_CODE)) {
            if (pos == ends[2]) { /* nothing but the closing ` ends code: no markers, no escapes */
                span &= ~SPAN_CODE;
                pos++;
                continue;
            }
        } else if (rich && ch == '\\' && pos + 1 < len && escapable(s[pos + 1])) {
            pos++; /* the next character as itself */
        } else if (rich && (ch == '`' || ((ch == '*' || ch == '=') && pos + 1 < len && s[pos + 1] == ch))) {
            int bit = ch == '*' ? 0 : ch == '=' ? 1 : 2, w = bit == 2 ? 1 : 2, q;
            if (span & (1 << bit)) {
                if (pos == ends[bit]) {
                    span &= ~(1 << bit);
                    pos += w;
                    continue;
                }
            } else if ((q = span_close(s, len, pos + w, ch)) >= 0) {
                span |= 1 << bit;
                ends[bit] = q;
                pos += w;
                continue;
            }
        }
        k = aui_utf8_decode(s + pos, len - pos, &cp);
        if (k <= 0) break;
        pos += k;
        if (cp == '\r') { /* "\r\n" and a lone '\r' end a line as '\n' does */
            if (pos < len && s[pos] == '\n') pos++;
            cp = '\n';
        }
        if (zero_width(cp)) {
            if (n && (cp == 0xFE0F || cp == 0xFE0E)) a[n - 1].vs = cp == 0xFE0F ? 1 : 2;
            continue;
        }
        a[n].cp = cp;
        a[n].w = 0;
        a[n].span = (uint8_t)span;
        a[n].brk = (uint8_t)(cp == '\n' ? BRK_NL : brk_class(cp));
        a[n].vs = a[n].pad = 0;
        n++;
    }
    return n;
}

typedef struct layout {
    aui_ctx *ctx;
    const aui_atom *a;
    int n, flags;
    float px, max_w, pad_hl, pad_code; /* physical; max_w 0: no wrapping */
} layout;

/* the font, glyph, size and advance of an atom; off: where tabular digits put the glyph */
static float atom_glyph(const layout *L, const aui_atom *a, const aui_font **f, int *font, uint32_t *gid, float *px,
                        float *off) {
    int style = (a->span & SPAN_CODE) || (L->flags & AUI_TEXT_MONO) ? AUI_FONT_MONO : AUI_FONT_UI;
    uint32_t cp = (a->brk & BRK_SPACE) ? ' ' : a->cp;
    float adv;
    *px = (a->span & SPAN_CODE) ? L->px * 0.9f : L->px;
    *off = 0;
    *f = NULL;
    if (a->brk & BRK_NL) return 0;
    *f = char_font(L->ctx, style, cp, a->vs == 1 ? 0xFE0F : a->vs == 2 ? 0xFE0E : 0, font, gid);
    if (!*f) return 0;
    adv = (float)aui_ttf_advance(*f, *gid) * *px / (float)(*f)->upem;
    if ((L->flags & AUI_TEXT_TNUM) && cp >= '0' && cp <= '9') {
        const aui_font *pf = style_font(L->ctx, style);
        float tab = (float)pf->digit_adv * *px / (float)pf->upem;
        if (tab > 0) {
            *off = (tab - adv) * 0.5f;
            adv = tab;
        }
    }
    return adv;
}

static float pads(const layout *L, int bits) { return (bits & SPAN_HL ? L->pad_hl : 0) + (bits & SPAN_CODE ? L->pad_code : 0); }

/* the width of atoms [b, e) as a line: a capsule's padding where its span starts and ends */
static float line_width(const layout *L, int b, int e) {
    float w = 0;
    int i, prev = 0;
    for (i = b; i < e; i++) {
        int on = L->a[i].span & SPAN_BOX;
        w += pads(L, on ^ prev) + L->a[i].w;
        prev = on;
    }
    return w + pads(L, prev);
}

/* the line from atom b: its atoms [b, *e), trailing spaces left out, and where the next one
 * starts. Returns 0 at the end of the text, 1 after '\n', 2 when wrapped. */
static int next_line(const layout *L, int b, int *e, int *next) {
    const aui_atom *a = L->a;
    float acc = 0;
    int i, prev = 0, vis = b, brk = -1, brk_vis = b;
    for (i = b; i < L->n && !(a[i].brk & BRK_NL); i++) {
        int on = a[i].span & SPAN_BOX;
        if (vis > b && can_break(a[i - 1].brk, a[i].brk)) {
            brk = i;
            brk_vis = vis;
        }
        acc += pads(L, on ^ prev) + a[i].w;
        prev = on;
        if (a[i].brk & BRK_SPACE) continue; /* spaces may hang past the edge */
        if (L->max_w > 0 && vis > b && acc + pads(L, on) > L->max_w + 0.001f) {
            if (brk > b) { /* at the last break opportunity, never before a space: spaces end this line, hanging */
                *e = brk_vis;
                *next = brk;
                return 2;
            }
            /* none: a word wider than the line, cut where it overflows, keeping closing
             * punctuation off the next line's start and opening punctuation off this one's end */
            if (i - b >= 2 && ((a[i].brk & BRK_NOT_FIRST) || (a[i - 1].brk & BRK_NOT_LAST))) i--;
            *e = *next = i;
            return 2;
        }
        vis = i + 1;
    }
    *e = vis;
    *next = i < L->n ? i + 1 : i;
    return i < L->n;
}

typedef struct rich_colors { aui_color text, strong, hl_bg, hl_fg, code_bg, code_border, code_fg; } rich_colors;

static void capsule(aui_ctx *ctx, float x0, float x1, float top, float lh, float h, float radius, aui_color fill,
                    aui_color stroke) {
    aui_rect r;
    float s = ctx->scale;
    r.x = x0 / s;
    r.w = (x1 - x0) / s;
    r.y = (top + (lh - h) * 0.5f) / s;
    r.h = h / s;
    aui_draw_rect(ctx, r, radius, fill, stroke, stroke ? 1.0f : 0.0f);
}

/* draws atoms [b, e) from x on the line whose top is top (physical): the highlight capsules,
 * then the code capsules, then the text */
static void draw_line(const layout *L, int b, int e, float x, float top, float lh, const rich_colors *rc) {
    aui_ctx *ctx = L->ctx;
    float base = baseline_of(ctx, aui_roundf(top), L->px, lh, L->flags), pen, from[2] = {0, 0};
    int layer, i;
    for (layer = 0; layer < 3; layer++) {
        int prev = 0;
        if (layer < 2 && !(L->flags & AUI_TEXT_RICH)) continue;
        pen = x;
        for (i = b; i <= e; i++) {
            const aui_atom *a = &L->a[i];
            int on = i < e ? a->span & SPAN_BOX : 0, gone = prev & ~on, come = on & ~prev;
            if (gone & SPAN_CODE) { /* code sits inside a highlight: it closes first */
                pen += L->pad_code;
                if (layer == 1) capsule(ctx, from[1], pen, top, lh, L->px * 1.12f, 4, rc->code_bg, rc->code_border);
            }
            if (gone & SPAN_HL) {
                pen += L->pad_hl;
                if (layer == 0) capsule(ctx, from[0], pen, top, lh, L->px * 1.24f, 5, rc->hl_bg, 0);
            }
            if (i == e) break;
            if (come & SPAN_HL) {
                from[0] = pen;
                pen += L->pad_hl;
            }
            if (come & SPAN_CODE) {
                from[1] = pen;
                pen += L->pad_code;
            }
            if (layer == 2 && !(a->brk & BRK_SPACE)) {
                const aui_font *f;
                int font;
                uint32_t gid;
                float px, off;
                aui_color c = (a->span & SPAN_CODE) ? rc->code_fg : (a->span & SPAN_STRONG) ? rc->strong
                              : (a->span & SPAN_HL) ? rc->hl_fg : rc->text;
                atom_glyph(L, a, &f, &font, &gid, &px, &off);
                if (f) {
                    put_char(ctx, f, font, gid, a->vs == 2, px, pen + off, base, c);
                    if ((a->span & (SPAN_STRONG | SPAN_CODE)) == SPAN_STRONG) /* optical bold: once more, 0.45 to the right */
                        put_char(ctx, f, font, gid, a->vs == 2, px, pen + off + S(ctx, 0.45f), base, c);
                }
            }
            pen += a->w;
            prev = on;
        }
    }
}

/* the one layout of aui_text_measure and aui_text_wrap: measured first, then (draw) drawn */
static aui_text_metrics text_layout(aui_ctx *ctx, float x, float y, float max_w, const char *s, float size, aui_color c,
                                    int flags, const aui_rich_style *st, int draw) {
    aui_text_metrics m = {0, 0, 0};
    layout L;
    rich_colors rc;
    float lh = st && st->line_h > 0 ? st->line_h : aui_line_height(ctx, size, flags);
    float gap = st && st->para_gap > 0 ? st->para_gap : 0, box = 0;
    int i, pass;
    if (!ctx || !s || !*s || !style_font(ctx, (flags & AUI_TEXT_MONO) ? AUI_FONT_MONO : AUI_FONT_UI)) return m;
    L.ctx = ctx;
    L.flags = flags;
    L.px = S(ctx, size);
    L.max_w = max_w > 0 ? S(ctx, max_w) : 0;
    L.pad_hl = S(ctx, 3);
    L.pad_code = S(ctx, 4);
    L.n = text_atoms(ctx, s, (int)strlen(s), (flags & AUI_TEXT_RICH) != 0);
    L.a = ctx->atoms;
    for (i = 0; i < L.n; i++) {
        const aui_font *f;
        int font;
        uint32_t gid;
        float px, off;
        ctx->atoms[i].w = atom_glyph(&L, &ctx->atoms[i], &f, &font, &gid, &px, &off);
    }
    rc.text = st && st->text ? st->text : c;
    rc.strong = st && st->strong ? st->strong : rc.text;
    rc.hl_bg = st && st->hl_bg ? st->hl_bg : AUI_ALPHA(ctx->theme.accent, ctx->theme.dark ? 51 : 36);
    rc.hl_fg = st && st->hl_fg ? st->hl_fg : rc.text;
    rc.code_bg = st && st->code_bg ? st->code_bg : ctx->theme.tag;
    rc.code_border = st && st->code_border ? st->code_border : ctx->theme.line;
    rc.code_fg = st && st->code_fg ? st->code_fg : rc.text;
    for (pass = 0; pass <= draw; pass++) {
        int b = 0, e, next, r, k = 0, nls = 0;
        float widest = 0;
        do {
            float lw;
            r = next_line(&L, b, &e, &next);
            lw = line_width(&L, b, e);
            if (pass) {
                float px0 = S(ctx, x), top = S(ctx, y + (float)k * lh + (float)nls * gap), lhp = S(ctx, lh);
                if ((flags & 3) == AUI_TEXT_CENTER) px0 += aui_roundf((box - lw) * 0.5f);
                else if ((flags & 3) == AUI_TEXT_RIGHT) px0 += box - lw;
                if (visible(ctx, px0 - lhp, top - lhp, lw + 2 * lhp, 3 * lhp)) draw_line(&L, b, e, px0, top, lhp, &rc);
            }
            if (lw > widest) widest = lw;
            k++;
            nls += r == 1;
            b = next;
        } while (r);
        m.lines = k;
        m.w = widest / ctx->scale;
        m.h = (float)k * lh + (float)nls * gap;
        box = L.max_w > 0 ? L.max_w : widest;
    }
    return m;
}

aui_text_metrics aui_text_measure(aui_ctx *ctx, const char *s, float size, float max_w, int flags, const aui_rich_style *style) {
    return text_layout(ctx, 0, 0, max_w, s, size, 0, flags, style, 0);
}

float aui_text_wrap(aui_ctx *ctx, float x, float y, float max_w, const char *s, float size, aui_color c, int flags,
                    const aui_rich_style *style) {
    return text_layout(ctx, x, y, max_w, s, size, c, flags, style, 1).h;
}

/* ------------------------------------------------------------------ layout */

aui_rect aui_cut_top(aui_rect *r, float h) {
    aui_rect o = *r;
    if (h > r->h) h = r->h;
    o.h = h;
    r->y += h;
    r->h -= h;
    return o;
}

aui_rect aui_cut_bottom(aui_rect *r, float h) {
    aui_rect o = *r;
    if (h > r->h) h = r->h;
    o.y = r->y + r->h - h;
    o.h = h;
    r->h -= h;
    return o;
}

aui_rect aui_cut_left(aui_rect *r, float w) {
    aui_rect o = *r;
    if (w > r->w) w = r->w;
    o.w = w;
    r->x += w;
    r->w -= w;
    return o;
}

aui_rect aui_cut_right(aui_rect *r, float w) {
    aui_rect o = *r;
    if (w > r->w) w = r->w;
    o.x = r->x + r->w - w;
    o.w = w;
    r->w -= w;
    return o;
}

aui_rect aui_inset(aui_rect r, float dx, float dy) {
    r.x += dx;
    r.y += dy;
    r.w -= 2 * dx;
    r.h -= 2 * dy;
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    return r;
}

void aui_flex(aui_rect r, int dir, const float *sizes, int n, float gap, aui_rect *out) {
    float total = dir == AUI_ROW ? r.w : r.h, fixed = 0, weight = 0, pos;
    int i;
    for (i = 0; i < n; i++) {
        if (sizes[i] > 0) fixed += sizes[i];
        else weight += -sizes[i];
    }
    total -= fixed + gap * (float)(n > 0 ? n - 1 : 0);
    if (total < 0) total = 0;
    pos = dir == AUI_ROW ? r.x : r.y;
    for (i = 0; i < n; i++) {
        float sz = sizes[i] > 0 ? sizes[i] : (weight > 0 ? total * -sizes[i] / weight : 0);
        out[i] = r;
        if (dir == AUI_ROW) {
            out[i].x = pos;
            out[i].w = sz;
        } else {
            out[i].y = pos;
            out[i].h = sz;
        }
        pos += sz + gap;
    }
}

/* ------------------------------------------------------------------ widget plumbing */

aui_id aui_id_of(aui_ctx *ctx, const char *s) {
    (void)ctx;
    return aui_hash(s, strlen(s), 0x41554921u) | 1u;
}

static aui_id ptr_id(const void *p) { return aui_hash(&p, sizeof p, 0x50545221u) | 1u; }

static void focusable(aui_ctx *ctx, aui_id id) {
    if (ctx->nfocus < AUI_MAX_FOCUS) ctx->focus_order[ctx->nfocus++] = id;
}

static aui_rect phys(aui_ctx *ctx, aui_rect r) {
    r.x *= ctx->scale;
    r.y *= ctx->scale;
    r.w *= ctx->scale;
    r.h *= ctx->scale;
    return r;
}

static int overlap(aui_rect a, aui_rect b) { return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h; }

static void exclude_phys(aui_ctx *ctx, aui_rect p) {
    if (ctx->nexcl_build < AUI_EXCL_MAX && p.w > 0 && p.h > 0) ctx->excl_build[ctx->nexcl_build++] = p;
}

/* an interactive widget inside a declared title bar is excluded from it: clicks there are the
 * widget's, not a window move */
static void hit_widget(aui_ctx *ctx, aui_rect r) {
    aui_rect p;
    int i;
    if (!ctx->ndrag_build) return;
    p = phys(ctx, r);
    for (i = 0; i < ctx->ndrag_build; i++)
        if (overlap(p, ctx->drag_build[i])) {
            exclude_phys(ctx, p);
            return;
        }
}

/* hover, press, click; keyboard activation with Enter or Space when focused */
static int behave(aui_ctx *ctx, aui_id id, aui_rect r, int disabled, int *hover, int *held) {
    int h = !disabled && !ctx->blocked && aui_mouse_in(ctx, r) && (!ctx->active || ctx->active == id);
    int clicked = 0;
    if (!disabled) focusable(ctx, id);
    hit_widget(ctx, r);
    if (h) ctx->hot = id;
    if (h && ctx->pressed[AUI_MOUSE_LEFT]) {
        ctx->active = id;
        ctx->focus = id;
        ctx->focus_visible = 0;
    }
    if (ctx->active == id && ctx->released[AUI_MOUSE_LEFT] && h) clicked = 1;
    if (!disabled && ctx->focus == id && (aui_key_pressed(ctx, AUI_KEY_ENTER, 0) || aui_key_pressed(ctx, AUI_KEY_SPACE, 0)))
        clicked = 1;
    if (hover) *hover = h;
    if (held) *held = ctx->active == id && ctx->down[AUI_MOUSE_LEFT];
    if (h) ctx->cursor = AUI_CURSOR_HAND;
    if (clicked) follow_up(ctx);
    return clicked;
}

static void focus_ring(aui_ctx *ctx, aui_id id, aui_rect r, float radius) {
    if (ctx->focus == id && ctx->focus_visible)
        aui_draw_rect(ctx, aui_inset(r, -2, -2), radius + 2, 0, fade(ctx->theme.accent, 0.85f), 2);
}

/* ------------------------------------------------------------------ icons */

static int circle_pts(aui_vec2 *o, float cx, float cy, float r, int n) {
    int i;
    for (i = 0; i < n; i++) {
        float a = 2.0f * AUI_PI * (float)i / (float)n;
        o[i].x = cx + r * aui_cosf(a);
        o[i].y = cy + r * aui_sinf(a);
    }
    return n;
}

static void window_glyph(aui_ctx *ctx, int icon, aui_rect r, aui_color c, float sw) {
    aui_rect p = snap(ctx, r), q;
    float s = aui_roundf(AUI_MIN(p.w, p.h) * 10.0f / 16.0f), lw = (float)AUI_MAX(1, (int)aui_floorf(sw * ctx->scale + 0.25f));
    float x0 = p.x + aui_roundf((p.w - s) * 0.5f), y0 = p.y + aui_roundf((p.h - s) * 0.5f), d, rad[4];
    int k;
    if (s < 4) return;
    for (k = 0; k < 4; k++) rad[k] = aui_roundf(ctx->scale);
    switch (icon) {
    case AUI_ICON_MINIMIZE:
        q.x = x0;
        q.y = y0 + aui_roundf((s - lw) * 0.5f);
        q.w = s;
        q.h = lw;
        emit_rect(ctx, q, NULL, c, 0, 0);
        break;
    case AUI_ICON_MAXIMIZE:
        q.x = x0;
        q.y = y0;
        q.w = q.h = s;
        emit_rect(ctx, q, rad, 0, c, lw);
        break;
    default: /* restore: the front window, and the visible parts of the one behind it */
        d = AUI_MAX(2.0f, aui_roundf(s * 0.2f));
        q.x = x0;
        q.y = y0 + d;
        q.w = q.h = s - d;
        emit_rect(ctx, q, rad, 0, c, lw);
        q.x = x0 + d; q.y = y0; q.w = s - d; q.h = lw;            /* top */
        emit_rect(ctx, q, NULL, c, 0, 0);
        q.x = x0 + s - lw; q.y = y0 + lw; q.w = lw; q.h = s - d - lw; /* right */
        emit_rect(ctx, q, NULL, c, 0, 0);
        q.x = x0 + d; q.y = y0 + lw; q.w = lw; q.h = d - lw;       /* down to the front's top */
        emit_rect(ctx, q, NULL, c, 0, 0);
        q.x = x0 + s - d; q.y = y0 + s - d - lw; q.w = d - lw; q.h = lw; /* in from the front's right */
        emit_rect(ctx, q, NULL, c, 0, 0);
        break;
    }
}

/* the built-in icons are SVG paths (aui_svg.c); the window controls stay on whole pixels */
void aui_icon(aui_ctx *ctx, int icon, aui_rect r, aui_color c, float sw) {
    if (icon == AUI_ICON_MINIMIZE || icon == AUI_ICON_MAXIMIZE || icon == AUI_ICON_RESTORE)
        window_glyph(ctx, icon, r, c, sw > 0 ? sw : 1);
    else
        aui_icon_draw(ctx, icon, r, c, sw);
}

/* ------------------------------------------------------------------ buttons, tabs, badges */

#define UI_SIZE 13.0f
#define UI_SMALL 12.0f
#define RADIUS 6.0f

float aui_button_width(aui_ctx *ctx, const char *label) { return aui_text_width(ctx, label, -1, UI_SIZE, 0) + 28; }

static void button_colors(aui_ctx *ctx, int variant, int hover, int held, aui_color *bg, aui_color *fg, aui_color *bd) {
    const aui_theme *t = &ctx->theme;
    *bd = 0;
    switch (variant) {
    case AUI_BTN_PRIMARY:
    case AUI_BTN_DANGER: {
        aui_color base = variant == AUI_BTN_PRIMARY ? t->accent : t->red;
        *bg = held ? mix(base, t->ink, 0.18f) : hover ? mix(base, t->ink, 0.09f) : base;
        *fg = t->dark ? t->page : t->canvas;
        break;
    }
    case AUI_BTN_SECONDARY:
        *bg = held ? t->tag : hover ? t->hover : t->canvas;
        *fg = t->ink;
        *bd = hover ? mix(t->line, t->muted, 0.35f) : t->line;
        break;
    default:
        *bg = held ? t->tag : hover ? t->hover : 0;
        *fg = t->ink2;
        break;
    }
}

int aui_button(aui_ctx *ctx, aui_rect r, const char *label, int variant, int disabled) {
    aui_id id = aui_id_of(ctx, label);
    int hover, held, clicked = behave(ctx, id, r, disabled, &hover, &held);
    aui_color bg, fg, bd;
    button_colors(ctx, variant, hover, held, &bg, &fg, &bd);
    if (disabled) {
        bg = fade(bg, 0.45f);
        fg = fade(fg, 0.45f);
        bd = fade(bd, 0.45f);
    }
    aui_draw_rect(ctx, r, RADIUS, bg, bd, bd ? 1 : 0);
    aui_text_box(ctx, aui_inset(r, 8, 0), label, UI_SIZE, fg, AUI_TEXT_CENTER | AUI_TEXT_ELLIPSIS);
    focus_ring(ctx, id, r, RADIUS);
    return clicked;
}

int aui_icon_button(aui_ctx *ctx, aui_rect r, int icon, const char *idname, int variant, int disabled, int on) {
    aui_id id = aui_id_of(ctx, idname);
    int hover, held, clicked = behave(ctx, id, r, disabled, &hover, &held);
    aui_color bg, fg, bd;
    float is = AUI_MIN(r.w, r.h) * 0.56f;
    aui_rect ir;
    button_colors(ctx, variant, hover, held, &bg, &fg, &bd);
    if (on) {
        bg = hover ? mix(ctx->theme.tag, ctx->theme.accent, 0.16f) : mix(ctx->theme.tag, ctx->theme.accent, 0.1f);
        fg = ctx->theme.accent;
    }
    if (disabled) fg = fade(fg, 0.45f);
    aui_draw_rect(ctx, r, RADIUS, bg, bd, bd ? 1 : 0);
    ir.x = r.x + (r.w - is) * 0.5f;
    ir.y = r.y + (r.h - is) * 0.5f;
    ir.w = ir.h = is;
    aui_icon(ctx, icon, ir, fg, 0);
    focus_ring(ctx, id, r, RADIUS);
    return clicked;
}

float aui_tabs_width(aui_ctx *ctx, const char *const *labels, int n) {
    float w = 8;
    int i;
    for (i = 0; i < n; i++) w += aui_text_width(ctx, labels[i], -1, UI_SIZE, 0) + 28;
    return w;
}

int aui_tabs(aui_ctx *ctx, aui_rect r, const char *const *labels, int n, int *active) {
    const aui_theme *t = &ctx->theme;
    aui_id id = ptr_id(active);
    float x = r.x + 4;
    int i, changed = 0, old = *active;
    focusable(ctx, id);
    hit_widget(ctx, r);
    aui_draw_rect(ctx, r, RADIUS + 2, t->tag, t->line_soft, 1);
    for (i = 0; i < n; i++) {
        aui_rect s;
        int hover;
        s.x = x;
        s.y = r.y + 3;
        s.w = aui_text_width(ctx, labels[i], -1, UI_SIZE, 0) + 28;
        s.h = r.h - 6;
        hover = !ctx->blocked && aui_mouse_in(ctx, s) && !ctx->active;
        if (hover) ctx->cursor = AUI_CURSOR_HAND;
        if (hover && ctx->pressed[AUI_MOUSE_LEFT]) {
            *active = i;
            ctx->focus = id;
            ctx->focus_visible = 0;
            ctx->active = id;
        }
        if (i == *active) {
            aui_draw_rect(ctx, s, RADIUS, t->canvas, t->line, 1);
            aui_text_box(ctx, s, labels[i], UI_SIZE, t->ink, AUI_TEXT_CENTER);
        } else {
            if (hover) aui_draw_rect(ctx, s, RADIUS, t->hover, 0, 0);
            aui_text_box(ctx, s, labels[i], UI_SIZE, hover ? t->ink2 : t->muted, AUI_TEXT_CENTER);
        }
        x += s.w;
    }
    if (ctx->focus == id) {
        if (aui_key_pressed(ctx, AUI_KEY_LEFT, 0) && *active > 0) (*active)--;
        if (aui_key_pressed(ctx, AUI_KEY_RIGHT, 0) && *active < n - 1) (*active)++;
    }
    focus_ring(ctx, id, r, RADIUS + 2);
    changed = *active != old;
    if (changed) follow_up(ctx);
    return changed;
}

static void tone_colors(aui_ctx *ctx, int tone, aui_color *bg, aui_color *fg) {
    const aui_theme *t = &ctx->theme;
    switch (tone) {
    case AUI_TONE_ACCENT: *fg = t->accent; break;
    case AUI_TONE_GREEN: *fg = t->green; break;
    case AUI_TONE_RED: *fg = t->red; break;
    default: *fg = t->ink2; *bg = t->tag; return;
    }
    *bg = mix(t->tag, *fg, t->dark ? 0.16f : 0.11f);
}

float aui_badge_width(aui_ctx *ctx, const char *text, int flags) { return aui_text_width(ctx, text, -1, UI_SMALL, flags) + 16; }

void aui_badge(aui_ctx *ctx, aui_rect r, const char *text, int tone, int flags) {
    aui_color bg, fg;
    tone_colors(ctx, tone, &bg, &fg);
    aui_draw_rect(ctx, r, r.h * 0.5f, bg, 0, 0);
    aui_text_box(ctx, r, text, UI_SMALL, fg, AUI_TEXT_CENTER | (flags & (AUI_TEXT_MONO | AUI_TEXT_TNUM)));
}

/* ------------------------------------------------------------------ text editing */

void aui_edit_move(aui_input_state *st, int to, int select) {
    st->cursor = AUI_CLAMP(to, 0, st->len);
    if (!select) st->anchor = st->cursor;
}

static void sel_range(const aui_input_state *st, int *a, int *b) {
    *a = AUI_MIN(st->anchor, st->cursor);
    *b = AUI_MAX(st->anchor, st->cursor);
}

static void delete_range(aui_input_state *st, int a, int b) {
    if (b <= a) return;
    memmove(st->buf + a, st->buf + b, (size_t)(st->len - b) + 1);
    st->len -= b - a;
    st->cursor = st->anchor = a;
}

int aui_edit_insert(aui_input_state *st, const char *text, int n) {
    char tmp[512];
    int k = 0, pos = 0, a, b, room;
    /* well-formed UTF-8 only, no control characters */
    while (pos < n && k + 4 < (int)sizeof tmp) {
        uint32_t cp;
        int m = aui_utf8_decode(text + pos, n - pos, &cp);
        if (m <= 0) break;
        pos += m;
        if (cp < 0x20 || cp == 0x7F) continue;
        k += aui_utf8_encode(cp, tmp + k);
    }
    sel_range(st, &a, &b);
    delete_range(st, a, b);
    room = st->cap - 1 - st->len;
    if (k > room) { /* cut at a code point boundary */
        k = room;
        while (k > 0 && ((uint8_t)tmp[k] & 0xC0) == 0x80) k--;
    }
    if (k <= 0) return a != b;
    memmove(st->buf + st->cursor + k, st->buf + st->cursor, (size_t)(st->len - st->cursor) + 1);
    memcpy(st->buf + st->cursor, tmp, (size_t)k);
    st->len += k;
    st->cursor += k;
    st->anchor = st->cursor;
    return 1;
}

int aui_edit_delete(aui_input_state *st, int dir) {
    int a, b;
    sel_range(st, &a, &b);
    if (a != b) {
        delete_range(st, a, b);
        return 1;
    }
    if (dir < 0 && st->cursor > 0) {
        delete_range(st, aui_utf8_prev(st->buf, st->cursor), st->cursor);
        return 1;
    }
    if (dir > 0 && st->cursor < st->len) {
        delete_range(st, st->cursor, aui_utf8_next(st->buf, st->len, st->cursor));
        return 1;
    }
    return 0;
}

static int is_space_at(const aui_input_state *st, int pos) { return pos < st->len && st->buf[pos] == ' '; }

static int word_left(const aui_input_state *st, int pos) {
    while (pos > 0 && is_space_at(st, aui_utf8_prev(st->buf, pos))) pos = aui_utf8_prev(st->buf, pos);
    while (pos > 0 && !is_space_at(st, aui_utf8_prev(st->buf, pos))) pos = aui_utf8_prev(st->buf, pos);
    return pos;
}

static int word_right(const aui_input_state *st, int pos) {
    while (pos < st->len && !is_space_at(st, pos)) pos = aui_utf8_next(st->buf, st->len, pos);
    while (pos < st->len && is_space_at(st, pos)) pos = aui_utf8_next(st->buf, st->len, pos);
    return pos;
}

static void clip_set(aui_ctx *ctx, const char *s, int n) {
    char *c = malloc((size_t)n + 1);
    if (!c) return;
    memcpy(c, s, (size_t)n);
    c[n] = 0;
    if (ctx->clip_set) {
        ctx->clip_set(ctx->plat, c);
        free(c);
    } else {
        free(ctx->clip_local);
        ctx->clip_local = c;
    }
}

static char *clip_get(aui_ctx *ctx) {
    char *c;
    size_t n;
    if (ctx->clip_get) return ctx->clip_get(ctx->plat);
    if (!ctx->clip_local) return NULL;
    n = strlen(ctx->clip_local);
    c = malloc(n + 1);
    if (c) memcpy(c, ctx->clip_local, n + 1);
    return c;
}

/* byte offset nearest to physical x within the run */
static int hit_offset(aui_ctx *ctx, const char *s, int len, float px, float x) {
    int pos = 0, best = 0;
    float bestd = x < 0 ? -x : x;
    while (pos < len) {
        int next = aui_utf8_next(s, len, pos);
        float w = run(ctx, 0, 0, s, next, px, 0, 0, 0, 0, NULL), d = aui_absf(w - x);
        if (d < bestd) {
            bestd = d;
            best = next;
        }
        if (w > x) break;
        pos = next;
    }
    return best;
}

int aui_input(aui_ctx *ctx, aui_rect r, aui_input_state *st, const char *placeholder) {
    const aui_theme *t = &ctx->theme;
    aui_id id = ptr_id(st);
    int hover = !ctx->blocked && aui_mouse_in(ctx, r) && (!ctx->active || ctx->active == id), result = 0, i;
    int focused, a, b, search = (st->flags & AUI_INPUT_SEARCH) != 0;
    float px = S(ctx, UI_SIZE), lh = S(ctx, aui_line_height(ctx, UI_SIZE, 0)), cur_x, text_x0, inner_w, base;
    aui_rect inner = aui_inset(r, 10, 0), clear_r;
    if (st->len > st->cap - 1) st->len = st->cap - 1;
    if (st->cursor > st->len) st->cursor = st->len;
    if (st->anchor > st->len) st->anchor = st->len;
    focusable(ctx, id);
    hit_widget(ctx, r);
    if (search) {
        inner.x += 20;
        inner.w -= 20;
    }
    clear_r = r;
    clear_r.x = r.x + r.w - r.h;
    clear_r.w = r.h;
    if (search && st->len) inner.w -= r.h - 8;
    if (hover) ctx->cursor = AUI_CURSOR_IBEAM;
    /* clear button */
    if (search && st->len && !ctx->blocked && aui_mouse_in(ctx, clear_r)) {
        ctx->cursor = AUI_CURSOR_HAND;
        if (ctx->pressed[AUI_MOUSE_LEFT]) {
            st->len = st->cursor = st->anchor = 0;
            st->buf[0] = 0;
            ctx->focus = id;
            ctx->active = id;
            result |= AUI_INPUT_CHANGED;
            hover = 0;
        }
    }
    text_x0 = S(ctx, inner.x) - S(ctx, st->scroll);
    if (hover && ctx->pressed[AUI_MOUSE_LEFT]) {
        ctx->active = id;
        ctx->focus = id;
        ctx->focus_visible = 0;
        ctx->edit_time = ctx->time;
        if (ctx->clicks >= 2) {
            st->anchor = 0;
            st->cursor = st->len;
        } else {
            aui_edit_move(st, hit_offset(ctx, st->buf, st->len, px, ctx->mx - text_x0), (ctx->mods & AUI_MOD_SHIFT) != 0);
        }
    } else if (ctx->active == id && ctx->down[AUI_MOUSE_LEFT] && ctx->clicks < 2) {
        st->cursor = hit_offset(ctx, st->buf, st->len, px, ctx->mx - text_x0); /* drag selects */
    }
    focused = ctx->focus == id;
    if (focused) {
        for (i = 0; i < ctx->nkq; i++) {
            aui_keyev *e = &ctx->kq[i];
            int sh, ctrl;
            if (e->used) continue;
            if (e->type == AUI_KEV_TEXT) {
                if (aui_edit_insert(st, ctx->tq + e->off, e->len)) result |= AUI_INPUT_CHANGED;
                e->used = 1;
                ctx->edit_time = ctx->time;
                continue;
            }
            sh = (e->mods & AUI_MOD_SHIFT) != 0;
            ctrl = (e->mods & AUI_MOD_CTRL) != 0;
            e->used = 1;
            ctx->edit_time = ctx->time;
            sel_range(st, &a, &b);
            switch (e->key) {
            case AUI_KEY_LEFT:
                if (!sh && a != b) aui_edit_move(st, a, 0);
                else aui_edit_move(st, ctrl ? word_left(st, st->cursor) : aui_utf8_prev(st->buf, st->cursor), sh);
                break;
            case AUI_KEY_RIGHT:
                if (!sh && a != b) aui_edit_move(st, b, 0);
                else aui_edit_move(st, ctrl ? word_right(st, st->cursor) : aui_utf8_next(st->buf, st->len, st->cursor), sh);
                break;
            case AUI_KEY_HOME: aui_edit_move(st, 0, sh); break;
            case AUI_KEY_END: aui_edit_move(st, st->len, sh); break;
            case AUI_KEY_BACKSPACE: if (aui_edit_delete(st, -1)) result |= AUI_INPUT_CHANGED; break;
            case AUI_KEY_DELETE: if (aui_edit_delete(st, 1)) result |= AUI_INPUT_CHANGED; break;
            case AUI_KEY_ENTER: result |= AUI_INPUT_SUBMIT; break;
            case AUI_KEY_ESCAPE:
                if (search && st->len) {
                    st->len = st->cursor = st->anchor = 0;
                    st->buf[0] = 0;
                    result |= AUI_INPUT_CHANGED;
                } else {
                    ctx->focus = 0;
                }
                break;
            default:
                if (ctrl && e->key == AUI_KEY_A) {
                    st->anchor = 0;
                    st->cursor = st->len;
                } else if (ctrl && (e->key == AUI_KEY_C || e->key == AUI_KEY_X)) {
                    if (b > a) clip_set(ctx, st->buf + a, b - a);
                    if (e->key == AUI_KEY_X && b > a && aui_edit_delete(st, 0)) result |= AUI_INPUT_CHANGED;
                } else if (ctrl && e->key == AUI_KEY_V) {
                    char *c = clip_get(ctx);
                    if (c) {
                        if (aui_edit_insert(st, c, (int)strlen(c))) result |= AUI_INPUT_CHANGED;
                        free(c);
                    }
                } else {
                    e->used = 0; /* not ours: Tab, F keys, shortcuts */
                }
                break;
            }
        }
    }
    /* draw */
    aui_draw_rect(ctx, r, RADIUS, t->canvas, focused ? t->accent : (hover ? mix(t->line, t->muted, 0.35f) : t->line), 1);
    if (search) {
        aui_rect ir;
        ir.x = r.x + 9;
        ir.y = r.y + (r.h - 15) * 0.5f;
        ir.w = ir.h = 15;
        aui_icon(ctx, AUI_ICON_SEARCH, ir, focused ? t->accent : t->muted, 0);
        if (st->len) {
            aui_rect cr = aui_inset(clear_r, (clear_r.w - 13) * 0.5f, (clear_r.h - 13) * 0.5f);
            aui_icon(ctx, AUI_ICON_CLOSE, cr, aui_mouse_in(ctx, clear_r) ? t->ink : t->muted, 0);
        }
    }
    inner_w = S(ctx, inner.w);
    base = baseline_of(ctx, aui_roundf(S(ctx, r.y) + (S(ctx, r.h) - lh) * 0.5f), px, lh, 0);
    /* keep the caret (and the composition) in view */
    cur_x = run(ctx, 0, 0, st->buf, st->cursor, px, 0, 0, 0, 0, NULL);
    if (focused && ctx->ime[0]) cur_x += run(ctx, 0, 0, ctx->ime, (int)strlen(ctx->ime), px, 0, 0, 0, 0, NULL);
    if (cur_x - S(ctx, st->scroll) > inner_w - 2) st->scroll = (cur_x - inner_w + 2) / ctx->scale;
    if (cur_x - S(ctx, st->scroll) < 0) st->scroll = cur_x / ctx->scale;
    if (st->scroll < 0) st->scroll = 0;
    text_x0 = S(ctx, inner.x) - S(ctx, st->scroll);
    aui_push_clip(ctx, aui_inset(inner, -1, 1));
    sel_range(st, &a, &b);
    if (focused && b > a) {
        float x0 = run(ctx, 0, 0, st->buf, a, px, 0, 0, 0, 0, NULL), x1 = run(ctx, 0, 0, st->buf, b, px, 0, 0, 0, 0, NULL);
        aui_rect sr;
        sr.x = text_x0 + x0;
        sr.y = aui_roundf(S(ctx, r.y) + (S(ctx, r.h) - lh) * 0.5f);
        sr.w = x1 - x0;
        sr.h = lh;
        emit_rect(ctx, sr, NULL, fade(t->accent, t->dark ? 0.38f : 0.22f), 0, 0);
    }
    if (st->len == 0 && !(focused && ctx->ime[0]) && placeholder)
        run(ctx, text_x0, base, placeholder, slen(placeholder, -1), px, t->muted, 0, 1, 0, NULL);
    if (focused && ctx->ime[0]) { /* text before the caret, the composition underlined, the rest */
        float x = text_x0, cw;
        int il = (int)strlen(ctx->ime);
        aui_rect ul;
        x += run(ctx, x, base, st->buf, st->cursor, px, t->ink, 0, 1, 0, NULL);
        cw = run(ctx, x, base, ctx->ime, il, px, t->accent, 0, 1, 0, NULL);
        ul.x = x;
        ul.y = base + aui_roundf(px * 0.18f);
        ul.w = cw;
        ul.h = (float)hair(ctx);
        emit_rect(ctx, ul, NULL, t->accent, 0, 0);
        run(ctx, x + cw, base, st->buf + st->cursor, st->len - st->cursor, px, t->ink, 0, 1, 0, NULL);
        cur_x = x - text_x0 + run(ctx, 0, 0, ctx->ime, ctx->ime_cursor, px, 0, 0, 0, 0, NULL);
    } else {
        run(ctx, text_x0, base, st->buf, st->len, px, t->ink, 0, 1, 0, NULL);
    }
    if (focused) {
        double ph = ctx->time - ctx->edit_time, cyc = ph - (double)(long)(ph / 1.06) * 1.06;
        aui_rect cr;
        cr.x = aui_roundf(text_x0 + cur_x);
        cr.y = aui_roundf(S(ctx, r.y) + (S(ctx, r.h) - px * 1.25f) * 0.5f);
        cr.w = (float)hair(ctx);
        cr.h = aui_roundf(px * 1.25f);
        if (cyc < 0.53 || ctx->ime[0]) emit_rect(ctx, cr, NULL, t->accent, 0, 0);
        aui_request_frame(ctx, cyc < 0.53 ? 0.53 - cyc : 1.06 - cyc);
        ctx->ime_want = 1;
        ctx->ime_caret.x = (int32_t)cr.x;
        ctx->ime_caret.y = (int32_t)cr.y;
        ctx->ime_caret.w = (int32_t)cr.w;
        ctx->ime_caret.h = (int32_t)cr.h;
    }
    aui_pop_clip(ctx);
    focus_ring(ctx, id, r, RADIUS);
    if (result) follow_up(ctx);
    return result;
}

/* ------------------------------------------------------------------ virtual table */

void aui_vtable_init(aui_vtable_state *st) {
    memset(st, 0, sizeof *st);
    st->sel = -1;
    st->sort_col = -1;
    st->drag_col = -1;
    st->hover_row = -1;
}

static float col_width(const aui_vtable_state *st, const aui_vtable_desc *d, int i) {
    float w = st->col_w[i] > 0 ? st->col_w[i] : d->cols[i].width;
    return AUI_MAX(w, d->cols[i].min_width > 0 ? d->cols[i].min_width : 24);
}

int aui_vtable(aui_ctx *ctx, aui_rect r, aui_vtable_state *st, const aui_vtable_desc *d, aui_vtable_result *res) {
    const aui_theme *t = &ctx->theme;
    aui_id id = ptr_id(st);
    float rh = d->row_height > 0 ? d->row_height : 28, hh = 32, sbw = 10, content, view_h, max_scroll, y;
    float colx[AUI_VT_MAX_COLS + 1];
    aui_rect head, body, sb;
    int ncols = AUI_MIN(d->ncols, AUI_VT_MAX_COLS), i, row, first, last, events = 0, ev_row = -1, ev_col = -1;
    int body_hover, page;
    aui_vec2 m = aui_mouse(ctx);
    char buf[256];
    focusable(ctx, id);
    head = r;
    head.h = hh;
    body = r;
    body.y += hh;
    body.h -= hh;
    sb = body;
    sb.x = body.x + body.w - sbw;
    sb.w = sbw;
    body.w -= sbw;
    view_h = body.h;
    content = rh * (float)d->rows;
    max_scroll = AUI_MAX(0, content - view_h);
    page = (int)(view_h / rh);
    /* columns: the last one takes what is left */
    colx[0] = r.x;
    for (i = 0; i < ncols; i++) colx[i + 1] = colx[i] + col_width(st, d, i);
    if (ncols > 0 && colx[ncols] < body.x + body.w) colx[ncols] = body.x + body.w;
    body_hover = !ctx->blocked && aui_mouse_in(ctx, body) && (!ctx->active || ctx->active == id);
    /* header: sort clicks and column resizing */
    for (i = 0; i < ncols; i++) {
        aui_rect hc, grip;
        int hov;
        hc.x = colx[i];
        hc.y = head.y;
        hc.w = colx[i + 1] - colx[i];
        hc.h = hh;
        grip = hc;
        grip.x = colx[i + 1] - 4;
        grip.w = 8;
        if (i < ncols - 1 && !ctx->blocked && aui_mouse_in(ctx, grip) && (!ctx->active || ctx->active == id)) {
            ctx->cursor = AUI_CURSOR_HRESIZE;
            if (ctx->pressed[AUI_MOUSE_LEFT]) {
                st->drag_col = i;
                st->drag_x0 = m.x;
                st->drag_w0 = col_width(st, d, i);
                ctx->active = id;
                ctx->focus = id;
            }
            continue;
        }
        hov = !ctx->blocked && aui_mouse_in(ctx, hc) && (!ctx->active || ctx->active == id) && st->drag_col < 0;
        if (hov) ctx->cursor = AUI_CURSOR_HAND;
        if (hov && ctx->pressed[AUI_MOUSE_LEFT]) {
            if (st->sort_col == i) st->sort_desc = !st->sort_desc;
            else {
                st->sort_col = i;
                st->sort_desc = 0;
            }
            events |= AUI_VT_SORT;
            ev_col = i;
            ctx->active = id;
            ctx->focus = id;
            ctx->focus_visible = 0;
        }
    }
    if (st->drag_col >= 0) {
        if (ctx->down[AUI_MOUSE_LEFT] && ctx->active == id) {
            float mn = d->cols[st->drag_col].min_width > 0 ? d->cols[st->drag_col].min_width : 24;
            st->col_w[st->drag_col] = AUI_MAX(mn, st->drag_w0 + (m.x - st->drag_x0));
            ctx->cursor = AUI_CURSOR_HRESIZE;
            colx[0] = r.x;
            for (i = 0; i < ncols; i++) colx[i + 1] = colx[i] + col_width(st, d, i);
            if (ncols > 0 && colx[ncols] < body.x + body.w) colx[ncols] = body.x + body.w;
        } else {
            st->drag_col = -1;
        }
    }
    /* scrollbar */
    {
        float th = content > 0 ? AUI_MAX(28, view_h * view_h / AUI_MAX(content, 1)) : view_h, ty;
        int sb_hover = !ctx->blocked && aui_mouse_in(ctx, sb) && (!ctx->active || ctx->active == id);
        if (th > view_h) th = view_h;
        ty = sb.y + (max_scroll > 0 ? (view_h - th) * st->scroll / max_scroll : 0);
        if (sb_hover && ctx->pressed[AUI_MOUSE_LEFT] && max_scroll > 0) {
            ctx->active = id;
            if (m.y >= ty && m.y < ty + th) {
                st->drag_thumb = 1;
                st->drag_y0 = m.y;
                st->drag_scroll0 = st->scroll;
            } else { /* a page towards the click */
                st->scroll_target += m.y < ty ? -view_h : view_h;
            }
        }
        if (st->drag_thumb) {
            if (ctx->down[AUI_MOUSE_LEFT] && ctx->active == id && view_h > th) {
                st->scroll = st->scroll_target = st->drag_scroll0 + (m.y - st->drag_y0) * max_scroll / (view_h - th);
            } else {
                st->drag_thumb = 0;
            }
        }
    }
    /* wheel: three rows a notch, eased */
    if (body_hover && ctx->wheel_y != 0) st->scroll_target -= ctx->wheel_y * rh * 3;
    st->scroll_target = AUI_CLAMP(st->scroll_target, 0, max_scroll);
    {
        float dt = (float)(ctx->time - ctx->last_time), k = dt > 0 ? AUI_MIN(1.0f, dt * 18.0f) : 1.0f;
        float diff = st->scroll_target - st->scroll;
        if (aui_absf(diff) < 0.5f || st->drag_thumb) st->scroll = st->scroll_target;
        else {
            st->scroll += diff * k;
            aui_request_frame(ctx, 1.0 / 60.0);
        }
    }
    st->scroll = AUI_CLAMP(st->scroll, 0, max_scroll);
    /* keyboard */
    if (ctx->focus == id && d->rows > 0) {
        int sel = st->sel, moved = 0;
        if (aui_key_pressed(ctx, AUI_KEY_DOWN, 0)) { sel = sel < 0 ? 0 : sel + 1; moved = 1; }
        if (aui_key_pressed(ctx, AUI_KEY_UP, 0)) { sel = sel < 0 ? 0 : sel - 1; moved = 1; }
        if (aui_key_pressed(ctx, AUI_KEY_PAGEDOWN, 0)) { sel = (sel < 0 ? 0 : sel) + page; moved = 1; }
        if (aui_key_pressed(ctx, AUI_KEY_PAGEUP, 0)) { sel = (sel < 0 ? 0 : sel) - page; moved = 1; }
        if (aui_key_pressed(ctx, AUI_KEY_HOME, 0)) { sel = 0; moved = 1; }
        if (aui_key_pressed(ctx, AUI_KEY_END, 0)) { sel = d->rows - 1; moved = 1; }
        if (moved) {
            sel = AUI_CLAMP(sel, 0, d->rows - 1);
            st->sel = sel;
            events |= AUI_VT_SELECT;
            ev_row = sel;
            if ((float)sel * rh < st->scroll_target) st->scroll_target = (float)sel * rh;
            if ((float)(sel + 1) * rh > st->scroll_target + view_h) st->scroll_target = (float)(sel + 1) * rh - view_h;
            st->scroll_target = AUI_CLAMP(st->scroll_target, 0, max_scroll);
        }
        if (st->sel >= 0 && st->sel < d->rows && d->row_info) {
            aui_vtable_row info;
            memset(&info, 0, sizeof info);
            d->row_info(d->user, st->sel, &info);
            if (info.has_children && ((aui_key_pressed(ctx, AUI_KEY_RIGHT, 0) && !info.expanded) ||
                                      (aui_key_pressed(ctx, AUI_KEY_LEFT, 0) && info.expanded))) {
                events |= AUI_VT_TOGGLE;
                ev_row = st->sel;
            }
        }
        if (st->sel >= 0 && aui_key_pressed(ctx, AUI_KEY_ENTER, 0)) {
            events |= AUI_VT_ACTIVATE;
            ev_row = st->sel;
        }
    }
    /* body hit testing */
    st->hover_row = -1;
    if (body_hover && st->drag_col < 0 && !st->drag_thumb) {
        row = (int)((m.y - body.y + st->scroll) / rh);
        if (row >= 0 && row < d->rows) {
            st->hover_row = row;
            if (ctx->pressed[AUI_MOUSE_LEFT] || ctx->pressed[AUI_MOUSE_RIGHT]) {
                aui_vtable_row info;
                int right = ctx->pressed[AUI_MOUSE_RIGHT];
                memset(&info, 0, sizeof info);
                if (d->row_info) d->row_info(d->user, row, &info);
                st->sel = row;
                ev_row = row;
                events |= AUI_VT_SELECT;
                ctx->active = id;
                ctx->focus = id;
                ctx->focus_visible = 0;
                if (right) events |= AUI_VT_CONTEXT;
                else if (info.has_children && m.x >= colx[0] + 6 + (float)info.depth * 16 &&
                         m.x < colx[0] + 6 + (float)info.depth * 16 + 18)
                    events |= AUI_VT_TOGGLE;
                else if (ctx->clicks >= 2)
                    events |= AUI_VT_ACTIVATE;
                for (i = 0; i < ncols; i++)
                    if (m.x >= colx[i] && m.x < colx[i + 1]) ev_col = i;
            }
        }
    }
    /* draw: header */
    aui_push_clip(ctx, r);
    {
        float rad[4] = {RADIUS, RADIUS, 0, 0};
        aui_draw_rect4(ctx, head, rad, t->tag, 0, 0);
    }
    aui_draw_line(ctx, r.x, head.y + hh - 0.5f, r.x + r.w, head.y + hh - 0.5f, 1, t->line);
    for (i = 0; i < ncols; i++) {
        aui_rect hc;
        int flags = d->cols[i].flags & AUI_TEXT_RIGHT, sorted = st->sort_col == i;
        hc.x = colx[i] + 12;
        hc.y = head.y;
        hc.w = colx[i + 1] - colx[i] - 24;
        hc.h = hh;
        if (sorted) {
            aui_rect ir;
            float tw = aui_text_width(ctx, d->cols[i].title, -1, UI_SMALL, 0);
            ir.w = ir.h = 12;
            ir.y = head.y + (hh - 12) * 0.5f;
            ir.x = flags ? hc.x + hc.w - tw - 15 : hc.x + tw + 3;
            aui_icon(ctx, st->sort_desc ? AUI_ICON_SORT_DOWN : AUI_ICON_SORT_UP, ir, t->accent, 0);
        }
        aui_text_box(ctx, hc, d->cols[i].title, UI_SMALL, sorted ? t->ink : t->muted, flags | AUI_TEXT_ELLIPSIS);
        if (i < ncols - 1) aui_draw_line(ctx, colx[i + 1], head.y + 8, colx[i + 1], head.y + hh - 8, 1, t->line);
    }
    /* body rows */
    aui_push_clip(ctx, body);
    first = (int)(st->scroll / rh);
    last = AUI_MIN(d->rows, (int)((st->scroll + view_h) / rh) + 1);
    for (row = first; row < last; row++) {
        aui_rect rr;
        aui_vtable_row info;
        y = body.y + (float)row * rh - st->scroll;
        rr.x = body.x;
        rr.y = y;
        rr.w = body.w;
        rr.h = rh;
        if (row == st->sel) aui_draw_rect(ctx, rr, 0, mix(t->canvas, t->accent, t->dark ? 0.16f : 0.1f), 0, 0);
        else if (row == st->hover_row) aui_draw_rect(ctx, rr, 0, t->hover, 0, 0);
        aui_draw_line(ctx, body.x, y + rh - 0.5f, body.x + body.w, y + rh - 0.5f, 1, t->line_soft);
        memset(&info, 0, sizeof info);
        if (d->row_info) d->row_info(d->user, row, &info);
        for (i = 0; i < ncols; i++) {
            aui_rect cr;
            aui_color col;
            int tone, flags = d->cols[i].flags & (AUI_TEXT_RIGHT | AUI_TEXT_MONO | AUI_TEXT_TNUM);
            cr.x = colx[i] + 12;
            cr.y = y;
            cr.w = colx[i + 1] - colx[i] - 24;
            cr.h = rh;
            if (i == 0) {
                float ind = (float)info.depth * 16;
                if (info.has_children) {
                    aui_rect ir;
                    ir.x = colx[0] + 6 + ind;
                    ir.y = y + (rh - 14) * 0.5f;
                    ir.w = ir.h = 14;
                    aui_icon(ctx, info.expanded ? AUI_ICON_CHEVRON_DOWN : AUI_ICON_CHEVRON_RIGHT, ir, t->muted, 0);
                }
                cr.x += ind + 14;
                cr.w -= ind + 14;
            }
            buf[0] = 0;
            tone = d->cell ? d->cell(d->user, row, i, buf, (int)sizeof buf) : 0;
            col = tone == AUI_TONE_ACCENT ? t->accent : tone == AUI_TONE_GREEN ? t->green : tone == AUI_TONE_RED ? t->red
                  : i == 0 ? t->ink : t->ink2;
            if (cr.w > 4) aui_text_box(ctx, cr, buf, UI_SIZE, col, flags | AUI_TEXT_ELLIPSIS);
        }
    }
    aui_pop_clip(ctx);
    /* scrollbar */
    if (max_scroll > 0) {
        float th = AUI_MAX(28, view_h * view_h / content), ty;
        aui_rect thumb;
        if (th > view_h) th = view_h;
        ty = sb.y + (view_h - th) * st->scroll / max_scroll;
        thumb.x = sb.x + 2;
        thumb.y = ty + 2;
        thumb.w = sb.w - 4;
        thumb.h = th - 4;
        aui_draw_rect(ctx, thumb, 3, st->drag_thumb ? t->muted : mix(t->line, t->muted, aui_mouse_in(ctx, sb) ? 0.5f : 0.1f), 0, 0);
    }
    aui_pop_clip(ctx);
    aui_draw_rect(ctx, r, RADIUS, 0, t->line, 1);
    focus_ring(ctx, id, r, RADIUS);
    if (res) {
        res->events = events;
        res->row = ev_row;
        res->col = ev_col;
    }
    if (events) follow_up(ctx);
    return events;
}

/* ------------------------------------------------------------------ sparkline */

void aui_sparkline(aui_ctx *ctx, aui_rect r, const float *values, int count, int head, float vmin, float vmax,
                   aui_color color, const char *label, const char *readout) {
    const aui_theme *t = &ctx->theme;
    aui_rect top = aui_cut_top(&r, 24), plot = aui_inset(r, 0, 4);
    aui_vec2 pts[514];
    int n = AUI_MIN(count, 512), i, k = 0;
    float span = vmax - vmin > 1e-6f ? vmax - vmin : 1;
    if (label) aui_text_box(ctx, top, label, UI_SMALL, t->muted, AUI_TEXT_LEFT);
    if (readout) aui_text_box(ctx, top, readout, 15, t->ink, AUI_TEXT_RIGHT | AUI_TEXT_TNUM);
    aui_draw_line(ctx, plot.x, plot.y, plot.x + plot.w, plot.y, 1, t->line_soft);
    aui_draw_line(ctx, plot.x, plot.y + plot.h * 0.5f, plot.x + plot.w, plot.y + plot.h * 0.5f, 1, t->line_soft);
    aui_draw_line(ctx, plot.x, plot.y + plot.h, plot.x + plot.w, plot.y + plot.h, 1, t->line);
    if (n < 2) return;
    for (i = 0; i < n; i++) {
        float v = values[((head + count - n + i) % count + count) % count];
        v = AUI_CLAMP((v - vmin) / span, 0.0f, 1.0f);
        pts[k].x = plot.x + plot.w * (float)i / (float)(n - 1);
        pts[k++].y = plot.y + plot.h * (1.0f - v);
    }
    aui_push_clip(ctx, aui_inset(plot, -3, -3));
    pts[k].x = pts[k - 1].x;
    pts[k].y = plot.y + plot.h;
    pts[k + 1].x = pts[0].x;
    pts[k + 1].y = plot.y + plot.h;
    aui_draw_path(ctx, pts, k + 2, 0, fade(color, t->dark ? 0.2f : 0.14f), AUI_PATH_FILL | AUI_PATH_CLOSED);
    aui_draw_path(ctx, pts, k, 1.6f, color, AUI_PATH_STROKE);
    {
        aui_vec2 dot[24];
        int m = circle_pts(dot, pts[k - 1].x, pts[k - 1].y, 3.2f, 24);
        aui_draw_path(ctx, dot, m, 0, color, AUI_PATH_FILL | AUI_PATH_CLOSED);
    }
    aui_pop_clip(ctx);
}

/* ------------------------------------------------------------------ image viewport */

void aui_imageview_init(aui_imageview_state *st) {
    memset(st, 0, sizeof *st);
    st->zoom = 1;
    st->fit = 1;
}

/* zoom around the view point (ax, ay), physical pixels relative to the view's centre */
void aui_imageview_zoom(aui_imageview_state *st, aui_rect r, const aui_image *img, float zoom, float ax, float ay) {
    float ix, iy;
    (void)r;
    (void)img;
    zoom = AUI_CLAMP(zoom, 0.1f, 16.0f);
    ix = st->pan_x + ax / st->zoom;
    iy = st->pan_y + ay / st->zoom;
    st->zoom = zoom;
    st->pan_x = ix - ax / zoom;
    st->pan_y = iy - ay / zoom;
    st->fit = 0;
}

void aui_imageview(aui_ctx *ctx, aui_rect r, aui_imageview_state *st, const aui_image *levels, int nlevels) {
    static const uint8_t checker_l[16] = {0xFF, 0xFF, 0xFF, 0xFF, 0xE6, 0xE3, 0xDD, 0xFF, 0xE6, 0xE3, 0xDD, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    static const uint8_t checker_d[16] = {0x2A, 0x2D, 0x31, 0xFF, 0x1E, 0x21, 0x25, 0xFF, 0x1E, 0x21, 0x25, 0xFF, 0x2A, 0x2D, 0x31, 0xFF};
    const aui_theme *t = &ctx->theme;
    const aui_image *img = nlevels > 0 ? &levels[0] : NULL;
    aui_id id = ptr_id(st);
    aui_rect pr = snap(ctx, r), src;
    float cx = pr.x + pr.w * 0.5f, cy = pr.y + pr.h * 0.5f, dw, dh, dx, dy;
    int hover = !ctx->blocked && aui_mouse_in(ctx, r) && (!ctx->active || ctx->active == id), lv = 0;
    aui_image chk;
    char buf[48];
    focusable(ctx, id);
    if (!img || img->w <= 0 || img->h <= 0) return;
    if (st->zoom <= 0) aui_imageview_init(st);
    if (st->fit) {
        st->zoom = AUI_CLAMP(AUI_MIN((pr.w - 32) / (float)img->w, (pr.h - 32) / (float)img->h), 0.1f, 16.0f);
        st->pan_x = (float)img->w * 0.5f;
        st->pan_y = (float)img->h * 0.5f;
    }
    if (hover) {
        ctx->cursor = st->dragging ? AUI_CURSOR_MOVE : AUI_CURSOR_HAND;
        if (ctx->wheel_y != 0) {
            /* 18 % a whole notch; a trackpad's fraction of a notch zooms by that fraction of
             * it, not by a whole step; at most 16 notches a frame */
            float z = st->zoom, steps = aui_absf(ctx->wheel_y), frac;
            int up = ctx->wheel_y > 0, whole, k;
            if (!(steps < 16.0f)) steps = 16.0f;
            whole = (int)steps;
            frac = steps - (float)whole;
            for (k = 0; k < whole; k++) z = up ? z * 1.18f : z / 1.18f;
            if (frac > 0.0f) z = up ? z * (1.0f + 0.18f * frac) : z / (1.0f + 0.18f * frac);
            aui_imageview_zoom(st, r, img, z, ctx->mx - cx, ctx->my - cy);
        }
        if (ctx->pressed[AUI_MOUSE_LEFT]) {
            st->dragging = 1;
            st->drag_x = ctx->mx;
            st->drag_y = ctx->my;
            ctx->active = id;
            ctx->focus = id;
            ctx->focus_visible = 0;
        }
    }
    if (st->dragging) {
        if (ctx->down[AUI_MOUSE_LEFT] && ctx->active == id) {
            st->pan_x -= (ctx->mx - st->drag_x) / st->zoom;
            st->pan_y -= (ctx->my - st->drag_y) / st->zoom;
            st->drag_x = ctx->mx;
            st->drag_y = ctx->my;
            st->fit = 0;
            ctx->cursor = AUI_CURSOR_MOVE;
        } else {
            st->dragging = 0;
        }
    }
    if (hover || ctx->focus == id) {
        if (aui_key_pressed(ctx, AUI_KEY_F, 0)) st->fit = 1;
        if (aui_key_pressed(ctx, AUI_KEY_1, 0)) aui_imageview_zoom(st, r, img, 1.0f, 0, 0);
        if (aui_key_pressed(ctx, AUI_KEY_PLUS, 0) || aui_key_pressed(ctx, AUI_KEY_PLUS, AUI_MOD_SHIFT))
            aui_imageview_zoom(st, r, img, st->zoom * 1.25f, 0, 0);
        if (aui_key_pressed(ctx, AUI_KEY_MINUS, 0)) aui_imageview_zoom(st, r, img, st->zoom / 1.25f, 0, 0);
    }
    /* draw */
    aui_draw_rect(ctx, r, RADIUS, t->canvas, t->line, 1);
    aui_push_clip(ctx, aui_inset(r, 1, 1));
    dw = (float)img->w * st->zoom;
    dh = (float)img->h * st->zoom;
    dx = cx - st->pan_x * st->zoom;
    dy = cy - st->pan_y * st->zoom;
    /* transparency checkerboard: a 2 x 2 image repeated, 8 px squares */
    chk.pixels = t->dark ? checker_d : checker_l;
    chk.w = chk.h = 2;
    chk.stride = 8;
    chk.gen = (uint32_t)t->dark + 1;
    {
        float sq = aui_roundf(S(ctx, 8)), x0 = AUI_MAX(dx, pr.x), y0 = AUI_MAX(dy, pr.y);
        float x1 = AUI_MIN(dx + dw, pr.x + pr.w), y1 = AUI_MIN(dy + dh, pr.y + pr.h);
        x0 = aui_roundf(x0);
        y0 = aui_roundf(y0);
        x1 = aui_roundf(x1);
        y1 = aui_roundf(y1);
        if (x1 > x0 && y1 > y0) {
            src.x = (x0 - aui_roundf(dx)) / sq;
            src.y = (y0 - aui_roundf(dy)) / sq;
            src.w = (x1 - x0) / sq;
            src.h = (y1 - y0) / sq;
            image_px(ctx, x0, y0, x1 - x0, y1 - y0, src, &chk, AUI_FILTER_NEAREST, AUI_IMAGE_REPEAT);
        }
    }
    /* the mip level whose pixels are at least as dense as the screen's */
    while (lv + 1 < nlevels && st->zoom * (float)(1 << (lv + 1)) <= 1.0f) lv++;
    src.x = src.y = 0;
    src.w = (float)levels[lv].w;
    src.h = (float)levels[lv].h;
    image_px(ctx, dx, dy, dw, dh, src, &levels[lv], st->zoom * (float)(1 << lv) >= 2.0f ? AUI_FILTER_NEAREST : AUI_FILTER_BILINEAR, 0);
    aui_pop_clip(ctx);
    {
        aui_rect b;
        snprintf(buf, sizeof buf, "%d%%", (int)(st->zoom * 100.0f + 0.5f));
        b.w = aui_badge_width(ctx, buf, AUI_TEXT_TNUM);
        b.h = 22;
        b.x = r.x + 12;
        b.y = r.y + r.h - 34;
        aui_badge(ctx, b, buf, AUI_TONE_NEUTRAL, AUI_TEXT_TNUM);
    }
    focus_ring(ctx, id, r, RADIUS);
}

/* ------------------------------------------------------------------ popup menu */

/* Drawn by the UI on every platform, from the five primitives: a card with a soft layered
 * shadow, 30-unit items, right-aligned shortcut hints, danger and disabled items. It is
 * modal while open: it takes the frame's keys, blocks the widgets under it and decides the
 * pointer's shape. */
#define MENU_ITEM_H 30.0f
#define MENU_SEP_H 9.0f
#define MENU_PAD_Y 5.0f   /* inside the card, above and below the items */
#define MENU_PAD_X 4.0f   /* inside the card, left and right of the items */
#define MENU_TEXT_X 10.0f /* inside an item, left and right of its text */
#define MENU_KEY_GAP 24.0f
#define MENU_MIN_W 168.0f
#define MENU_MARGIN 6.0f  /* kept from the window's edges */
#define MENU_RADIUS 8.0f

/* at most cap - 1 bytes, cut on a code point boundary */
static void copy_utf8(char *dst, int cap, const char *src, int len) {
    if (len > cap - 1) {
        len = cap - 1;
        while (len > 0 && ((uint8_t)src[len] & 0xC0) == 0x80) len--;
    }
    memcpy(dst, src, (size_t)len);
    dst[len] = 0;
}

void aui_popup_menu(aui_ctx *ctx, const aui_menu_item *items, int n) {
    int i;
    if (n > AUI_MENU_MAX) n = AUI_MENU_MAX;
    if (n < 0 || !items) n = 0;
    for (i = 0; i < n; i++) {
        const char *l = items[i].label ? items[i].label : "", *tab = strchr(l, '\t');
        int len = tab ? (int)(tab - l) : (int)strlen(l);
        ctx->menu[i] = items[i];
        copy_utf8(ctx->menu_text[i], (int)sizeof ctx->menu_text[i], l, len);
        copy_utf8(ctx->menu_key[i], (int)sizeof ctx->menu_key[i], tab ? tab + 1 : "", tab ? (int)strlen(tab + 1) : 0);
        ctx->menu[i].label = ctx->menu_text[i];
    }
    ctx->menu_n = n;
    ctx->menu_x = ctx->mx;
    ctx->menu_y = ctx->my;
    ctx->menu_request = n > 0;
}

int aui_menu_result(aui_ctx *ctx) { return ctx->menu_result; }

static int menu_enabled(const aui_ctx *ctx, int i) {
    return i >= 0 && i < ctx->menu_n && !(ctx->menu[i].flags & (AUI_MENU_SEPARATOR | AUI_MENU_DISABLED));
}

/* the next enabled item from `from` in direction dir, wrapping around; -1 if there is none */
static int menu_step(const aui_ctx *ctx, int from, int dir) {
    int k, i = from;
    for (k = 0; k < ctx->menu_n; k++) {
        i = i < 0 ? (dir > 0 ? 0 : ctx->menu_n - 1) : (i + dir + ctx->menu_n) % ctx->menu_n;
        if (menu_enabled(ctx, i)) return i;
    }
    return -1;
}

/* closes the menu; chosen >= 0: that item's id is the next frame's aui_menu_result */
static void menu_close(aui_ctx *ctx, int chosen) {
    if (chosen >= 0) ctx->menu_pending = ctx->menu[chosen].id;
    ctx->menu_open = 0;
    ctx->menu_hover = ctx->menu_press = -1;
    aui_request_frame(ctx, 0);
}

/* at aui_begin while the menu is open: Up and Down move the highlight over the enabled
 * items, Enter and Space choose, Escape closes; no other widget sees a key or any text */
static void menu_keys(aui_ctx *ctx) {
    int i;
    for (i = 0; i < ctx->nkq; i++) {
        aui_keyev *e = &ctx->kq[i];
        if (e->used) continue;
        e->used = 1;
        if (e->type != AUI_KEV_KEY || !ctx->menu_open) continue;
        switch (e->key) {
        case AUI_KEY_DOWN: ctx->menu_hover = menu_step(ctx, ctx->menu_hover, 1); break;
        case AUI_KEY_UP: ctx->menu_hover = menu_step(ctx, ctx->menu_hover, -1); break;
        case AUI_KEY_ENTER:
        case AUI_KEY_SPACE:
            if (menu_enabled(ctx, ctx->menu_hover)) menu_close(ctx, ctx->menu_hover);
            break;
        case AUI_KEY_ESCAPE: menu_close(ctx, -1); break;
        default: break;
        }
    }
}

/* the card's box (logical): at the pointer, flipped to the pointer's other side or pushed
 * inwards so that it stays 6 units inside the window */
static void menu_layout(aui_ctx *ctx) {
    aui_vec2 size = aui_size(ctx);
    float main_w = 0, key_w = 0, w, h = 2 * MENU_PAD_Y, x, y;
    int i;
    for (i = 0; i < ctx->menu_n; i++) {
        if (ctx->menu[i].flags & AUI_MENU_SEPARATOR) {
            h += MENU_SEP_H;
            continue;
        }
        h += MENU_ITEM_H;
        main_w = AUI_MAX(main_w, aui_text_width(ctx, ctx->menu_text[i], -1, UI_SIZE, 0));
        if (ctx->menu_key[i][0]) key_w = AUI_MAX(key_w, aui_text_width(ctx, ctx->menu_key[i], -1, UI_SMALL, 0));
    }
    w = 2 * (MENU_PAD_X + MENU_TEXT_X) + main_w + (key_w > 0 ? MENU_KEY_GAP + key_w : 0);
    w = aui_ceilf(AUI_MAX(w, MENU_MIN_W));
    x = aui_roundf(ctx->menu_x / ctx->scale);
    y = aui_roundf(ctx->menu_y / ctx->scale);
    if (x + w > size.x - MENU_MARGIN && x - w >= MENU_MARGIN) x -= w; /* to the pointer's left */
    if (y + h > size.y - MENU_MARGIN && y - h >= MENU_MARGIN) y -= h; /* above the pointer */
    x = AUI_MAX(MENU_MARGIN, AUI_MIN(x, size.x - MENU_MARGIN - w));  /* and never past the margins */
    y = AUI_MAX(MENU_MARGIN, AUI_MIN(y, size.y - MENU_MARGIN - h));
    ctx->menu_box.x = x;
    ctx->menu_box.y = y;
    ctx->menu_box.w = w;
    ctx->menu_box.h = h;
}

/* the whole frame as the clip, for what aui_end draws over everything */
static void full_clip(aui_ctx *ctx) {
    aui_irect c;
    c.x = c.y = 0;
    c.w = ctx->fb_w;
    c.h = ctx->fb_h;
    ctx->nclip = 0;
    if (memcmp(&c, &ctx->clip_cur, sizeof c)) {
        ctx->clip_cur = c;
        ctx->clip_emitted = 0;
    }
}

static void draw_menu(aui_ctx *ctx) {
    static const float grow[3] = {5, 3, 1}, drop[3] = {4, 2, 1};
    static const float a_light[3] = {0.03f, 0.05f, 0.07f}, a_dark[3] = {0.18f, 0.28f, 0.40f};
    const aui_theme *t = &ctx->theme;
    aui_vec2 m = aui_mouse(ctx);
    aui_rect box, ir;
    float y;
    int i, under = -1, inside, moved_since_open;
    menu_layout(ctx);
    box = ctx->menu_box;
    inside = ctx->mouse_inside && pt_in(box, m.x, m.y);
    y = box.y + MENU_PAD_Y; /* the enabled item under the pointer */
    for (i = 0; i < ctx->menu_n; i++) {
        float ih = (ctx->menu[i].flags & AUI_MENU_SEPARATOR) ? MENU_SEP_H : MENU_ITEM_H;
        ir.x = box.x + MENU_PAD_X;
        ir.y = y;
        ir.w = box.w - 2 * MENU_PAD_X;
        ir.h = ih;
        if (inside && menu_enabled(ctx, i) && pt_in(ir, m.x, m.y)) under = i;
        y += ih;
    }
    /* the pointer moving takes the highlight over from the keyboard */
    if (ctx->mx != ctx->pmx || ctx->my != ctx->pmy) ctx->menu_hover = under;
    moved_since_open = ctx->mx != ctx->menu_x || ctx->my != ctx->menu_y;
    if (ctx->pressed[AUI_MOUSE_LEFT]) ctx->menu_press = under;
    if ((ctx->released[AUI_MOUSE_LEFT] && under >= 0 && under == ctx->menu_press) ||
        (ctx->released[AUI_MOUSE_RIGHT] && under >= 0 && moved_since_open)) { /* right: press, drag, release */
        menu_close(ctx, under);
    } else if ((ctx->pressed[AUI_MOUSE_LEFT] || ctx->pressed[AUI_MOUSE_RIGHT] || ctx->pressed[AUI_MOUSE_MIDDLE]) && !inside) {
        menu_close(ctx, -1);
    }
    /* the menu decides the pointer's shape, never a text field or a column edge under it */
    ctx->cursor = under >= 0 ? AUI_CURSOR_HAND : AUI_CURSOR_ARROW;
    if (!ctx->menu_open) return;
    full_clip(ctx);
    for (i = 0; i < 3; i++) { /* the shadow: three soft layers, lower and wider outwards */
        aui_rect s = aui_inset(box, -grow[i], -grow[i]);
        s.y += drop[i];
        aui_draw_rect(ctx, s, MENU_RADIUS + grow[i], fade(t->dark ? AUI_HEX(0x000000) : t->ink, t->dark ? a_dark[i] : a_light[i]), 0, 0);
    }
    aui_draw_rect(ctx, box, MENU_RADIUS, t->canvas, t->line, 1);
    y = box.y + MENU_PAD_Y;
    for (i = 0; i < ctx->menu_n; i++) {
        const aui_menu_item *it = &ctx->menu[i];
        int danger = (it->flags & AUI_MENU_DANGER) != 0, off = (it->flags & AUI_MENU_DISABLED) != 0;
        aui_rect tr;
        if (it->flags & AUI_MENU_SEPARATOR) {
            aui_draw_line(ctx, box.x + 10, y + MENU_SEP_H * 0.5f, box.x + box.w - 10, y + MENU_SEP_H * 0.5f, 1, t->line_soft);
            y += MENU_SEP_H;
            continue;
        }
        ir.x = box.x + MENU_PAD_X;
        ir.y = y;
        ir.w = box.w - 2 * MENU_PAD_X;
        ir.h = MENU_ITEM_H;
        if (i == ctx->menu_hover && !off)
            aui_draw_rect(ctx, ir, 5, danger ? mix(t->canvas, t->red, t->dark ? 0.22f : 0.10f) : t->hover, 0, 0);
        tr = aui_inset(ir, MENU_TEXT_X, 0);
        aui_text_box(ctx, tr, ctx->menu_text[i], UI_SIZE, off ? t->muted : danger ? t->red : t->ink, 0);
        if (ctx->menu_key[i][0]) aui_text_box(ctx, tr, ctx->menu_key[i], UI_SMALL, t->muted, AUI_TEXT_RIGHT);
        y += MENU_ITEM_H;
    }
}

/* ------------------------------------------------------------------ tooltip */

/* A small state machine on frame time, without polling: entering a target asks for one frame
 * when its delay is over; that frame shows the card and asks for nothing more, so a resting
 * pointer costs no CPU at all. */
#define TIP_DELAY 0.45      /* seconds of rest before a tooltip shows */
#define TIP_WARM_DELAY 0.10 /* ... when another one was on screen less than TIP_WARM ago */
#define TIP_WARM 0.30
#define TIP_H 26.0f
#define TIP_PAD 10.0f       /* text from the card's sides */
#define TIP_GAP 6.0f        /* card from its target, and from the window's edges */
#define TIP_KEY_GAP 10.0f   /* main text to the shortcut hint */
#define TIP_KEY_PAD 5.0f    /* hint inside its capsule */

void aui_tooltip(aui_ctx *ctx, aui_rect r, const char *text) {
    uint32_t rid, id;
    double elapsed;
    if (!text || !text[0] || !ctx->mouse_inside || !aui_mouse_in(ctx, r)) return;
    rid = aui_hash(&r, sizeof r, 0x54495021u) | 1u;
    id = aui_hash(text, strlen(text), rid) | 1u;
    ctx->tip_hit = 1;
    /* a menu, a held button or an unfocused window: nothing, and the target stays quiet
     * until the pointer leaves it; so does the target of a press */
    if (ctx->menu_open || ctx->blocked || ctx->down[0] || ctx->down[1] || ctx->down[2] || !ctx->focused_window ||
        ctx->tip_mute_next) {
        tip_hide(ctx);
        ctx->tip_mute = rid;
        return;
    }
    if (rid == ctx->tip_mute) return;
    ctx->tip_mute = 0;
    if (id != ctx->tip_id) { /* a new target; trembling inside the same one changes nothing */
        const char *tab = strchr(text, '\t');
        int warm = ctx->tip_visible || ctx->time - ctx->tip_last_shown < TIP_WARM;
        tip_hide(ctx);
        ctx->tip_id = id;
        ctx->tip_since = ctx->time;
        ctx->tip_delay = warm ? TIP_WARM_DELAY : TIP_DELAY;
        ctx->tip_rect = r;
        copy_utf8(ctx->tip_text, (int)sizeof ctx->tip_text, text, tab ? (int)(tab - text) : (int)strlen(text));
        copy_utf8(ctx->tip_key, (int)sizeof ctx->tip_key, tab ? tab + 1 : "", tab ? (int)strlen(tab + 1) : 0);
    }
    if (ctx->tip_visible) return; /* shown: no frame asked for, a resting pointer costs nothing */
    elapsed = ctx->time - ctx->tip_since;
    if (elapsed + 0.005 >= ctx->tip_delay) {
        ctx->tip_visible = 1;
        ctx->tip_last_shown = ctx->time;
    } else {
        aui_request_frame(ctx, ctx->tip_delay - elapsed); /* one wake-up, when the delay is over */
    }
}

/* below its target, centred; above when there is no room below; kept 6 units inside the window */
static void draw_tooltip(aui_ctx *ctx) {
    static const float grow[2] = {3, 1}, drop[2] = {2, 1};
    static const float a_light[2] = {0.04f, 0.06f}, a_dark[2] = {0.20f, 0.30f};
    const aui_theme *t = &ctx->theme;
    aui_vec2 size = aui_size(ctx);
    aui_rect r = ctx->tip_rect, box, tr;
    aui_color bg = t->dark ? mix(t->canvas, t->ink, 0.06f) : t->canvas;
    float main_w = aui_text_width(ctx, ctx->tip_text, -1, UI_SMALL, 0), key_w = 0, w, x, y;
    int i;
    if (ctx->tip_key[0]) key_w = aui_text_width(ctx, ctx->tip_key, -1, UI_SMALL, 0) + 2 * TIP_KEY_PAD;
    w = aui_ceilf(2 * TIP_PAD + main_w + (key_w > 0 ? TIP_KEY_GAP + key_w : 0));
    x = aui_roundf(r.x + (r.w - w) * 0.5f);
    y = aui_roundf(r.y + r.h + TIP_GAP);
    if (y + TIP_H > size.y - TIP_GAP) y = aui_roundf(r.y - TIP_H - TIP_GAP); /* no room below: above */
    x = AUI_MAX(TIP_GAP, AUI_MIN(x, size.x - TIP_GAP - w));
    y = AUI_MAX(TIP_GAP, AUI_MIN(y, size.y - TIP_GAP - TIP_H));
    box.x = x;
    box.y = y;
    box.w = w;
    box.h = TIP_H;
    ctx->tip_box = box;
    full_clip(ctx);
    for (i = 0; i < 2; i++) { /* two soft layers: the menu's shadow, lighter */
        aui_rect s = aui_inset(box, -grow[i], -grow[i]);
        s.y += drop[i];
        aui_draw_rect(ctx, s, 6 + grow[i], fade(t->dark ? AUI_HEX(0x000000) : t->ink, t->dark ? a_dark[i] : a_light[i]), 0, 0);
    }
    aui_draw_rect(ctx, box, 6, bg, t->line, 1);
    tr = aui_inset(box, TIP_PAD, 0);
    aui_text_box(ctx, tr, ctx->tip_text, UI_SMALL, t->ink, 0);
    if (key_w > 0) { /* the shortcut hint in a faint capsule, right-aligned */
        aui_rect k;
        k.w = key_w;
        k.h = 18;
        k.x = tr.x + tr.w - key_w;
        k.y = box.y + (TIP_H - k.h) * 0.5f;
        aui_draw_rect(ctx, k, 4, mix(bg, t->ink, t->dark ? 0.08f : 0.05f), 0, 0);
        aui_text_box(ctx, k, ctx->tip_key, UI_SMALL, t->muted, AUI_TEXT_CENTER);
    }
}

/* ------------------------------------------------------------------ window frame */

int aui_window_maximized(aui_ctx *ctx) { return ctx->maximized; }
int aui_window_focused(aui_ctx *ctx) { return ctx->focused_window; }

void aui_window_action(aui_ctx *ctx, int action) {
    if (action < AUI_WIN_MINIMIZE || action > AUI_WIN_CLOSE) return;
    ctx->win_action = action;
    follow_up(ctx);
}

int aui_ctx_take_window_action(aui_ctx *ctx) {
    int a = ctx->win_action;
    ctx->win_action = AUI_WIN_NONE;
    return a;
}

void aui_window_drag_rect(aui_ctx *ctx, aui_rect r) {
    if (ctx->ndrag_build < AUI_DRAG_MAX && r.w > 0 && r.h > 0) ctx->drag_build[ctx->ndrag_build++] = phys(ctx, r);
}

void aui_window_exclude_rect(aui_ctx *ctx, aui_rect r) { exclude_phys(ctx, phys(ctx, r)); }

int aui_window_hit(aui_ctx *ctx, float x, float y) {
    float s = ctx->scale, w = (float)ctx->fb_w, h = (float)ctx->fb_h, edge = 6 * s, corner = 10 * s, top = edge;
    int i, excluded = 0;
    if (ctx->menu_open || ctx->fb_w <= 0 || ctx->fb_h <= 0) return AUI_HIT_CLIENT;
    if (!(x >= 0 && y >= 0 && x < w && y < h)) return AUI_HIT_CLIENT;
    for (i = 0; i < ctx->nhit_excl; i++) excluded |= pt_in(ctx->hit_excl[i], x, y);
    if (!ctx->decorated && !ctx->maximized) {
        int l = x < corner, r = x >= w - corner, tp = y < corner, b = y >= h - corner;
        if (tp && l) return AUI_HIT_TOPLEFT;
        if (tp && r) return AUI_HIT_TOPRIGHT;
        if (b && l) return AUI_HIT_BOTTOMLEFT;
        if (b && r) return AUI_HIT_BOTTOMRIGHT;
        if (excluded) top = 4 * s; /* a button touching the top keeps all of itself but a thin band */
        if (x < edge) return AUI_HIT_LEFT;
        if (x >= w - edge) return AUI_HIT_RIGHT;
        if (y < top) return AUI_HIT_TOP;
        if (y >= h - edge) return AUI_HIT_BOTTOM;
    }
    if (excluded) return AUI_HIT_CLIENT;
    for (i = 0; i < ctx->nhit_drag; i++)
        if (pt_in(ctx->hit_drag[i], x, y)) return AUI_HIT_CAPTION;
    return AUI_HIT_CLIENT;
}

/* the 1-pixel border around a window without system decorations, over everything but a menu */
static void draw_frame_border(aui_ctx *ctx) {
    const aui_theme *t = &ctx->theme;
    aui_rect e[4];
    aui_color c;
    float w = (float)ctx->fb_w, h = (float)ctx->fb_h;
    int i;
    if (ctx->decorated || ctx->maximized || ctx->fb_w < 3 || ctx->fb_h < 3) return;
    c = ctx->focused_window ? mix(t->line, t->muted, t->dark ? 0.35f : 0.28f) : t->line_soft;
    full_clip(ctx);
    /* four 1-pixel strips rather than one stroked rectangle: a dirty region inside the window
     * never touches them */
    e[0].x = 0; e[0].y = 0; e[0].w = w; e[0].h = 1;
    e[1].x = 0; e[1].y = h - 1; e[1].w = w; e[1].h = 1;
    e[2].x = 0; e[2].y = 1; e[2].w = 1; e[2].h = h - 2;
    e[3].x = w - 1; e[3].y = 1; e[3].w = 1; e[3].h = h - 2;
    for (i = 0; i < 4; i++) emit_rect(ctx, e[i], NULL, c, 0, 0);
}

void aui_window_controls(aui_ctx *ctx, aui_rect *bar) {
    static const char *const names[3] = {"aui:window-minimize", "aui:window-maximize", "aui:window-close"};
    const aui_theme *t = &ctx->theme;
    aui_rect b[3], sep;
    int i;
    for (i = 2; i >= 0; i--) b[i] = aui_cut_right(bar, 42);
    sep = aui_cut_right(bar, 9); /* a hairline between them and the application's own buttons */
    aui_draw_line(ctx, sep.x + 4, sep.y + sep.h * 0.5f - 10, sep.x + 4, sep.y + sep.h * 0.5f + 10, 1, t->line_soft);
    for (i = 0; i < 3; i++) {
        aui_id id = aui_id_of(ctx, names[i]);
        int close = i == 2, hover = !ctx->blocked && aui_mouse_in(ctx, b[i]) && (!ctx->active || ctx->active == id), held;
        int icon = i == 0 ? AUI_ICON_MINIMIZE : i == 1 ? (ctx->maximized ? AUI_ICON_RESTORE : AUI_ICON_MAXIMIZE) : AUI_ICON_CLOSE;
        aui_color bg = 0, fg = ctx->focused_window ? t->ink2 : t->muted;
        aui_rect ir;
        exclude_phys(ctx, phys(ctx, b[i]));
        if (hover) ctx->hot = id;
        if (hover && ctx->pressed[AUI_MOUSE_LEFT]) ctx->active = id;
        held = hover && ctx->active == id && ctx->down[AUI_MOUSE_LEFT];
        if (close) {
            bg = held ? mix(t->red, t->ink, 0.15f) : hover ? t->red : 0;
            if (hover) fg = AUI_HEX(0xfaf8f4);
        } else {
            bg = held ? t->tag : hover ? t->hover : 0;
            if (hover) fg = t->ink;
        }
        aui_draw_rect(ctx, b[i], 0, bg, 0, 0);
        ir.w = ir.h = close ? 20.0f : 16.0f;
        ir.x = b[i].x + (b[i].w - ir.w) * 0.5f;
        ir.y = b[i].y + (b[i].h - ir.h) * 0.5f;
        aui_icon(ctx, icon, ir, fg, 1);
        aui_tooltip(ctx, b[i], i == 0 ? "最小化" : i == 1 ? (ctx->maximized ? "还原" : "最大化") : "关闭");
        if (hover && ctx->active == id && ctx->released[AUI_MOUSE_LEFT])
            aui_window_action(ctx, i == 0 ? AUI_WIN_MINIMIZE : i == 1 ? (ctx->maximized ? AUI_WIN_RESTORE : AUI_WIN_MAXIMIZE)
                                                                        : AUI_WIN_CLOSE);
    }
}
