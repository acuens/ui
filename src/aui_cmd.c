/*
 * aui_cmd.c - the display list of five frozen primitives, and the dirty-region tracker.
 *
 * Commands are plain values (no platform handles), zeroed before they are filled, so their
 * bytes hash the same every frame. The tracker hashes every command together with the clip
 * in force, mixes the hashes in drawing order into the 32 x 32 tiles each command touches,
 * and compares the tiles with the previous frame's: unchanged tiles are neither drawn nor
 * presented, and an unchanged frame costs no raster and no copy at all.
 */
#include "aui_internal.h"

#define CMD_MAX (1u << 20)
#define PTS_MAX (1u << 22)
#define TILE 32
#define MERGE_MAX 256

/* Commands are hashed byte by byte, and C copies padding bytes as it likes: no command
 * structure may have any. A compile-time check, in C99. */
typedef char aui_check_image_unpadded[sizeof(aui_cmd_image) == offsetof(aui_cmd_image, reserved2) + 4 ? 1 : -1];
typedef char aui_check_rect_unpadded[sizeof(aui_cmd_rect) == offsetof(aui_cmd_rect, stroke_w) + 4 ? 1 : -1];
typedef char aui_check_glyph_unpadded[sizeof(aui_cmd_glyph) == offsetof(aui_cmd_glyph, gen) + 4 ? 1 : -1];

/* ------------------------------------------------------------------ list */

void aui_cmd_init(aui_cmd_list *cl) { memset(cl, 0, sizeof *cl); }

void aui_cmd_free(aui_cmd_list *cl) {
    free(cl->cmds);
    free(cl->pts);
    memset(cl, 0, sizeof *cl);
}

void aui_cmd_reset(aui_cmd_list *cl) {
    cl->count = 0;
    cl->npts = 0;
    cl->dropped = 0;
}

static aui_cmd *push(aui_cmd_list *cl, uint32_t type) {
    aui_cmd *c;
    if (cl->count >= CMD_MAX) {
        cl->dropped++;
        return NULL;
    }
    if (cl->count == cl->cap) {
        size_t cap = cl->cap;
        aui_cmd *n = aui_grow(cl->cmds, &cap, (size_t)cl->count + 1, sizeof(aui_cmd));
        if (!n) {
            cl->dropped++;
            return NULL;
        }
        cl->cmds = n;
        cl->cap = (uint32_t)cap;
    }
    c = &cl->cmds[cl->count++];
    memset(c, 0, sizeof *c);
    c->type = type;
    return c;
}

void aui_cmd_add_clip(aui_cmd_list *cl, aui_irect clip) {
    aui_cmd *c = push(cl, AUI_CMD_CLIP);
    if (c) c->u.clip = clip;
}

void aui_cmd_add_rect(aui_cmd_list *cl, const aui_cmd_rect *r) {
    aui_cmd *c = push(cl, AUI_CMD_RECT);
    if (c) c->u.rect = *r;
}

void aui_cmd_add_path(aui_cmd_list *cl, const aui_vec2 *pts, uint32_t n, float width, aui_color color, uint32_t flags) {
    aui_cmd *c;
    if (!n) return;
    if (n > PTS_MAX - cl->npts) {
        cl->dropped++;
        return;
    }
    if (cl->npts + n > cl->pts_cap) {
        size_t cap = cl->pts_cap;
        aui_vec2 *p = aui_grow(cl->pts, &cap, (size_t)cl->npts + n, sizeof(aui_vec2));
        if (!p) {
            cl->dropped++;
            return;
        }
        cl->pts = p;
        cl->pts_cap = (uint32_t)cap;
    }
    c = push(cl, AUI_CMD_PATH);
    if (!c) return;
    memcpy(cl->pts + cl->npts, pts, n * sizeof(aui_vec2));
    c->u.path.pts_off = cl->npts;
    c->u.path.pts_len = n;
    c->u.path.width = width;
    c->u.path.color = color;
    c->u.path.flags = flags;
    cl->npts += n;
}

void aui_cmd_add_glyph(aui_cmd_list *cl, const aui_cmd_glyph *g) {
    aui_cmd *c = push(cl, AUI_CMD_GLYPH);
    if (c) c->u.glyph = *g;
}

