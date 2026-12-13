/*
 * aui_ttf.c - TrueType (.ttf) and TrueType Collection (.ttc) fonts, written from the
 * specification: table directory, head, maxp, hhea, hmtx, loca (short and long), glyf
 * (simple and compound glyphs), cmap (formats 4 and 12), name, OS/2, and COLR (version 0, and
 * the version 0 records of version 1) with CPAL for colour emoji drawn as layers of ordinary
 * glyphs, each in a palette colour or the text's. Glyphs are flattened
 * to line segments (< 0.1 px error) and rasterized by analytic area coverage into A8
 * bitmaps, cached in an atlas of bounded size (1 MiB growing to 4 MiB) with least recently
 * used eviction by bands.
 *
 * Every read is checked against the table it belongs to and the file: truncated, random or
 * hostile font bytes make a glyph or a font fail, never a read out of bounds.
 */
#include "aui_internal.h"

#include <stdio.h>

#define TTF_MAX_FACES 256
#define TTF_MAX_TABLES 512
#define TTF_MAX_POINTS 32768
#define TTF_MAX_DEPTH 8
#define TTF_MAX_COMPONENTS 256
#define TTF_MAX_SEGS 262144
#define TTF_MAX_BITMAP 512

enum { E_FORMAT = -1, E_TRUNC = -2, E_MEM = -3, E_GLYPH = -4, E_TOO_BIG = -5, E_DEPTH = -6, E_CFF = -7 };

/* ------------------------------------------------------------------ bounded big-endian reads */

static inline int in_range(uint32_t off, uint32_t n, uint32_t len) { return off <= len && n <= len - off; }
static inline uint16_t be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline int16_t bes16(const uint8_t *p) { return (int16_t)be16(p); }
static inline uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

int aui_ttf_faces(const uint8_t *data, size_t size) {
    uint32_t n;
    if (!data || size < 12) return 0;
    if (memcmp(data, "ttcf", 4)) return 1;
    n = be32(data + 8);
    if (n == 0 || n > TTF_MAX_FACES || !in_range(12, n * 4, (uint32_t)AUI_MIN(size, 0xFFFFFFF0u))) return 0;
    return (int)n;
}

/* offset of the table directory of a face */
static int face_base(const uint8_t *data, uint32_t size, int face, uint32_t *base) {
    int n = aui_ttf_faces(data, size);
    if (n <= 0 || face < 0 || face >= n) return E_FORMAT;
    *base = memcmp(data, "ttcf", 4) ? 0 : be32(data + 12 + 4 * face);
    if (!in_range(*base, 12, size)) return E_TRUNC;
    return 0;
}

static int find_table(const uint8_t *data, uint32_t size, uint32_t base, const char *tag, uint32_t *off, uint32_t *len) {
    uint32_t n = be16(data + base + 4), i;
    if (n > TTF_MAX_TABLES || !in_range(base + 12, n * 16, size)) return E_TRUNC;
    for (i = 0; i < n; i++) {
        const uint8_t *r = data + base + 12 + 16 * i;
        if (!memcmp(r, tag, 4)) {
            *off = be32(r + 8);
            *len = be32(r + 12);
            if (!in_range(*off, *len, size)) return E_TRUNC;
            return 0;
        }
    }
    return E_FORMAT;
}

/* ------------------------------------------------------------------ name table */

static int utf16be_to_utf8(const uint8_t *p, uint32_t n, char *out, int cap) {
    int o = 0;
    uint32_t i;
    for (i = 0; i + 1 < n; i += 2) {
        uint32_t cp = be16(p + i);
        char b[4];
        int k, m;
        if (cp >= 0xD800 && cp < 0xDC00 && i + 3 < n) {
            uint32_t lo = be16(p + i + 2);
            if (lo >= 0xDC00 && lo < 0xE000) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 2;
            }
        }
        m = aui_utf8_encode(cp, b);
        if (o + m >= cap) break;
        for (k = 0; k < m; k++) out[o++] = b[k];
    }
    out[o] = 0;
    return o;
}

/* family name of a face: typographic family (16) or family (1), English first. which:
 * index among the candidates (all family names, for matching), -1 for the preferred one */
static int family_name(const uint8_t *data, uint32_t size, uint32_t base, int which, char *out, int cap) {
    uint32_t off, len, i, n, store;
    int best = -1, best_score = -1, count = 0;
    out[0] = 0;
    if (cap < 2 || find_table(data, size, base, "name", &off, &len) || len < 6) return -1;
    n = be16(data + off + 2);
    store = be16(data + off + 4);
    if (!in_range(6, n * 12, len)) return -1;
    for (i = 0; i < n; i++) {
        const uint8_t *r = data + off + 6 + 12 * i;
        uint32_t pid = be16(r), eid = be16(r + 2), lang = be16(r + 4), nid = be16(r + 6);
        uint32_t sl = be16(r + 8), so = be16(r + 10);
        int score;
        if (nid != 1 && nid != 16) continue;
        if (!in_range(store + so, sl, len)) continue;
        if (pid == 3 && (eid == 1 || eid == 10)) score = lang == 0x409 ? 4 : 2;
        else if (pid == 0) score = 3;
        else if (pid == 1 && eid == 0) score = 1;
        else continue;
        if (nid == 16) score += 4;
        if (which >= 0) {
            if (count++ == which) { best = (int)i; break; }
        } else if (score > best_score) {
            best_score = score;
            best = (int)i;
        }
    }
    if (best < 0) return -1;
    {
        const uint8_t *r = data + off + 6 + 12 * (uint32_t)best;
        uint32_t pid = be16(r), sl = be16(r + 8), so = be16(r + 10);
        const uint8_t *s = data + off + store + so;
        if (pid == 1) {
            int o = 0;
            uint32_t k;
            for (k = 0; k < sl && o + 1 < cap; k++) out[o++] = (char)(s[k] < 0x80 ? s[k] : '?');
            out[o] = 0;
        } else {
            utf16be_to_utf8(s, sl, out, cap);
        }
    }
    return 0;
}