void aui_cmd_add_image(aui_cmd_list *cl, const aui_cmd_image *im) {
    aui_cmd *c = push(cl, AUI_CMD_IMAGE);
    if (!c) return;
    c->u.image = *im;
    /* the hash reads every byte of the command: the reserved fields are always zero */
    c->u.image.reserved = 0;
    c->u.image.reserved2 = 0;
}

/* ------------------------------------------------------------------ hashing */

uint32_t aui_hash(const void *p, size_t n, uint32_t seed) {
    const uint8_t *b = p;
    uint32_t h = 2166136261u ^ seed;
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= b[i];
        h *= 16777619u;
    }
    return h;
}

static uint64_t hash64(const void *p, size_t n, uint64_t h) {
    const uint8_t *b = p;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t v;
        memcpy(&v, b + i, 8);
        h = (h ^ v) * 0x100000001b3ULL;
        h ^= h >> 29;
    }
    for (; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ULL;
    h ^= h >> 32;
    return h * 0x9E3779B97F4A7C15ULL;
}

static aui_irect irect_isect(aui_irect a, aui_irect b) {
    int x0 = AUI_MAX(a.x, b.x), y0 = AUI_MAX(a.y, b.y);
    int x1 = AUI_MIN(a.x + a.w, b.x + b.w), y1 = AUI_MIN(a.y + a.h, b.y + b.h);
    aui_irect r;
    r.x = x0;
    r.y = y0;
    r.w = x1 > x0 ? x1 - x0 : 0;
    r.h = y1 > y0 ? y1 - y0 : 0;
    return r;
}

static int fbox(float x0, float y0, float x1, float y1, int pad, aui_irect *r) {
    if (!(x0 > -1e8f && y0 > -1e8f && x1 < 1e8f && y1 < 1e8f) || x1 < x0 || y1 < y0) return 0;
    r->x = aui_ifloor(x0) - pad;
    r->y = aui_ifloor(y0) - pad;
    r->w = aui_iceil(x1) + pad - r->x;
    r->h = aui_iceil(y1) + pad - r->y;
    return 1;
}

/* conservative pixel bounds of a command, before clipping; 0 if it draws nothing */
static int cmd_bounds(const aui_cmd_list *cl, const aui_cmd *c, aui_irect *r) {
    switch (c->type) {
    case AUI_CMD_RECT: {
        const aui_cmd_rect *q = &c->u.rect;
        return fbox(q->x, q->y, q->x + q->w, q->y + q->h, 1, r);
    }
    case AUI_CMD_PATH: {
        const aui_cmd_path *p = &c->u.path;
        float bx0 = 1e30f, by0 = 1e30f, bx1 = -1e30f, by1 = -1e30f, pad = p->width * 0.5f + 2.0f;
        uint32_t i;
        if ((uint64_t)p->pts_off + p->pts_len > cl->npts) return 0;
        for (i = 0; i < p->pts_len; i++) {
            const aui_vec2 *v = &cl->pts[p->pts_off + i];
            if (v->x >= AUI_PATH_MOVE) continue;
            bx0 = AUI_MIN(bx0, v->x);
            by0 = AUI_MIN(by0, v->y);
            bx1 = AUI_MAX(bx1, v->x);
            by1 = AUI_MAX(by1, v->y);
        }
        if (!(pad < 1e6f)) return 0;
        return fbox(bx0 - pad, by0 - pad, bx1 + pad, by1 + pad, 0, r);
    }
    case AUI_CMD_GLYPH:
        r->x = c->u.glyph.x;
        r->y = c->u.glyph.y;
        r->w = c->u.glyph.w;
        r->h = c->u.glyph.h;
        return 1;
    case AUI_CMD_IMAGE: {
        const aui_cmd_image *m = &c->u.image;
        return fbox(m->x, m->y, m->x + m->w, m->y + m->h, 1, r);
    }
    default: return 0;
    }
}