int aui_ttf_family(const uint8_t *data, size_t size, int face, char *out, int cap) {
    uint32_t base;
    if (!data || size > 0xFFFFFFF0u || face_base(data, (uint32_t)size, face, &base)) return -1;
    return family_name(data, (uint32_t)size, base, -1, out, cap);
}

static int ascii_ieq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        int x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'A' && x <= 'Z') x += 32;
        if (y >= 'A' && y <= 'Z') y += 32;
        if (x != y) return 0;
    }
    return *a == *b;
}

/* ------------------------------------------------------------------ opening a face */

int aui_ttf_open(aui_font *f, const uint8_t *data, size_t size, int face, const char *family) {
    uint32_t base = 0, off, len, sz, i, n, best_off = 0, best_len = 0;
    int r, best = -1;
    memset(f, 0, sizeof *f);
    if (!data || size < 12 || size > 0x7FFFFFFFu) return E_FORMAT;
    sz = (uint32_t)size;
    if (face < 0) { /* by family name; NULL: the first face */
        int nf = aui_ttf_faces(data, size), k, j;
        face = 0;
        for (k = 0; family && k < nf; k++) {
            char nm[128];
            if (face_base(data, sz, k, &base)) continue;
            for (j = 0; j < 8; j++) {
                if (family_name(data, sz, base, j, nm, sizeof nm)) break;
                if (ascii_ieq(nm, family) || !strcmp(nm, family)) { face = k; k = nf; break; }
            }
        }
    }
    if ((r = face_base(data, sz, face, &base))) return r;
    {
        uint32_t v = be32(data + base);
        if (v == 0x4F54544Fu) return E_CFF; /* 'OTTO': CFF outlines, not supported */
        if (v != 0x00010000u && v != 0x74727565u) return E_FORMAT;
    }
    f->data = data;
    f->size = sz;
    f->base = base;
    /* head */
    if ((r = find_table(data, sz, base, "head", &off, &len))) return r;
    if (len < 54) return E_TRUNC;
    f->upem = be16(data + off + 18);
    f->loca_long = bes16(data + off + 50) != 0;
    if (f->upem < 16 || f->upem > 16384) return E_FORMAT;
    /* maxp */
    if ((r = find_table(data, sz, base, "maxp", &off, &len))) return r;
    if (len < 6) return E_TRUNC;
    f->nglyphs = be16(data + off + 4);
    if (f->nglyphs == 0) return E_FORMAT;
    /* hhea + hmtx */
    if ((r = find_table(data, sz, base, "hhea", &off, &len))) return r;
    if (len < 36) return E_TRUNC;
    f->ascender = bes16(data + off + 4);
    f->descender = bes16(data + off + 6);
    f->line_gap = bes16(data + off + 8);
    f->nhmetrics = be16(data + off + 34);
    if ((r = find_table(data, sz, base, "hmtx", &f->hmtx, &f->hmtx_len))) return r;
    if (f->nhmetrics == 0 || (uint32_t)f->nhmetrics * 4 > f->hmtx_len) return E_TRUNC;
    /* OS/2 (optional): typo metrics when the font asks for them, or when hhea has none */
    if (!find_table(data, sz, base, "OS/2", &off, &len) && len >= 78) {
        int use_typo = (be16(data + off + 62) & 0x80) != 0;
        if (use_typo || f->ascender - f->descender <= 0) {
            f->ascender = bes16(data + off + 68);
            f->descender = bes16(data + off + 70);
            f->line_gap = bes16(data + off + 72);
        }
    }
    if (f->ascender - f->descender <= 0) {
        f->ascender = f->upem * 4 / 5;
        f->descender = -(f->upem / 5);
    }
    /* loca + glyf */
    if ((r = find_table(data, sz, base, "loca", &f->loca, &f->loca_len))) return r;
    if ((r = find_table(data, sz, base, "glyf", &f->glyf, &f->glyf_len))) return r;
    {
        uint32_t need = (uint32_t)(f->nglyphs + 1) * (f->loca_long ? 4u : 2u);
        if (need > f->loca_len) { /* truncated loca: only the glyphs it describes */
            uint32_t have = f->loca_len / (f->loca_long ? 4u : 2u);
            if (have < 2) return E_TRUNC;
            f->nglyphs = (int)have - 1;
        }
    }
    /* cmap: (3,10) or (0,4/6) format 12 first, then (3,1) / (0,x) format 4 */
    if ((r = find_table(data, sz, base, "cmap", &off, &len))) return r;
    if (len < 4) return E_TRUNC;
    n = be16(data + off + 2);
    if (!in_range(4, n * 8, len)) return E_TRUNC;
    for (i = 0; i < n; i++) {
        const uint8_t *rec = data + off + 4 + 8 * i;
        uint32_t pid = be16(rec), eid = be16(rec + 2), so = be32(rec + 4), fmt, sl;
        int score = -1;
        if (!in_range(so, 8, len)) continue;
        fmt = be16(data + off + so);
        if (fmt == 12) {
            if (!in_range(so, 16, len)) continue;
            sl = be32(data + off + so + 4);
            if ((pid == 3 && eid == 10) || (pid == 0 && (eid == 4 || eid == 6))) score = 4;
        } else if (fmt == 4) {
            sl = be16(data + off + so + 2);
            if (pid == 3 && eid == 1) score = 3;
            else if (pid == 0) score = 2;
            else if (pid == 3 && eid == 0) score = 1; /* symbol fonts */
        } else {
            continue;
        }
        if (score < 0 || !in_range(so, sl, len)) continue;
        if (score > best) {
            best = score;
            best_off = off + so;
            best_len = sl;
            f->cmap_fmt = (int)fmt;
        }
    }
    if (best < 0) return E_FORMAT;
    f->cmap = best_off;
    f->cmap_len = best_len;
    if (f->cmap_fmt == 4 && (f->cmap_len < 16 || !in_range(14, (uint32_t)be16(data + f->cmap + 6) * 4 + 2, f->cmap_len)))
        return E_TRUNC;
    if (f->cmap_fmt == 12) {
        uint32_t ng = be32(data + f->cmap + 12);
        if (ng > f->cmap_len / 12 || !in_range(16, ng * 12u, f->cmap_len)) return E_TRUNC;
    }
    /* COLR and CPAL (optional): the version 0 part (version 1 begins with the same 14 bytes),
     * palette 0. A table that is cut short or points outside itself: no colour, no error. */
    if (!find_table(data, sz, base, "COLR", &off, &len) && len >= 14 && be16(data + off) <= 1) {
        const uint8_t *c = data + off;
        uint32_t nb = be16(c + 2), bo = be32(c + 4), lo = be32(c + 8), nl = be16(c + 12), po, pl;
        if (nb && nl && in_range(bo, nb * 6, len) && in_range(lo, nl * 4, len) &&
            !find_table(data, sz, base, "CPAL", &po, &pl) && pl >= 14 && be16(data + po) <= 1) {
            const uint8_t *p = data + po;
            uint32_t ne = be16(p + 2), np = be16(p + 4), nr = be16(p + 6), ro = be32(p + 8), first = be16(p + 12);
            if (np && in_range(12, np * 2, pl) && in_range(ro, nr * 4, pl) && first + ne <= nr) {
                f->colr = off;
                f->colr_len = len;
                f->cpal = po;
                f->cpal_len = pl;
                f->colr_bases = bo;
                f->colr_layers = lo;
                f->colr_nbases = (uint16_t)nb;
                f->colr_nlayers = (uint16_t)nl;
                f->cpal_entries = (uint16_t)ne;
                f->cpal_colors = ro + first * 4;
            }
        }
    }
    /* widest digit, for tabular figures */
    for (i = '0'; i <= '9'; i++) {
        uint32_t g = aui_ttf_glyph(f, i);
        int a = g ? aui_ttf_advance(f, g) : 0;
        if (a > f->digit_adv) f->digit_adv = a;
    }
    f->info.face = face;
    f->info.glyphs = f->nglyphs;
    f->info.units_per_em = f->upem;
    family_name(data, sz, base, -1, f->info.family, sizeof f->info.family);
    return 0;
}

uint32_t aui_ttf_glyph(const aui_font *f, uint32_t cp) {
    const uint8_t *t = f->data + f->cmap;
    uint32_t g = 0;
    if (!f->data) return 0;
    if (f->cmap_fmt == 4) {
        uint32_t segx2 = be16(t + 6), lo = 0, hi = segx2 / 2;
        if (cp > 0xFFFF) return 0;
        while (lo < hi) { /* first segment with endCode >= cp */
            uint32_t mid = (lo + hi) / 2;
            if (be16(t + 14 + 2 * mid) < cp) lo = mid + 1;
            else hi = mid;
        }
        if (lo < segx2 / 2) {
            uint32_t start_off = 16 + segx2 + 2 * lo, delta_off = 16 + 2 * segx2 + 2 * lo, ro_off = 16 + 3 * segx2 + 2 * lo;
            uint32_t start, ro;
            if (!in_range(ro_off, 2, f->cmap_len)) return 0;
            start = be16(t + start_off);
            if (cp < start) return 0;
            ro = be16(t + ro_off);
            if (ro == 0) {
                g = (cp + be16(t + delta_off)) & 0xFFFF;
            } else {
                uint32_t a = ro_off + ro + 2 * (cp - start);
                if (!in_range(a, 2, f->cmap_len)) return 0;
                g = be16(t + a);
                if (g) g = (g + be16(t + delta_off)) & 0xFFFF;
            }
        }
    } else if (f->cmap_fmt == 12) {
        uint32_t n = be32(t + 12), lo = 0, hi = n;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            const uint8_t *grp = t + 16 + 12 * mid;
            if (be32(grp + 4) < cp) lo = mid + 1;
            else hi = mid;
        }
        if (lo < n) {
            const uint8_t *grp = t + 16 + 12 * lo;
            uint32_t s = be32(grp);
            if (cp >= s) g = be32(grp + 8) + (cp - s);
        }
    }
    return g < (uint32_t)f->nglyphs ? g : 0;
}

int aui_ttf_advance(const aui_font *f, uint32_t gid) {
    uint32_t i = gid < (uint32_t)f->nhmetrics ? gid : (uint32_t)f->nhmetrics - 1;
    if (!f->data || f->nhmetrics <= 0) return 0;
    return be16(f->data + f->hmtx + 4 * i);
}

int aui_ttf_colr_layers(const aui_font *f, uint32_t gid, aui_colr_layer *out, int max) {
    const uint8_t *c, *rec;
    uint32_t lo = 0, hi, first, num, i;
    if (!f || !f->data || !f->colr || max <= 0 || gid >= (uint32_t)f->nglyphs) return 0;
    c = f->data + f->colr;
    hi = f->colr_nbases;
    if (!in_range(f->colr_bases, hi * 6, f->colr_len)) return 0;
    while (lo < hi) { /* base glyph records are sorted by glyph id */
        uint32_t mid = (lo + hi) / 2;
        if (be16(c + f->colr_bases + 6 * mid) < gid) lo = mid + 1;
        else hi = mid;
    }
    if (lo >= f->colr_nbases) return 0;
    rec = c + f->colr_bases + 6 * lo;
    first = be16(rec + 2);
    num = be16(rec + 4);
    if (be16(rec) != gid || num == 0 || first + num > f->colr_nlayers ||
        !in_range(f->colr_layers + 4 * first, 4 * num, f->colr_len))
        return 0;
    if (num > (uint32_t)max) num = (uint32_t)max;
    for (i = 0; i < num; i++) {
        const uint8_t *l = c + f->colr_layers + 4 * (first + i);
        uint32_t g = be16(l), pi = be16(l + 2);
        if (g >= (uint32_t)f->nglyphs) return 0;
        if (pi != 0xFFFF && (pi >= f->cpal_entries || !in_range(f->cpal_colors + 4 * pi, 4, f->cpal_len))) return 0;
        if (out) {
            out[i].gid = g;
            out[i].use_fg = pi == 0xFFFF;
            out[i].color = 0;
            if (pi != 0xFFFF) {
                const uint8_t *p = f->data + f->cpal + f->cpal_colors + 4 * pi;
                out[i].color = AUI_RGBA(p[2], p[1], p[0], p[3]); /* BGRA in the file */
            }
        }
    }
    return (int)num;
}