static uint64_t cmd_hash(const aui_cmd_list *cl, const aui_cmd *c, uint64_t clip_h) {
    uint64_t h = clip_h ^ ((uint64_t)c->type << 56);
    switch (c->type) {
    case AUI_CMD_RECT: return hash64(&c->u.rect, sizeof c->u.rect, h);
    case AUI_CMD_GLYPH: return hash64(&c->u.glyph, sizeof c->u.glyph, h);
    case AUI_CMD_IMAGE: return hash64(&c->u.image, sizeof c->u.image, h);
    case AUI_CMD_PATH: {
        const aui_cmd_path *p = &c->u.path;
        aui_cmd_path q = *p;
        q.pts_off = 0; /* where the points sit in the pool does not matter, their values do */
        h = hash64(&q, sizeof q, h);
        return hash64(cl->pts + p->pts_off, (size_t)p->pts_len * sizeof(aui_vec2), h);
    }
    default: return h;
    }
}

/* ------------------------------------------------------------------ tracker */

struct aui_damage {
    int w, h, tw, th;
    uint64_t *prev, *cur;
    int valid;
    aui_irect forced[AUI_MAX_DIRTY];
    int nforced, force_all;
    uint64_t frame_hash;
    uint8_t *dirty;
};

aui_damage *aui_damage_create(void) {
    aui_damage *d = calloc(1, sizeof *d);
    return d;
}

void aui_damage_destroy(aui_damage *d) {
    if (!d) return;
    free(d->prev);
    free(d->cur);
    free(d->dirty);
    free(d);
}

void aui_damage_invalidate(aui_damage *d, aui_irect r) {
    if (!d || r.w <= 0 || r.h <= 0) return;
    if (d->nforced < AUI_MAX_DIRTY) d->forced[d->nforced++] = r;
    else d->force_all = 1;
}

void aui_damage_reset(aui_damage *d) {
    if (d) d->force_all = 1;
}

uint64_t aui_damage_frame_hash(const aui_damage *d) { return d ? d->frame_hash : 0; }

static int ensure_grid(aui_damage *d, int w, int h) {
    int tw = (w + TILE - 1) / TILE, th = (h + TILE - 1) / TILE;
    size_t n = (size_t)tw * (size_t)th;
    if (d->w == w && d->h == h && d->cur) return 0;
    free(d->prev);
    free(d->cur);
    free(d->dirty);
    d->prev = calloc(n ? n : 1, sizeof(uint64_t));
    d->cur = calloc(n ? n : 1, sizeof(uint64_t));
    d->dirty = calloc(n ? n : 1, 1);
    if (!d->prev || !d->cur || !d->dirty) {
        free(d->prev);
        free(d->cur);
        free(d->dirty);
        d->prev = d->cur = NULL;
        d->dirty = NULL;
        d->w = d->h = 0;
        return -1;
    }
    d->w = w;
    d->h = h;
    d->tw = tw;
    d->th = th;
    d->valid = 0;
    return 0;
}

static int64_t area(aui_irect r) { return (int64_t)r.w * r.h; }

static aui_irect irect_union(aui_irect a, aui_irect b) {
    int x0 = AUI_MIN(a.x, b.x), y0 = AUI_MIN(a.y, b.y);
    int x1 = AUI_MAX(a.x + a.w, b.x + b.w), y1 = AUI_MAX(a.y + a.h, b.y + b.h);
    aui_irect r;
    r.x = x0;
    r.y = y0;
    r.w = x1 - x0;
    r.h = y1 - y0;
    return r;
}