/* ------------------------------------------------------------------ outlines */

typedef struct outline_ctx {
    const aui_font *f;
    aui_seg **segs;
    size_t *cap;
    int n;
    int components;
    /* point buffers, grown per simple glyph */
    int16_t *px, *py;
    uint8_t *fl;
    size_t pcap;
} outline_ctx;

typedef struct xform { float a, b, c, d, e, f; } xform; /* x' = a x + c y + e, y' = b x + d y + f */

static int glyph_range(const aui_font *f, uint32_t gid, uint32_t *off, uint32_t *len) {
    uint32_t a, b;
    const uint8_t *l = f->data + f->loca;
    if (gid >= (uint32_t)f->nglyphs) return E_GLYPH;
    if (f->loca_long) {
        a = be32(l + 4 * gid);
        b = be32(l + 4 * gid + 4);
    } else {
        a = (uint32_t)be16(l + 2 * gid) * 2;
        b = (uint32_t)be16(l + 2 * gid + 2) * 2;
    }
    if (b < a || !in_range(a, b - a, f->glyf_len)) return E_GLYPH;
    *off = f->glyf + a;
    *len = b - a;
    return 0;
}

static int emit(outline_ctx *o, float x0, float y0, float x1, float y1) {
    aui_seg *s;
    if (o->n >= TTF_MAX_SEGS) return E_TOO_BIG;
    if ((size_t)o->n + 1 > *o->cap) {
        s = aui_grow(*o->segs, o->cap, (size_t)o->n + 1, sizeof(aui_seg));
        if (!s) return E_MEM;
        *o->segs = s;
    }
    s = *o->segs + o->n++;
    s->x0 = x0;
    s->y0 = y0;
    s->x1 = x1;
    s->y1 = y1;
    return 0;
}

static int emit_quad(outline_ctx *o, float x0, float y0, float cx, float cy, float x1, float y1) {
    float ddx = x0 - 2.0f * cx + x1, ddy = y0 - 2.0f * cy + y1;
    float dd = aui_sqrtf(ddx * ddx + ddy * ddy);
    int n = (int)aui_ceilf(aui_sqrtf(dd * 2.5f)), i, r; /* error |dd| / (4 n^2) < 0.1 px */
    float px = x0, py = y0;
    if (n < 1) n = 1;
    if (n > 64) n = 64;
    for (i = 1; i <= n; i++) {
        float t = (float)i / (float)n, mt = 1.0f - t;
        float qx = mt * mt * x0 + 2.0f * mt * t * cx + t * t * x1, qy = mt * mt * y0 + 2.0f * mt * t * cy + t * t * y1;
        if (i == n) { qx = x1; qy = y1; }
        if ((r = emit(o, px, py, qx, qy))) return r;
        px = qx;
        py = qy;
    }
    return 0;
}