int aui_damage_compute_ex(aui_damage *d, const aui_cmd_list *cl, int w, int h, aui_irect *out, int max_out,
                          aui_irect *bboxes) {
    aui_irect screen, clip, rects[MERGE_MAX];
    uint64_t clip_h, fh = 0x84222325cbf29ce4ULL;
    uint32_t i;
    int tx, ty, n = 0, k;
    size_t nt;
    if (!d || !cl || w <= 0 || h <= 0 || max_out <= 0) return 0;
    if (ensure_grid(d, w, h)) return 0;
    nt = (size_t)d->tw * (size_t)d->th;
    for (k = 0; k < (int)nt; k++) d->cur[k] = 0x9E3779B97F4A7C15ULL;
    screen.x = screen.y = 0;
    screen.w = w;
    screen.h = h;
    clip = screen;
    clip_h = hash64(&clip, sizeof clip, 1);
    for (i = 0; i < cl->count; i++) {
        const aui_cmd *c = &cl->cmds[i];
        aui_irect b;
        uint64_t ch;
        if (c->type == AUI_CMD_CLIP) {
            clip = irect_isect(c->u.clip, screen);
            clip_h = hash64(&clip, sizeof clip, 1);
            if (bboxes) bboxes[i] = clip;
            continue;
        }
        if (!cmd_bounds(cl, c, &b)) b.w = b.h = 0;
        b = irect_isect(b, clip);
        if (bboxes) bboxes[i] = b;
        if (!b.w || !b.h) continue;
        ch = cmd_hash(cl, c, clip_h);
        for (ty = b.y / TILE; ty <= (b.y + b.h - 1) / TILE; ty++)
            for (tx = b.x / TILE; tx <= (b.x + b.w - 1) / TILE; tx++) {
                uint64_t *t = &d->cur[(size_t)ty * (size_t)d->tw + (size_t)tx];
                *t = (*t ^ ch) * 0x100000001b3ULL;
                *t ^= *t >> 31;
            }
    }
    /* dirty tiles: changed, forced, or everything */
    for (k = 0; k < (int)nt; k++) {
        d->dirty[k] = (uint8_t)(!d->valid || d->force_all || d->cur[k] != d->prev[k]);
        fh = (fh ^ d->cur[k]) * 0x100000001b3ULL;
    }
    for (k = 0; k < d->nforced; k++) {
        aui_irect r = irect_isect(d->forced[k], screen);
        if (!r.w || !r.h) continue;
        for (ty = r.y / TILE; ty <= (r.y + r.h - 1) / TILE; ty++)
            for (tx = r.x / TILE; tx <= (r.x + r.w - 1) / TILE; tx++) d->dirty[(size_t)ty * (size_t)d->tw + (size_t)tx] = 1;
    }
    d->frame_hash = fh;
    d->nforced = 0;
    d->force_all = 0;
    d->valid = 1;
    {
        uint64_t *t = d->prev;
        d->prev = d->cur;
        d->cur = t;
    }
    /* runs of dirty tiles per row, extended downwards while the run repeats */
    for (ty = 0; ty < d->th; ty++) {
        for (tx = 0; tx < d->tw;) {
            int t0, j, merged = 0;
            if (!d->dirty[(size_t)ty * (size_t)d->tw + (size_t)tx]) { tx++; continue; }
            t0 = tx;
            while (tx < d->tw && d->dirty[(size_t)ty * (size_t)d->tw + (size_t)tx]) tx++;
            for (j = 0; j < n; j++)
                if (rects[j].x == t0 && rects[j].w == tx - t0 && rects[j].y + rects[j].h == ty) {
                    rects[j].h++;
                    merged = 1;
                    break;
                }
            if (!merged) {
                if (n == MERGE_MAX) { /* too fragmented: fold into the last one */
                    aui_irect r;
                    r.x = t0;
                    r.y = ty;
                    r.w = tx - t0;
                    r.h = 1;
                    rects[n - 1] = irect_union(rects[n - 1], r);
                } else {
                    rects[n].x = t0;
                    rects[n].y = ty;
                    rects[n].w = tx - t0;
                    rects[n].h = 1;
                    n++;
                }
            }
        }
    }
    /* tiles to pixels */
    for (k = 0; k < n; k++) {
        aui_irect r;
        r.x = rects[k].x * TILE;
        r.y = rects[k].y * TILE;
        r.w = rects[k].w * TILE;
        r.h = rects[k].h * TILE;
        rects[k] = irect_isect(r, screen);
    }
    /* at most max_out: merge the neighbours whose union wastes the least */
    while (n > max_out) {
        int best = 0;
        int64_t best_cost = -1;
        for (k = 0; k + 1 < n; k++) {
            int64_t cost = area(irect_union(rects[k], rects[k + 1])) - area(rects[k]) - area(rects[k + 1]);
            if (best_cost < 0 || cost < best_cost) {
                best_cost = cost;
                best = k;
            }
        }
        rects[best] = irect_union(rects[best], rects[best + 1]);
        for (k = best + 1; k + 1 < n; k++) rects[k] = rects[k + 1];
        n--;
    }
    for (k = 0; k < n; k++) out[k] = rects[k];
    return n;
}

int aui_damage_compute(aui_damage *d, const aui_cmd_list *cl, int w, int h, aui_irect *out, int max_out) {
    return aui_damage_compute_ex(d, cl, w, h, out, max_out, NULL);
}