static int simple_glyph(outline_ctx *o, const uint8_t *g, uint32_t len, int ncont, const xform *m) {
    uint32_t p = 10, ninstr, npts, i, k;
    int r, c, start;
    const uint8_t *ends;
    if (!in_range(p, (uint32_t)ncont * 2 + 2, len)) return E_TRUNC;
    ends = g + p;
    npts = (uint32_t)be16(ends + 2 * (ncont - 1)) + 1;
    for (c = 1; c < ncont; c++)
        if (be16(ends + 2 * c) < be16(ends + 2 * (c - 1))) return E_GLYPH;
    if (npts > TTF_MAX_POINTS) return E_TOO_BIG;
    p += (uint32_t)ncont * 2;
    ninstr = be16(g + p);
    p += 2;
    if (!in_range(p, ninstr, len)) return E_TRUNC;
    p += ninstr;
    if (npts > o->pcap) {
        int16_t *nx = realloc(o->px, npts * sizeof(int16_t)), *ny;
        uint8_t *nf;
        if (!nx) return E_MEM;
        o->px = nx;
        ny = realloc(o->py, npts * sizeof(int16_t));
        if (!ny) return E_MEM;
        o->py = ny;
        nf = realloc(o->fl, npts);
        if (!nf) return E_MEM;
        o->fl = nf;
        o->pcap = npts;
    }
    /* flags, with repeats */
    for (i = 0; i < npts;) {
        uint8_t fl;
        if (p >= len) return E_TRUNC;
        fl = g[p++];
        o->fl[i++] = fl;
        if (fl & 8) {
            uint32_t rep;
            if (p >= len) return E_TRUNC;
            rep = g[p++];
            if (rep > npts - i) return E_GLYPH;
            while (rep--) o->fl[i++] = fl;
        }
    }
    /* coordinates, x then y */
    for (k = 0; k < 2; k++) {
        int v = 0;
        uint8_t short_bit = k ? 4 : 2, same_bit = k ? 32 : 16;
        int16_t *dst = k ? o->py : o->px;
        for (i = 0; i < npts; i++) {
            uint8_t fl = o->fl[i];
            if (fl & short_bit) {
                if (p >= len) return E_TRUNC;
                v += (fl & same_bit) ? g[p] : -(int)g[p];
                p++;
            } else if (!(fl & same_bit)) {
                if (!in_range(p, 2, len)) return E_TRUNC;
                v += bes16(g + p);
                p += 2;
            }
            if (v < -32768 || v > 32767) return E_GLYPH;
            dst[i] = (int16_t)v;
        }
    }
    /* contours: quadratic B-splines, implied on-curve points between two off-curve ones */
    start = 0;
    for (c = 0; c < ncont; c++) {
        int end = be16(ends + 2 * c), cnt = end - start + 1, j;
        float sx, sy, lx, ly, cx = 0, cy = 0;
        int have_ctrl = 0;
        if (cnt < 2) { start = end + 1; continue; }
#define TX(ii) (m->a * o->px[ii] + m->c * o->py[ii] + m->e)
#define TY(ii) (m->b * o->px[ii] + m->d * o->py[ii] + m->f)
#define ON(ii) (o->fl[ii] & 1)
        if (ON(start)) {
            sx = TX(start);
            sy = TY(start);
        } else if (ON(end)) {
            sx = TX(end);
            sy = TY(end);
        } else {
            sx = 0.5f * (TX(start) + TX(end));
            sy = 0.5f * (TY(start) + TY(end));
        }
        lx = sx;
        ly = sy;
        for (j = 0; j < cnt; j++) {
            int ii = start + j;
            float x = TX(ii), y = TY(ii);
            if (j == 0 && ON(ii)) continue; /* the start point itself */
            if (ON(ii)) {
                if (have_ctrl) r = emit_quad(o, lx, ly, cx, cy, x, y);
                else r = emit(o, lx, ly, x, y);
                if (r) return r;
                lx = x;
                ly = y;
                have_ctrl = 0;
            } else {
                if (have_ctrl) {
                    float mx = 0.5f * (cx + x), my = 0.5f * (cy + y);
                    if ((r = emit_quad(o, lx, ly, cx, cy, mx, my))) return r;
                    lx = mx;
                    ly = my;
                }
                cx = x;
                cy = y;
                have_ctrl = 1;
            }
        }
        /* close back to the start */
        if (have_ctrl) r = emit_quad(o, lx, ly, cx, cy, sx, sy);
        else r = emit(o, lx, ly, sx, sy);
        if (r) return r;
#undef TX
#undef TY
#undef ON
        start = end + 1;
    }
    return 0;
}

static float f2dot14(const uint8_t *p) { return (float)bes16(p) / 16384.0f; }

static int glyph_rec(outline_ctx *o, uint32_t gid, const xform *m, int depth) {
    uint32_t off, len, p;
    const uint8_t *g;
    int ncont, r;
    if (depth > TTF_MAX_DEPTH) return E_DEPTH;
    if ((r = glyph_range(o->f, gid, &off, &len))) return r;
    if (len == 0) return 0; /* blank */
    if (len < 10) return E_TRUNC;
    g = o->f->data + off;
    ncont = bes16(g);
    if (ncont > 0) return simple_glyph(o, g, len, ncont, m);
    if (ncont == 0) return 0;
    /* compound */
    p = 10;
    for (;;) {
        uint32_t flags, cg;
        float dx, dy, a = 1, b = 0, c = 0, d = 1;
        xform n;
        if (++o->components > TTF_MAX_COMPONENTS) return E_TOO_BIG;
        if (!in_range(p, 4, len)) return E_TRUNC;
        flags = be16(g + p);
        cg = be16(g + p + 2);
        p += 4;
        if (flags & 1) { /* words */
            if (!in_range(p, 4, len)) return E_TRUNC;
            dx = bes16(g + p);
            dy = bes16(g + p + 2);
            p += 4;
        } else {
            if (!in_range(p, 2, len)) return E_TRUNC;
            dx = (int8_t)g[p];
            dy = (int8_t)g[p + 1];
            p += 2;
        }
        if (!(flags & 2)) dx = dy = 0; /* point matching: not supported, no offset */
        if (flags & 8) {
            if (!in_range(p, 2, len)) return E_TRUNC;
            a = d = f2dot14(g + p);
            p += 2;
        } else if (flags & 0x40) {
            if (!in_range(p, 4, len)) return E_TRUNC;
            a = f2dot14(g + p);
            d = f2dot14(g + p + 2);
            p += 4;
        } else if (flags & 0x80) {
            if (!in_range(p, 8, len)) return E_TRUNC;
            a = f2dot14(g + p);
            b = f2dot14(g + p + 2);
            c = f2dot14(g + p + 4);
            d = f2dot14(g + p + 6);
            p += 8;
        }
        if ((flags & 0x800) && !(flags & 0x1000)) { /* SCALED_COMPONENT_OFFSET */
            float tx = a * dx + c * dy, ty = b * dx + d * dy;
            dx = tx;
            dy = ty;
        }
        /* n = m o component */
        n.a = m->a * a + m->c * b;
        n.b = m->b * a + m->d * b;
        n.c = m->a * c + m->c * d;
        n.d = m->b * c + m->d * d;
        n.e = m->a * dx + m->c * dy + m->e;
        n.f = m->b * dx + m->d * dy + m->f;
        if ((r = glyph_rec(o, cg, &n, depth + 1))) return r;
        if (!(flags & 0x20)) break;
    }
    return 0;
}

int aui_ttf_outline(const aui_font *f, uint32_t gid, float scale, float dx, aui_seg **segs, size_t *cap) {
    outline_ctx o;
    xform m;
    int r;
    if (!f || !f->data || !(scale > 0.0f && scale < 64.0f)) return E_FORMAT;
    memset(&o, 0, sizeof o);
    o.f = f;
    o.segs = segs;
    o.cap = cap;
    m.a = scale;
    m.b = 0;
    m.c = 0;
    m.d = -scale; /* y down */
    m.e = dx;
    m.f = 0;
    r = glyph_rec(&o, gid, &m, 0);
    free(o.px);
    free(o.py);
    free(o.fl);
    return r ? r : o.n;
}

int aui_ttf_raster(const aui_font *f, uint32_t gid, float px, float dx, aui_glyph_bitmap *bm, aui_scratch *s) {
    int n, i, x0, y0, x1, y1;
    float bx0 = 1e30f, by0 = 1e30f, bx1 = -1e30f, by1 = -1e30f;
    float *acc;
    memset(bm, 0, sizeof *bm);
    if (!f || !f->data || !(px > 0.0f && px <= 2048.0f)) return E_FORMAT;
    n = aui_ttf_outline(f, gid, px / (float)f->upem, dx, &s->segs, &s->seg_cap);
    if (n < 0) return n;
    for (i = 0; i < n; i++) {
        const aui_seg *g = &s->segs[i];
        bx0 = AUI_MIN(bx0, AUI_MIN(g->x0, g->x1));
        by0 = AUI_MIN(by0, AUI_MIN(g->y0, g->y1));
        bx1 = AUI_MAX(bx1, AUI_MAX(g->x0, g->x1));
        by1 = AUI_MAX(by1, AUI_MAX(g->y0, g->y1));
    }
    if (n == 0 || bx0 >= bx1 || by0 >= by1) return 0; /* blank */
    if (!(bx0 > -4096.0f && by0 > -4096.0f && bx1 < 4096.0f && by1 < 4096.0f)) return E_TOO_BIG;
    x0 = aui_ifloor(bx0);
    y0 = aui_ifloor(by0);
    x1 = aui_iceil(bx1);
    y1 = aui_iceil(by1);
    if (x1 - x0 > TTF_MAX_BITMAP || y1 - y0 > TTF_MAX_BITMAP) return E_TOO_BIG;
    bm->w = x1 - x0;
    bm->h = y1 - y0;
    bm->left = x0;
    bm->top = y0;
    acc = aui_grow(s->acc, &s->acc_cap, (size_t)bm->w * (size_t)bm->h, sizeof(float));
    if (!acc) return E_MEM;
    s->acc = acc;
    bm->a8 = malloc((size_t)bm->w * (size_t)bm->h);
    if (!bm->a8) return E_MEM;
    aui_cover_fill(s->segs, n, x0, y0, bm->w, bm->h, bm->a8, bm->w, s->acc);
    return 0;
}

/* ------------------------------------------------------------------ atlas */

static uint32_t slot_hash(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33;
    return (uint32_t)k & (AUI_GLYPH_SLOTS - 1);
}

int aui_atlas_init(aui_atlas_t *a) {
    memset(a, 0, sizeof *a);
    a->px = calloc((size_t)AUI_ATLAS_MIN * AUI_ATLAS_MIN, 1);
    a->slots = calloc(AUI_GLYPH_SLOTS, sizeof(aui_glyph_entry));
    if (!a->px || !a->slots) {
        aui_atlas_free(a);
        return -1;
    }
    a->size = AUI_ATLAS_MIN;
    return 0;
}

void aui_atlas_free(aui_atlas_t *a) {
    free(a->px);
    free(a->slots);
    memset(a, 0, sizeof *a);
}

size_t aui_atlas_used(const aui_atlas_t *a) {
    size_t u = 0;
    int b;
    for (b = 0; b < a->size / AUI_BAND_H; b++) u += a->band[b].used_px;
    return u;
}

uint32_t aui_atlas_count(const aui_atlas_t *a) {
    uint32_t n = 0;
    int b;
    for (b = 0; b < a->size / AUI_BAND_H; b++) n += a->band[b].glyphs;
    return n;
}

static void slots_rebuild(aui_atlas_t *a, int drop_band, int drop_blank) {
    aui_glyph_entry *old = a->slots, *nw = calloc(AUI_GLYPH_SLOTS, sizeof(aui_glyph_entry));
    uint32_t i;
    if (!nw) { /* cannot rebuild: forget every entry */
        memset(old, 0, AUI_GLYPH_SLOTS * sizeof(aui_glyph_entry));
        a->nslots_used = 0;
        return;
    }
    a->nslots_used = 0;
    for (i = 0; i < AUI_GLYPH_SLOTS; i++) {
        const aui_glyph_entry *e = &old[i];
        uint32_t h;
        int atlas_glyph = e->w && !e->path;
        if (!e->key) continue;
        if (atlas_glyph && e->band == drop_band) continue;
        if (!atlas_glyph && drop_blank) continue;
        for (h = slot_hash(e->key); nw[h].key; h = (h + 1) & (AUI_GLYPH_SLOTS - 1)) {}
        nw[h] = *e;
        a->nslots_used++;
    }
    free(old);
    a->slots = nw;
}

/* frees the least recently used band not drawn in this frame; -1 if every band is in use */
static int evict_band(aui_atlas_t *a) {
    int b, best = -1, nb = a->size / AUI_BAND_H;
    for (b = 0; b < nb; b++) {
        if (a->band[b].last_use == a->frame && a->band[b].glyphs) continue;
        if (best < 0 || a->band[b].last_use < a->band[best].last_use) best = b;
    }
    if (best < 0) return -1;
    memset(a->px + (size_t)best * AUI_BAND_H * (size_t)a->size, 0, (size_t)AUI_BAND_H * (size_t)a->size);
    memset(&a->band[best], 0, sizeof a->band[best]);
    a->evictions++;
    slots_rebuild(a, best, 1);
    return best;
}

static int atlas_grow(aui_atlas_t *a) {
    int ns = a->size * 2, y;
    uint8_t *np;
    if (ns > AUI_ATLAS_MAX) return -1;
    np = calloc((size_t)ns * (size_t)ns, 1);
    if (!np) return -1;
    for (y = 0; y < a->size; y++) memcpy(np + (size_t)y * (size_t)ns, a->px + (size_t)y * (size_t)a->size, (size_t)a->size);
    free(a->px);
    a->px = np;
    a->size = ns;
    return 0;
}

/* shelf packing inside bands; w, h include the 1 px gutter */
static int place(aui_atlas_t *a, int w, int h, int *u, int *v, int *band) {
    int b, s, nb = a->size / AUI_BAND_H;
    if (h > AUI_BAND_H || w > a->size) return -1;
    for (b = 0; b < nb; b++) {
        aui_band *bd = &a->band[b];
        for (s = 0; s < bd->nshelf; s++) {
            aui_shelf *sh = &bd->shelf[s];
            if (sh->h >= h && sh->h <= h + h / 4 + 2 && sh->x + w <= a->size) {
                *u = sh->x;
                *v = sh->y;
                sh->x = (uint16_t)(sh->x + w);
                *band = b;
                return 0;
            }
        }
        if (bd->ycur + h <= AUI_BAND_H && bd->nshelf < AUI_SHELVES) {
            aui_shelf *sh = &bd->shelf[bd->nshelf++];
            sh->y = (uint16_t)(b * AUI_BAND_H + bd->ycur);
            sh->h = (uint16_t)h;
            sh->x = (uint16_t)w;
            bd->ycur += h;
            *u = 0;
            *v = sh->y;
            *band = b;
            return 0;
        }
    }
    return -1;
}

const aui_glyph_entry *aui_atlas_get(aui_atlas_t *a, const aui_font *f, int font_id, uint32_t gid, float px, int phase,
                                     aui_scratch *s) {
    uint32_t size_q = (uint32_t)(px * 4.0f + 0.5f), h, tries;
    uint64_t key = ((uint64_t)(font_id + 1) << 48) | ((uint64_t)(gid & 0xFFFF) << 24) | ((uint64_t)(size_q & 0x3FFFFF) << 2) |
                   (uint64_t)(phase & 3);
    aui_glyph_entry e, *slot;
    aui_glyph_bitmap bm;
    int r, u = 0, v = 0, band = 0, y;
    for (h = slot_hash(key); a->slots[h].key; h = (h + 1) & (AUI_GLYPH_SLOTS - 1)) {
        if (a->slots[h].key == key) {
            slot = &a->slots[h];
            if (slot->w && !slot->path) a->band[slot->band].last_use = a->frame;
            a->hits++;
            return slot;
        }
    }
    a->misses++;
    if (a->nslots_used >= AUI_GLYPH_SLOTS * 3 / 4) {
        if (evict_band(a) < 0) {
            slots_rebuild(a, -1, 1);
            if (a->nslots_used >= AUI_GLYPH_SLOTS * 3 / 4) return NULL;
        }
    }
    memset(&e, 0, sizeof e);
    e.key = key;
    r = aui_ttf_raster(f, gid, (float)size_q / 4.0f, (float)phase / 4.0f, &bm, s);
    if (r == E_TOO_BIG || (r == 0 && bm.h + 1 > AUI_BAND_H)) {
        e.path = 1; /* drawn as a PATH by the caller */
    } else if (r < 0 || bm.w == 0) {
        /* blank or broken glyph: nothing to draw */
    } else {
        for (tries = 0;; tries++) {
            if (!place(a, bm.w + 1, bm.h + 1, &u, &v, &band)) break;
            if (tries == 0 && a->size < AUI_ATLAS_MAX && !atlas_grow(a)) continue;
            if (tries < 3 && evict_band(a) >= 0) continue;
            free(bm.a8);
            return NULL; /* every band is in use by this frame */
        }
        for (y = 0; y < bm.h; y++) memcpy(a->px + (size_t)(v + y) * (size_t)a->size + u, bm.a8 + (size_t)y * (size_t)bm.w, (size_t)bm.w);
        e.u = (uint16_t)u;
        e.v = (uint16_t)v;
        e.w = (uint16_t)bm.w;
        e.h = (uint16_t)bm.h;
        e.left = (int16_t)bm.left;
        e.top = (int16_t)bm.top;
        e.band = (uint8_t)band;
        e.gen = ++a->gen_counter;
        a->band[band].glyphs++;
        a->band[band].used_px += (uint32_t)(bm.w * bm.h);
        a->band[band].last_use = a->frame;
    }
    free(bm.a8);
    for (h = slot_hash(key); a->slots[h].key; h = (h + 1) & (AUI_GLYPH_SLOTS - 1)) {}
    a->slots[h] = e;
    a->nslots_used++;
    return &a->slots[h];
}

/* ------------------------------------------------------------------ font stacks */

/* characters shown as emoji when no variation selector says otherwise (Unicode's
 * Emoji_Presentation; U+1F300..U+1FAFF taken whole) */
static const uint32_t EMOJI[][2] = {
    {0x231A, 0x231B}, {0x23E9, 0x23EC}, {0x23F0, 0x23F0}, {0x23F3, 0x23F3}, {0x25FD, 0x25FE}, {0x2614, 0x2615},
    {0x2648, 0x2653}, {0x267F, 0x267F}, {0x2693, 0x2693}, {0x26A1, 0x26A1}, {0x26AA, 0x26AB}, {0x26BD, 0x26BE},
    {0x26C4, 0x26C5}, {0x26CE, 0x26CE}, {0x26D4, 0x26D4}, {0x26EA, 0x26EA}, {0x26F2, 0x26F3}, {0x26F5, 0x26F5},
    {0x26FA, 0x26FA}, {0x26FD, 0x26FD}, {0x2705, 0x2705}, {0x270A, 0x270B}, {0x2728, 0x2728}, {0x274C, 0x274C},
    {0x274E, 0x274E}, {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2795, 0x2797}, {0x27B0, 0x27B0}, {0x27BF, 0x27BF},
    {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50}, {0x2B55, 0x2B55}, {0x1F004, 0x1F004}, {0x1F0CF, 0x1F0CF}, {0x1F18E, 0x1F18E},
    {0x1F191, 0x1F19A}, {0x1F1E6, 0x1F1FF}, {0x1F201, 0x1F201}, {0x1F21A, 0x1F21A}, {0x1F22F, 0x1F22F},
    {0x1F232, 0x1F236}, {0x1F238, 0x1F23A}, {0x1F250, 0x1F251}, {0x1F300, 0x1FAFF}};

static int emoji_default(uint32_t cp) {
    size_t i;
    for (i = 0; cp >= 0x231A && i < sizeof EMOJI / sizeof EMOJI[0]; i++)
        if (cp >= EMOJI[i][0] && cp <= EMOJI[i][1]) return 1;
    return 0;
}

/* the style's stack, then the other style's as a last resort: the first font with cp; color:
 * the first with colour layers for it */
static int find_font(aui_fonts *fs, int style, uint32_t cp, int color, int *font, uint32_t *gid) {
    int st, i;
    for (st = 0; st < 2; st++) {
        int sty = st ? !style : style;
        for (i = 0; i < fs->count[sty]; i++) {
            const aui_font *f = &fs->font[sty][i];
            uint32_t g = color && !f->colr ? 0 : aui_ttf_glyph(f, cp);
            if (g && (!color || aui_ttf_colr_layers(f, g, NULL, AUI_COLR_LAYERS) > 0)) {
                *font = sty * AUI_FONT_STACK + i;
                *gid = g;
                return 1;
            }
        }
    }
    return 0;
}

void aui_fonts_find(aui_fonts *fs, int style, uint32_t cp, int emoji, int *font, uint32_t *gid) {
    *font = -1;
    *gid = 0;
    if ((emoji && find_font(fs, style, cp, 1, font, gid)) || find_font(fs, style, cp, 0, font, gid)) return;
    if (fs->count[style]) *font = style * AUI_FONT_STACK; /* .notdef of the first font there is */
    else if (fs->count[!style]) *font = (!style) * AUI_FONT_STACK;
}

void aui_fonts_lookup(aui_fonts *fs, int style, uint32_t cp, int *font, uint32_t *gid) {
    aui_cp_entry *ce = &fs->cp_cache[style][cp & (AUI_CP_CACHE - 1)];
    if (ce->cp == cp && ce->font) {
        *font = ce->font - 1;
        *gid = ce->gid;
        return;
    }
    aui_fonts_find(fs, style, cp, emoji_default(cp), font, gid);
    if (*font < 0) return;
    ce->cp = cp;
    ce->font = (uint16_t)(*font + 1);
    ce->gid = (uint16_t)*gid;
}

void aui_fonts_free(aui_fonts *fs) {
    int s, i;
    for (s = 0; s < 2; s++)
        for (i = 0; i < fs->count[s]; i++) aui_plat_unmap(&fs->font[s][i].map);
    aui_atlas_free(&fs->atlas);
}

static int font_push(aui_ctx *ctx, int style, const uint8_t *data, size_t size, int face, const char *family,
                     const char *name, aui_mapped *map) {
    aui_fonts *fs = &ctx->fonts;
    aui_font *f;
    int r;
    if (style < 0 || style > 1) return E_FORMAT;
    if (fs->count[style] >= AUI_FONT_STACK) return E_TOO_BIG;
    f = &fs->font[style][fs->count[style]];
    r = aui_ttf_open(f, data, size, face, family);
    if (r) {
        memset(f, 0, sizeof *f);
        return r;
    }
    if (map) f->map = *map;
    snprintf(f->info.path, sizeof f->info.path, "%s", name ? name : "(memory)");
    fs->count[style]++;
    memset(fs->cp_cache[style], 0, sizeof fs->cp_cache[style]);
    memset(fs->cp_cache[!style], 0, sizeof fs->cp_cache[!style]);
    return 0;
}

int aui_font_add_memory(aui_ctx *ctx, int style, const uint8_t *data, size_t size, int face, const char *name) {
    if (!ctx || !data) return E_FORMAT;
    return font_push(ctx, style, data, size, face, NULL, name, NULL);
}

int aui_font_add(aui_ctx *ctx, int style, const char *path, int face, const char *family) {
    aui_mapped m;
    int r;
    if (!ctx || !path) return E_FORMAT;
    if (aui_plat_map(path, &m)) return E_FORMAT;
    r = font_push(ctx, style, m.data, m.size, face, family, path, &m);
    if (r) aui_plat_unmap(&m);
    return r;
}

int aui_font_autodetect(aui_ctx *ctx) {
    static char paths[16][AUI_PATH_MAX];
    int style, i, n, loaded = 0;
    if (!ctx) return 0;
    for (style = 0; style < 2; style++) {
        if (ctx->fonts.count[style]) continue;
        n = aui_plat_font_candidates(style, paths, 16);
        for (i = 0; i < n && ctx->fonts.count[style] < AUI_FONT_STACK; i++) {
            aui_font *f;
            if (aui_font_add(ctx, style, paths[i], 0, NULL)) continue;
            f = &ctx->fonts.font[style][ctx->fonts.count[style] - 1];
            if (ctx->fonts.count[style] == AUI_FONT_STACK && !f->colr) { /* the last place: a colour font's */
                aui_plat_unmap(&f->map);
                memset(f, 0, sizeof *f);
                ctx->fonts.count[style]--;
                continue;
            }
            loaded++;
        }
    }
    return loaded;
}

int aui_font_count(aui_ctx *ctx, int style) { return ctx && style >= 0 && style < 2 ? ctx->fonts.count[style] : 0; }

const aui_font_info *aui_font_get(aui_ctx *ctx, int style, int index) {
    if (!ctx || style < 0 || style > 1 || index < 0 || index >= ctx->fonts.count[style]) return NULL;
    return &ctx->fonts.font[style][index].info;
}
