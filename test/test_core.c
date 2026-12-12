/*
 * test_core.c - unit tests of Acuens UI.
 *
 *   UTF-8 (RFC 3629, maximal subparts); a synthetic TrueType font and collection built here
 *   (simple, implied on-curve, compound with scale and 2 x 2 matrix, a cyclic compound, a
 *   huge glyph, cmap formats 4 and 12, short and long loca), and at least 200 malformed
 *   variants of it and of the system's fonts, which must fail cleanly (run under ASan and
 *   UBSan on Linux); analytic coverage against exact areas; every SIMD kernel against the
 *   scalar reference; partial rasterization equal to full rasterization; dirty tracking and
 *   the image command's defined bytes; the virtual table, text editing with multi-byte
 *   characters, IME composition, the image viewport (fractional wheel zoom), the popup menu
 *   drawn by the UI (mouse, keyboard, danger items, shortcut hints, edges, focus loss,
 *   modality), tooltips (hover delay with one wake-up and none once shown, warm hover,
 *   hidden by a press, a menu, focus loss or leaving, kept inside the window, the hint after a
 *   tab), the window frame's hit regions, border and buttons, focus traversal, atlas
 *   eviction; the SVG path engine (every command, absolute and relative, compact numbers
 *   and arc flags, reflected controls, closing, a dot, a circle's area within 2 %, cubics
 *   flattened within 0.1 pixel, 400 malformed, huge, truncated and very long paths) and
 *   atan2; the 61 icons (all drawn, inside their margin, named); the 12 vector cursors at
 *   32, 48 and 64 px in both themes (hotspot, light rim and dark body, a soft black shadow
 *   that fades out inside the image, clear background, premultiplied, BGRA = RGBA), the 48
 *   frames of progress and wait (all different, the loop closing as smoothly as it runs, a
 *   fading clay comet) and the frame for a clock; on Linux, X11 wire encoding.
 *
 *   test_core [--fuzz N]     N malformed vectors per seed font (default 400)
 */
#include "../src/aui_internal.h"

#include <stdio.h>

static int checks, failures;
#define CHECK(c, ...)                                         \
    do {                                                      \
        checks++;                                             \
        if (!(c)) {                                           \
            failures++;                                       \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
            fprintf(stderr, __VA_ARGS__);                     \
            fprintf(stderr, "\n");                            \
        }                                                     \
    } while (0)

static uint32_t rng = 12345u;
static uint32_t rnd(void) {
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}
static float rndf(float a, float b) { return a + (b - a) * (float)(rnd() >> 8) / 16777216.0f; }

/* ------------------------------------------------------------------ UTF-8 */

static void test_utf8(void) {
    static const struct { const char *s; int len, n; uint32_t cp; } v[] = {
        {"A", 1, 1, 'A'},
        {"\xC3\xA9", 2, 2, 0xE9},
        {"\xE4\xB8\xAD", 3, 3, 0x4E2D},
        {"\xF0\x9F\x98\x80", 4, 4, 0x1F600},
        {"\xF4\x8F\xBF\xBF", 4, 4, 0x10FFFF},
        {"\x80", 1, 1, 0xFFFD},             /* lone continuation */
        {"\xC0\x80", 2, 1, 0xFFFD},         /* overlong lead */
        {"\xC1\xBF", 2, 1, 0xFFFD},
        {"\xE0\x80\x80", 3, 1, 0xFFFD},     /* overlong 3-byte: E0 then 80 is not a valid second byte */
        {"\xED\xA0\x80", 3, 1, 0xFFFD},     /* surrogate */
        {"\xF4\x90\x80\x80", 4, 1, 0xFFFD}, /* > U+10FFFF */
        {"\xF5\x80", 2, 1, 0xFFFD},
        {"\xE4\xB8", 2, 2, 0xFFFD},         /* truncated: the maximal subpart */
        {"\xE4\x41", 2, 1, 0xFFFD},
        {"\xF0\x9F\x98\x41", 4, 3, 0xFFFD},
        {"\xFF", 1, 1, 0xFFFD},
    };
    size_t i;
    uint32_t cp;
    char b[4];
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        int n = aui_utf8_decode(v[i].s, v[i].len, &cp);
        CHECK(n == v[i].n && cp == v[i].cp, "utf8 vector %d: n %d cp %X", (int)i, n, (unsigned)cp);
    }
    for (cp = 0; cp <= 0x10FFFF; cp += (cp < 0x3000 ? 1 : 97)) {
        uint32_t back;
        int n = aui_utf8_encode(cp, b), m = aui_utf8_decode(b, n, &back);
        if (cp >= 0xD800 && cp < 0xE000) CHECK(back == 0xFFFD, "surrogate encodes as U+FFFD");
        else CHECK(m == n && back == cp, "round trip %X", (unsigned)cp);
    }
    CHECK(aui_utf8_prev("a\xE4\xB8\xAD", 4) == 1, "prev skips a 3-byte character");
    CHECK(aui_utf8_next("\xE4\xB8\xAD" "b", 4, 0) == 3, "next skips a 3-byte character");
}

/* ------------------------------------------------------------------ a synthetic font */

typedef struct buf { uint8_t *p; size_t n, cap; } buf;

static void put(buf *b, const void *d, size_t n) {
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 256;
        b->p = realloc(b->p, b->cap);
    }
    memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void u8(buf *b, unsigned v) { uint8_t x = (uint8_t)v; put(b, &x, 1); }
static void u16(buf *b, unsigned v) { u8(b, v >> 8); u8(b, v & 0xFF); }
static void u32(buf *b, uint32_t v) { u16(b, v >> 16); u16(b, v & 0xFFFF); }
static void pad4(buf *b) { while (b->n & 3) u8(b, 0); }
static void set16(buf *b, size_t at, unsigned v) { b->p[at] = (uint8_t)(v >> 8); b->p[at + 1] = (uint8_t)v; }

/* glyph 0 box with a hole, 1 square, 2 circle of off-curve points, 3 compound, 4 cyclic,
 * 5 blank, 6 huge, 7 square for U+1F600 */
static void simple_glyph(buf *g, const int *pts, const int *on, const int *ends, int ncont) {
    int i, npts = ends[ncont - 1] + 1, minx = 99999, miny = 99999, maxx = -99999, maxy = -99999, px = 0, py = 0;
    for (i = 0; i < npts; i++) {
        minx = AUI_MIN(minx, pts[2 * i]);
        maxx = AUI_MAX(maxx, pts[2 * i]);
        miny = AUI_MIN(miny, pts[2 * i + 1]);
        maxy = AUI_MAX(maxy, pts[2 * i + 1]);
    }
    u16(g, (unsigned)ncont);
    u16(g, (unsigned)(int16_t)minx);
    u16(g, (unsigned)(int16_t)miny);
    u16(g, (unsigned)(int16_t)maxx);
    u16(g, (unsigned)(int16_t)maxy);
    for (i = 0; i < ncont; i++) u16(g, (unsigned)ends[i]);
    u16(g, 0); /* no instructions */
    for (i = 0; i < npts; i++) u8(g, on[i] ? 1 : 0); /* long coordinates for every point */
    for (i = 0; i < npts; i++) { u16(g, (unsigned)(int16_t)(pts[2 * i] - px)); px = pts[2 * i]; }
    for (i = 0; i < npts; i++) { u16(g, (unsigned)(int16_t)(pts[2 * i + 1] - py)); py = pts[2 * i + 1]; }
}

static void build_glyphs(buf *glyf, uint32_t *loca) {
    static const int box[] = {50, 0, 50, 700, 450, 700, 450, 0, 100, 50, 400, 50, 400, 650, 100, 650};
    static const int box_on[] = {1, 1, 1, 1, 1, 1, 1, 1}, box_end[] = {3, 7};
    static const int sq[] = {100, 100, 100, 900, 900, 900, 900, 100}, sq_on[] = {1, 1, 1, 1}, sq_end[] = {3};
    static const int circ[] = {500, 100, 783, 217, 900, 500, 783, 783, 500, 900, 217, 783, 100, 500, 217, 217};
    static const int circ_on[] = {0, 0, 0, 0, 0, 0, 0, 0}, circ_end[] = {7};
    static const int huge[] = {-16000, -16000, -16000, 16000, 16000, 16000, 16000, -16000}, huge_end[] = {3};
    int i;
    for (i = 0; i < 8; i++) {
        loca[i] = (uint32_t)glyf->n;
        switch (i) {
        case 0: simple_glyph(glyf, box, box_on, box_end, 2); break;
        case 1: case 7: simple_glyph(glyf, sq, sq_on, sq_end, 1); break;
        case 2: simple_glyph(glyf, circ, circ_on, circ_end, 1); break;
        case 3: /* compound: glyph 1 at (+100, 0) scaled 0.5, then glyph 2 through a 2 x 2 matrix */
            u16(glyf, 0xFFFF);
            u16(glyf, 0); u16(glyf, 0); u16(glyf, 1000); u16(glyf, 1000);
            u16(glyf, 0x0001 | 0x0002 | 0x0008 | 0x0020); u16(glyf, 1); u16(glyf, 100); u16(glyf, 0); u16(glyf, 0x2000);
            u16(glyf, 0x0001 | 0x0002 | 0x0080); u16(glyf, 2); u16(glyf, 0); u16(glyf, 50);
            u16(glyf, 0x3000); u16(glyf, 0x0400); u16(glyf, 0); u16(glyf, 0x2000);
            break;
        case 4: /* refers to itself */
            u16(glyf, 0xFFFF);
            u16(glyf, 0); u16(glyf, 0); u16(glyf, 1000); u16(glyf, 1000);
            u16(glyf, 0x0002); u16(glyf, 4); u8(glyf, 10); u8(glyf, 0);
            break;
        case 5: break; /* blank */
        case 6: simple_glyph(glyf, huge, sq_on, huge_end, 1); break;
        default: break;
        }
        pad4(glyf);
    }
    loca[8] = (uint32_t)glyf->n;
}

/* one face whose table offsets start at base; loca_long: 32-bit loca */
static void build_face(buf *f, uint32_t base, const char *family, int loca_long) {
    enum { NT = 9 };
    static const char *tags[NT] = {"OS/2", "cmap", "glyf", "head", "hhea", "hmtx", "loca", "maxp", "name"};
    buf t[NT];
    uint32_t loca[9], off;
    int i, k;
    memset(t, 0, sizeof t);
    build_glyphs(&t[2], loca);
    /* OS/2 (version 4, typo metrics used) */
    u16(&t[0], 4);
    while (t[0].n < 96) u8(&t[0], 0);
    set16(&t[0], 62, 0x80);    /* USE_TYPO_METRICS */
    set16(&t[0], 68, 800);     /* sTypoAscender */
    set16(&t[0], 70, 0x10000 - 200); /* sTypoDescender */
    set16(&t[0], 72, 100);     /* sTypoLineGap */
    /* cmap: (3,1) format 4 and (3,10) format 12 */
    {
        static const unsigned cps[] = {' ', 'A', 'H', 'O', 'X', 0xC7};
        static const unsigned gids[] = {5, 1, 6, 2, 4, 3};
        buf *c = &t[1];
        int nseg = 7;
        u16(c, 0); u16(c, 2);
        u16(c, 3); u16(c, 1); u32(c, 20);
        u16(c, 3); u16(c, 10); u32(c, 20 + 16 + nseg * 8);
        u16(c, 4); u16(c, (unsigned)(16 + nseg * 8)); u16(c, 0);
        u16(c, (unsigned)nseg * 2); u16(c, 8); u16(c, 2); u16(c, (unsigned)nseg * 2 - 8);
        for (i = 0; i < 6; i++) u16(c, cps[i]);
        u16(c, 0xFFFF);
        u16(c, 0);
        for (i = 0; i < 6; i++) u16(c, cps[i]);
        u16(c, 0xFFFF);
        for (i = 0; i < 6; i++) u16(c, (gids[i] - cps[i]) & 0xFFFF);
        u16(c, 1);
        for (i = 0; i < 7; i++) u16(c, 0);
        u16(c, 12); u16(c, 0); u32(c, 16 + 12 * 7); u32(c, 0); u32(c, 7);
        for (i = 0; i < 6; i++) { u32(c, cps[i]); u32(c, cps[i]); u32(c, gids[i]); }
        u32(c, 0x1F600); u32(c, 0x1F600); u32(c, 7);
    }
    /* head */
    u32(&t[3], 0x00010000); u32(&t[3], 0); u32(&t[3], 0); u32(&t[3], 0x5F0F3CF5);
    u16(&t[3], 0); u16(&t[3], 1000);
    for (i = 0; i < 8; i++) u16(&t[3], 0);
    u16(&t[3], 0); u16(&t[3], 0); u16(&t[3], 1000); u16(&t[3], 1000);
    u16(&t[3], 0); u16(&t[3], 8); u16(&t[3], 2);
    u16(&t[3], loca_long ? 1 : 0); u16(&t[3], 0);
    /* hhea */
    u32(&t[4], 0x00010000); u16(&t[4], 900); u16(&t[4], 0x10000 - 250); u16(&t[4], 0);
    for (i = 0; i < 12; i++) u16(&t[4], 0);
    u16(&t[4], 8);
    /* hmtx: advance 1000 except the blank (500) */
    for (i = 0; i < 8; i++) { u16(&t[5], i == 5 ? 500 : 1000); u16(&t[5], 100); }
    /* loca */
    for (i = 0; i < 9; i++) {
        if (loca_long) u32(&t[6], loca[i]);
        else u16(&t[6], loca[i] / 2);
    }
    /* maxp 0.5 */
    u32(&t[7], 0x00005000); u16(&t[7], 8);
    /* name: family (1) in UTF-16BE */
    {
        size_t l = strlen(family);
        u16(&t[8], 0); u16(&t[8], 1); u16(&t[8], 6 + 12);
        u16(&t[8], 3); u16(&t[8], 1); u16(&t[8], 0x409); u16(&t[8], 1); u16(&t[8], (unsigned)(l * 2)); u16(&t[8], 0);
        for (i = 0; i < (int)l; i++) u16(&t[8], (unsigned char)family[i]);
    }
    /* directory */
    u32(f, 0x00010000); u16(f, NT); u16(f, 128); u16(f, 3); u16(f, NT * 16 - 128);
    off = base + 12 + NT * 16;
    for (i = 0; i < NT; i++) {
        put(f, tags[i], 4);
        u32(f, 0);
        u32(f, off);
        u32(f, (uint32_t)t[i].n);
        off += (uint32_t)((t[i].n + 3) & ~(size_t)3);
    }
    for (i = 0; i < NT; i++) {
        put(f, t[i].p, t[i].n);
        pad4(f);
        free(t[i].p);
    }
    (void)k;
}

static buf make_ttf(int loca_long) {
    buf f;
    memset(&f, 0, sizeof f);
    build_face(&f, 0, "AuiTest", loca_long);
    return f;
}

static buf make_ttc(void) {
    buf f, a, b;
    memset(&f, 0, sizeof f);
    memset(&a, 0, sizeof a);
    memset(&b, 0, sizeof b);
    build_face(&a, 20, "AuiTest", 1);
    build_face(&b, 20 + (uint32_t)a.n, "AuiTest Two", 0);
    put(&f, "ttcf", 4);
    u32(&f, 0x00010000);
    u32(&f, 2);
    u32(&f, 20);
    u32(&f, 20 + (uint32_t)a.n);
    put(&f, a.p, a.n);
    put(&f, b.p, b.n);
    free(a.p);
    free(b.p);
    return f;
}

static float coverage_sum(const aui_glyph_bitmap *bm) {
    float s = 0;
    int i;
    for (i = 0; i < bm->w * bm->h; i++) s += (float)bm->a8[i] / 255.0f;
    return s;
}

static void test_font(void) {
    aui_font f;
    aui_scratch s;
    aui_glyph_bitmap bm;
    int lo, r, n;
    char fam[64];
    memset(&s, 0, sizeof s);
    for (lo = 0; lo < 2; lo++) {
        buf b = make_ttf(lo);
        r = aui_ttf_open(&f, b.p, b.n, 0, NULL);
        CHECK(r == 0, "synthetic font opens (loca %s): %d", lo ? "long" : "short", r);
        if (r) { free(b.p); continue; }
        CHECK(f.upem == 1000 && f.nglyphs == 8 && f.ascender == 800 && f.descender == -200, "head, maxp, OS/2 typo metrics");
        CHECK(!strcmp(f.info.family, "AuiTest"), "family from name: %s", f.info.family);
        CHECK(aui_ttf_glyph(&f, 'A') == 1 && aui_ttf_glyph(&f, 'O') == 2 && aui_ttf_glyph(&f, 0xC7) == 3, "cmap lookups");
        CHECK(aui_ttf_glyph(&f, 0x1F600) == 7, "cmap format 12 reaches U+1F600");
        CHECK(aui_ttf_glyph(&f, 'B') == 0 && aui_ttf_glyph(&f, 0x10FFFF) == 0, "missing code points give 0");
        CHECK(aui_ttf_advance(&f, 5) == 500 && aui_ttf_advance(&f, 1) == 1000, "hmtx");
        /* square 100..900 of 1000 at 100 px: 80 x 80 px fully covered */
        r = aui_ttf_raster(&f, 1, 100, 0, &bm, &s);
        CHECK(r == 0 && bm.w == 80 && bm.h == 80 && bm.left == 10 && bm.top == -90, "square bitmap %dx%d at %d,%d", bm.w, bm.h, bm.left, bm.top);
        CHECK(r == 0 && bm.a8 && bm.a8[0] == 255 && bm.a8[80 * 80 - 1] == 255 && coverage_sum(&bm) > 6399.0f, "square fully covered");
        free(bm.a8);
        /* subpixel offset 0.5: edges half covered */
        r = aui_ttf_raster(&f, 1, 100, 0.5f, &bm, &s);
        CHECK(r == 0 && bm.w == 81 && bm.a8[40 * 81] >= 127 && bm.a8[40 * 81] <= 128 && bm.a8[40 * 81 + 80] >= 127,
              "half-pixel edges: %d", r == 0 ? bm.a8[40 * 81] : -1);
        free(bm.a8);
        /* box with a hole: the hole stays empty (non-zero winding with opposite contours) */
        r = aui_ttf_raster(&f, 0, 100, 0, &bm, &s);
        CHECK(r == 0 && bm.a8[(bm.h / 2) * bm.w + bm.w / 2] == 0 && bm.a8[(bm.h / 2) * bm.w + 1] == 255, "contour hole");
        free(bm.a8);
        /* an octagon of off-curve points: quadratic splines through the implied midpoints, a
         * near-circle of radius about 37 px, inside the octagon's 40 px corners */
        r = aui_ttf_raster(&f, 2, 100, 0, &bm, &s);
        CHECK(r == 0 && coverage_sum(&bm) > 3.14159f * 36 * 36 && coverage_sum(&bm) < 3.14159f * 38 * 38,
              "implied on-curve points: area %.1f", r == 0 ? (double)coverage_sum(&bm) : -1.0);
        free(bm.a8);
        /* compound */
        n = aui_ttf_outline(&f, 3, 0.1f, 0, &s.segs, &s.seg_cap);
        CHECK(n > 4, "compound glyph outline: %d segments", n);
        r = aui_ttf_raster(&f, 3, 100, 0, &bm, &s);
        /* square scaled 0.5 at +100: x 15..55; the near-circle (x 130..870) through x' = 0.75 x:
         * x 9.75..65.25 px */
        CHECK(r == 0 && bm.left >= 9 && bm.left <= 10 && bm.left + bm.w >= 65 && bm.left + bm.w <= 67,
              "compound raster %d (%dx%d at %d)", r, bm.w, bm.h, bm.left);
        free(bm.a8);
        /* cyclic compound: refused at the depth limit */
        n = aui_ttf_outline(&f, 4, 0.1f, 0, &s.segs, &s.seg_cap);
        CHECK(n < 0, "cyclic compound refused (%d)", n);
        /* huge glyph: too big for a bitmap, still an outline */
        r = aui_ttf_raster(&f, 6, 100, 0, &bm, &s);
        CHECK(r < 0 && !bm.a8, "huge glyph refused as a bitmap");
        CHECK(aui_ttf_outline(&f, 6, 0.01f, 0, &s.segs, &s.seg_cap) == 4, "huge glyph outline");
        /* blank */
        r = aui_ttf_raster(&f, 5, 100, 0, &bm, &s);
        CHECK(r == 0 && bm.w == 0 && !bm.a8, "blank glyph");
        free(b.p);
    }
    {
        buf c = make_ttc();
        CHECK(aui_ttf_faces(c.p, c.n) == 2, "collection: 2 faces");
        CHECK(aui_ttf_family(c.p, c.n, 1, fam, sizeof fam) == 0 && !strcmp(fam, "AuiTest Two"), "second face family %s", fam);
        r = aui_ttf_open(&f, c.p, c.n, -1, "auitest two");
        CHECK(r == 0 && f.info.face == 1, "face chosen by family name (case-insensitive)");
        r = aui_ttf_open(&f, c.p, c.n, 1, NULL);
        CHECK(r == 0 && !f.loca_long && aui_ttf_glyph(&f, 'A') == 1, "second face, short loca");
        r = aui_ttf_open(&f, c.p, c.n, 2, NULL);
        CHECK(r < 0, "face index out of range refused");
        free(c.p);
    }
    aui_scratch_free(&s);
}

/* ------------------------------------------------------------------ fuzzing */

static long fuzz_vectors, fuzz_opened;

static void exercise(const uint8_t *d, size_t n, aui_scratch *s) {
    static const uint32_t cps[] = {'A', 'O', 0xC7, 'X', 'H', ' ', 0x6C38, 0x1F600, 0x10FFFF, 0xFFFF, 0};
    int faces = aui_ttf_faces(d, n), face;
    if (faces > 3) faces = 3;
    for (face = 0; face < (faces ? faces : 1); face++) {
        aui_font f;
        uint32_t g;
        size_t k;
        if (aui_ttf_open(&f, d, n, face, NULL)) continue;
        fuzz_opened++;
        for (k = 0; k < sizeof cps / sizeof cps[0]; k++) aui_ttf_glyph(&f, cps[k]);
        for (g = 0; g < (uint32_t)AUI_MIN(f.nglyphs, 24); g++) {
            aui_glyph_bitmap bm;
            aui_ttf_advance(&f, g);
            if (!aui_ttf_raster(&f, g, 16, 0.25f, &bm, s)) free(bm.a8);
            if (!aui_ttf_raster(&f, g, 300, 0, &bm, s)) free(bm.a8);
        }
    }
}

/* every vector lives in its own exact-size heap block: ASan sees the slightest over-read */
static void run_vector(const uint8_t *seed, size_t n, aui_scratch *s, int kind) {
    uint8_t *d = malloc(n ? n : 1);
    size_t i;
    if (!d) return;
    memcpy(d, seed, n);
    switch (kind) {
    /* (random numbers are drawn into variables first: AUI_MIN evaluates its arguments twice) */
    case 0: { /* random byte flips */
        size_t flips = 1 + rnd() % 8;
        for (i = 0; i < flips; i++) d[rnd() % n] ^= (uint8_t)(1 + rnd() % 255);
        break;
    }
    case 1: { /* extreme 16/32-bit values at random aligned places */
        size_t words = 1 + rnd() % 4;
        for (i = 0; i < words; i++) {
            size_t at = (rnd() % (n / 2)) * 2;
            uint32_t v = (rnd() & 1) ? 0xFFFFFFFFu : (rnd() & 1) ? 0x7FFFFFFFu : 0x80000000u;
            if (at + 4 <= n) memcpy(d + at, &v, 4);
        }
        break;
    }
    case 2: { /* a random window of garbage */
        size_t at = rnd() % n, want = 1 + rnd() % 64, len = AUI_MIN(n - at, want);
        for (i = 0; i < len; i++) d[at + i] = (uint8_t)rnd();
        break;
    }
    default: break;
    }
    exercise(d, n, s);
    free(d);
    fuzz_vectors++;
}

static void fuzz_seed(const uint8_t *seed, size_t n, int count, aui_scratch *s) {
    int i;
    for (i = 0; i < count; i++) {
        if (i % 4 == 3) { /* truncation */
            size_t len = (size_t)((uint64_t)n * (uint64_t)(i + 1) / (uint64_t)(count + 1));
            uint8_t *d = malloc(len ? len : 1);
            if (!d) continue;
            memcpy(d, seed, len);
            exercise(d, len, s);
            free(d);
            fuzz_vectors++;
        } else {
            run_vector(seed, n, s, i % 4);
        }
    }
}

static void test_fuzz(int count) {
    aui_scratch s;
    buf a = make_ttf(1), b = make_ttf(0), c = make_ttc();
    char paths[8][AUI_PATH_MAX];
    int n, i, seeds = 3;
    memset(&s, 0, sizeof s);
    rng = 0xC0FFEEu;
    fuzz_seed(a.p, a.n, count, &s);
    fuzz_seed(b.p, b.n, count, &s);
    fuzz_seed(c.p, c.n, count, &s);
    /* targeted vectors: hostile counts and offsets in the directory, loca and glyphs */
    {
        static const size_t spots[] = {4, 5, 12 + 8, 12 + 12, 12 + 16 * 2 + 12, 12 + 16 * 6 + 8};
        size_t k;
        for (k = 0; k < sizeof spots / sizeof spots[0]; k++) {
            uint8_t *d = malloc(a.n);
            memcpy(d, a.p, a.n);
            memset(d + spots[k], 0xFF, 2);
            exercise(d, a.n, &s);
            free(d);
            fuzz_vectors++;
        }
    }
    /* the system's own fonts, the small ones, as seeds */
    n = aui_plat_font_candidates(AUI_FONT_UI, paths, 8);
    for (i = 0; i < n && seeds < 5; i++) {
        aui_mapped m;
        if (aui_plat_map(paths[i], &m)) continue;
        if (m.size <= 4u * 1024 * 1024) {
            fuzz_seed(m.data, m.size, count / 2, &s);
            seeds++;
        }
        aui_plat_unmap(&m);
    }
    printf("fuzz: %ld malformed font vectors from %d seed fonts (%ld opened and exercised): no crash\n", fuzz_vectors,
           seeds, fuzz_opened);
    CHECK(fuzz_vectors >= 200, "at least 200 malformed vectors (%ld)", fuzz_vectors);
    free(a.p);
    free(b.p);
    free(c.p);
    aui_scratch_free(&s);
}

/* ------------------------------------------------------------------ coverage */

static void test_coverage(void) {
    aui_seg sq[4];
    uint8_t out[16 * 16];
    float acc[16 * 16];
    int x, y, ok = 1;
    /* rectangle from (2.25, 3.5) to (9.75, 7.0): exact area per pixel */
    float x0 = 2.25f, y0 = 3.5f, x1 = 9.75f, y1 = 7.0f;
    sq[0].x0 = x0; sq[0].y0 = y0; sq[0].x1 = x1; sq[0].y1 = y0;
    sq[1].x0 = x1; sq[1].y0 = y0; sq[1].x1 = x1; sq[1].y1 = y1;
    sq[2].x0 = x1; sq[2].y0 = y1; sq[2].x1 = x0; sq[2].y1 = y1;
    sq[3].x0 = x0; sq[3].y0 = y1; sq[3].x1 = x0; sq[3].y1 = y0;
    aui_cover_fill(sq, 4, 0, 0, 16, 16, out, 16, acc);
    for (y = 0; y < 16; y++)
        for (x = 0; x < 16; x++) {
            float cx = AUI_MAX(0.0f, AUI_MIN((float)x + 1, x1) - AUI_MAX((float)x, x0));
            float cy = AUI_MAX(0.0f, AUI_MIN((float)y + 1, y1) - AUI_MAX((float)y, y0));
            int want = (int)(cx * cy * 255.0f + 0.5f), got = out[y * 16 + x];
            if (got < want - 1 || got > want + 1) ok = 0;
        }
    CHECK(ok, "rectangle coverage equals the exact area of every pixel");
    /* a triangle: the coverage sums to its area */
    {
        aui_seg t[3];
        float sum = 0;
        t[0].x0 = 1.3f; t[0].y0 = 1.1f; t[0].x1 = 14.2f; t[0].y1 = 4.7f;
        t[1].x0 = 14.2f; t[1].y0 = 4.7f; t[1].x1 = 5.5f; t[1].y1 = 14.9f;
        t[2].x0 = 5.5f; t[2].y0 = 14.9f; t[2].x1 = 1.3f; t[2].y1 = 1.1f;
        aui_cover_fill(t, 3, 0, 0, 16, 16, out, 16, acc);
        for (x = 0; x < 256; x++) sum += (float)out[x] / 255.0f;
        {
            float area = 0.5f * aui_absf((14.2f - 1.3f) * (14.9f - 1.1f) - (5.5f - 1.3f) * (4.7f - 1.1f));
            CHECK(aui_absf(sum - area) < 0.6f, "triangle coverage %.3f vs area %.3f", (double)sum, (double)area);
        }
    }
    /* rows asked for separately give the same bytes as all rows at once */
    {
        uint8_t part[16 * 16];
        aui_seg t[3];
        t[0].x0 = -5; t[0].y0 = 0.3f; t[0].x1 = 30; t[0].y1 = 9.1f;
        t[1].x0 = 30; t[1].y0 = 9.1f; t[1].x1 = 3; t[1].y1 = 15.6f;
        t[2].x0 = 3; t[2].y0 = 15.6f; t[2].x1 = -5; t[2].y1 = 0.3f;
        aui_cover_fill(t, 3, 0, 0, 16, 16, out, 16, acc);
        for (y = 0; y < 16; y += 5) aui_cover_fill(t, 3, 0, y, 16, AUI_MIN(5, 16 - y), part + y * 16, 16, acc);
        CHECK(!memcmp(out, part, sizeof out), "coverage independent of the rows requested");
        aui_cover_fill(t, 3, 0, 0, 9, 16, part, 16, acc);
        for (y = 0, ok = 1; y < 16; y++) ok &= !memcmp(out + y * 16, part + y * 16, 9);
        CHECK(ok, "coverage independent of the columns requested");
    }
}

/* ------------------------------------------------------------------ SIMD kernels */

static void test_kernels(void) {
    const aui_kernels *ref = aui_kernels_for(AUI_SIMD_SCALAR);
    int lvl, iter, tested = 0;
    uint32_t d0[80], d1[80], src[80];
    uint8_t m0[80], m1[80], f0[80], f1[80], s0[80], s1[80], img[16 * 16 * 4];
    for (lvl = 1; lvl <= 3; lvl++) {
        const aui_kernels *k = aui_kernels_for(lvl);
        int maxd = 0;
        if (!k) continue;
        tested++;
        for (iter = 0; iter < 3000; iter++) {
            int n = 1 + (int)(rnd() % 67), i, kind = iter % 7;
            uint32_t c = rnd(), c2 = rnd();
            aui_rrect_params p;
            for (i = 0; i < 80; i++) {
                d0[i] = d1[i] = rnd() | 0xFF000000u;
                src[i] = rnd();
                m0[i] = (uint8_t)(rnd() % 4 == 0 ? 0 : rnd() % 4 == 0 ? 255 : rnd());
                m1[i] = (uint8_t)rnd();
            }
            for (i = 0; i < 80; i++) { /* premultiplied sources */
                uint32_t a = src[i] >> 24, r = 0;
                int ch;
                for (ch = 0; ch < 24; ch += 8) r |= aui_div255(((src[i] >> ch) & 0xFF) * a) << ch;
                src[i] = r | a << 24;
            }
            c = aui_pack_premul(c, 0);
            c2 = aui_pack_premul(c2, 0);
            switch (kind) {
            case 0: ref->fill(d0, n, c); k->fill(d1, n, c); break;
            case 1: ref->blend(d0, n, c); k->blend(d1, n, c); break;
            case 2: ref->blend_mask(d0, m0, n, c); k->blend_mask(d1, m0, n, c); break;
            case 3: { /* coverage pairs that sum to at most 255, as the rect kernel makes them */
                for (i = 0; i < 80; i++) m1[i] = (uint8_t)(m1[i] % (256 - m0[i]));
                ref->blend_mask2(d0, m0, m1, n, c, c2);
                k->blend_mask2(d1, m0, m1, n, c, c2);
                break;
            }
            case 4: ref->blend_src(d0, src, (iter & 8) ? m0 : NULL, n); k->blend_src(d1, src, (iter & 8) ? m0 : NULL, n); break;
            case 5:
                p.cx = rndf(-20, 100);
                p.cy = rndf(-20, 60);
                p.hw = rndf(0.5f, 60);
                p.hh = rndf(0.5f, 40);
                for (i = 0; i < 4; i++) p.r[i] = rndf(0, AUI_MIN(p.hw, p.hh));
                p.sw = (iter & 16) ? rndf(0, 4) : 0;
                {
                    int x0 = (int)rndf(-30, 90);
                    float py = rndf(-10, 50);
                    memset(f0, 0, sizeof f0); memset(f1, 0, sizeof f1); memset(s0, 0, sizeof s0); memset(s1, 0, sizeof s1);
                    ref->rrect_row(f0, s0, x0, n, py, &p);
                    k->rrect_row(f1, s1, x0, n, py, &p);
                    for (i = 0; i < n; i++) {
                        int e = AUI_MAX(abs((int)f0[i] - (int)f1[i]), p.sw > 0 ? abs((int)s0[i] - (int)s1[i]) : 0);
                        if (e > maxd) maxd = e;
                    }
                }
                break;
            default: {
                int64_t u = (int64_t)(rndf(-8, 24) * 65536), du = (int64_t)(rndf(0.05f, 3) * 65536), v = (int64_t)(rndf(-4, 20) * 65536);
                for (i = 0; i < (int)sizeof img; i++) img[i] = (uint8_t)rnd();
                ref->bilinear_row(d0, img, 64, 16, 16, u, du, v, n, iter & 1);
                k->bilinear_row(d1, img, 64, 16, 16, u, du, v, n, iter & 1);
                break;
            }
            }
            for (i = 0; i < 80; i++) {
                int ch;
                for (ch = 0; ch < 32; ch += 8) {
                    int e = abs((int)((d0[i] >> ch) & 0xFF) - (int)((d1[i] >> ch) & 0xFF));
                    if (e > maxd) maxd = e;
                }
            }
        }
        CHECK(maxd <= 1, "%s kernels within 1 LSB of the scalar reference (max %d)", aui_simd_name(lvl), maxd);
        printf("simd: %s against the scalar reference, 3000 random spans of every kernel: max difference %d LSB\n",
               aui_simd_name(lvl), maxd);
    }
    if (!tested) printf("simd: scalar build, no SIMD kernels to compare\n");
}

/* ------------------------------------------------------------------ rasterization */

static uint8_t g_img[32 * 24 * 4];

static void random_scene(aui_cmd_list *cl, int w, int h, const aui_atlas_view *atlas) {
    int i, k;
    for (i = 0; i < 60; i++) {
        int kind = (int)(rnd() % 5);
        if (kind == 0 || kind == 4) {
            aui_cmd_rect r;
            memset(&r, 0, sizeof r);
            r.x = rndf(-20, (float)w);
            r.y = rndf(-20, (float)h);
            r.w = rndf(1, 120);
            r.h = rndf(1, 90);
            for (k = 0; k < 4; k++) r.r[k] = rndf(0, 30);
            r.fill = rnd();
            r.stroke = (rnd() & 1) ? rnd() : 0;
            r.stroke_w = rndf(0, 3);
            aui_cmd_add_rect(cl, &r);
        } else if (kind == 1) {
            aui_vec2 p[12];
            int n = 2 + (int)(rnd() % 10);
            for (k = 0; k < n; k++) {
                p[k].x = rndf(-10, (float)w + 10);
                p[k].y = rndf(-10, (float)h + 10);
            }
            if (n > 5 && (rnd() & 1)) p[3].x = AUI_PATH_MOVE;
            aui_cmd_add_path(cl, p, (uint32_t)n, rndf(0.5f, 5), rnd(), (uint32_t)(1 + rnd() % 7));
        } else if (kind == 2) {
            aui_cmd_image im;
            memset(&im, 0, sizeof im);
            im.x = rndf(-30, (float)w);
            im.y = rndf(-30, (float)h);
            im.w = rndf(4, 160);
            im.h = rndf(4, 120);
            im.sx = rndf(-2, 10);
            im.sy = rndf(-2, 8);
            im.sw = rndf(1, 32);
            im.sh = rndf(1, 24);
            im.pixels = g_img;
            im.img_w = 32;
            im.img_h = 24;
            im.stride = 32 * 4;
            im.radius = (rnd() & 1) ? rndf(0, 20) : 0;
            im.tint = (rnd() & 1) ? 0xFFFFFFFFu : rnd();
            im.filter = (uint8_t)(rnd() & 1);
            im.flags = (uint8_t)((rnd() % 3 == 0) ? AUI_IMAGE_REPEAT : 0);
            aui_cmd_add_image(cl, &im);
        } else if (atlas) {
            aui_cmd_glyph g;
            memset(&g, 0, sizeof g);
            g.x = (int)rndf(-20, (float)w);
            g.y = (int)rndf(-20, (float)h);
            g.u = (uint16_t)(rnd() % 200);
            g.v = (uint16_t)(rnd() % 200);
            g.w = (uint16_t)(1 + rnd() % 40);
            g.h = (uint16_t)(1 + rnd() % 40);
            g.color = rnd();
            aui_cmd_add_glyph(cl, &g);
        }
        if (rnd() % 9 == 0) {
            aui_irect c;
            c.x = (int)rndf(-10, (float)w / 2);
            c.y = (int)rndf(-10, (float)h / 2);
            c.w = (int)rndf(10, (float)w);
            c.h = (int)rndf(10, (float)h);
            aui_cmd_add_clip(cl, c);
        }
    }
}

static void test_raster(void) {
    enum { W = 237, H = 151 };
    static uint8_t full[W * H * 4], tiled[W * H * 4], atlas_px[256 * 256];
    aui_cmd_list cl;
    aui_target t;
    aui_atlas_view av;
    aui_scratch s;
    int i, scene, x, y, same = 1, lvl;
    for (i = 0; i < (int)sizeof g_img; i++) g_img[i] = (uint8_t)rnd();
    for (i = 0; i < (int)sizeof atlas_px; i++) atlas_px[i] = (uint8_t)rnd();
    av.a8 = atlas_px;
    av.w = av.h = av.stride = 256;
    memset(&s, 0, sizeof s);
    t.w = W;
    t.h = H;
    t.stride = W * 4;
    for (lvl = 0; lvl <= 3; lvl++) {
        if (lvl && aui_simd_set(lvl) != lvl) continue;
        if (!lvl) aui_simd_set(AUI_SIMD_SCALAR);
        for (scene = 0; scene < 30; scene++) {
            aui_irect all;
            aui_cmd_init(&cl);
            random_scene(&cl, W, H, &av);
            t.format = scene & 1 ? AUI_PIX_RGBA8 : AUI_PIX_BGRA8;
            memset(full, 0x40, sizeof full);
            memset(tiled, 0x40, sizeof tiled);
            all.x = all.y = 0;
            all.w = W;
            all.h = H;
            t.pixels = full;
            aui_raster_ex(&t, &cl, &av, all, NULL, &s);
            /* the same frame drawn as a random partition of rectangles */
            t.pixels = tiled;
            for (y = 0; y < H;) {
                int th = 1 + (int)(rnd() % 40);
                for (x = 0; x < W;) {
                    aui_irect r;
                    int tw = 1 + (int)(rnd() % 50);
                    r.x = x;
                    r.y = y;
                    r.w = AUI_MIN(tw, W - x);
                    r.h = AUI_MIN(th, H - y);
                    aui_raster_ex(&t, &cl, &av, r, NULL, &s);
                    x += tw;
                }
                y += th;
            }
            if (memcmp(full, tiled, sizeof full)) same = 0;
            aui_cmd_free(&cl);
        }
    }
    aui_simd_set(aui_simd_best());
    CHECK(same, "any partition into dirty rectangles draws exactly the bytes of a full frame (every SIMD level)");
    /* known pixels: an opaque rectangle, a nearest 2x image, the transparent outside */
    {
        uint8_t px[8 * 8 * 4], im[2 * 2 * 4] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 0};
        aui_cmd_rect r;
        aui_cmd_image m;
        aui_irect all;
        memset(px, 0, sizeof px);
        t.pixels = px;
        t.w = t.h = 8;
        t.stride = 32;
        t.format = AUI_PIX_RGBA8;
        all.x = all.y = 0;
        all.w = all.h = 8;
        aui_cmd_init(&cl);
        memset(&r, 0, sizeof r);
        r.x = 1;
        r.y = 1;
        r.w = 3;
        r.h = 2;
        r.fill = 0x102030FFu;
        aui_cmd_add_rect(&cl, &r);
        memset(&m, 0, sizeof m);
        m.x = 4;
        m.y = 4;
        m.w = 4;
        m.h = 4;
        m.sw = m.sh = 2;
        m.pixels = im;
        m.img_w = m.img_h = 2;
        m.stride = 8;
        m.tint = 0xFFFFFFFFu;
        aui_cmd_add_image(&cl, &m);
        aui_raster_ex(&t, &cl, NULL, all, NULL, &s);
        CHECK(px[(1 * 8 + 1) * 4] == 0x10 && px[(1 * 8 + 1) * 4 + 2] == 0x30 && px[(2 * 8 + 3) * 4 + 1] == 0x20, "opaque rectangle pixels");
        CHECK(px[0] == 0 && px[(3 * 8 + 1) * 4] == 0, "nothing outside the rectangle");
        CHECK(px[(4 * 8 + 4) * 4] == 255 && px[(4 * 8 + 5) * 4] == 255 && px[(4 * 8 + 6) * 4 + 1] == 255 && px[(6 * 8 + 4) * 4 + 2] == 255,
              "nearest 2x image");
        CHECK(px[(7 * 8 + 7) * 4 + 3] == 0, "a transparent image pixel leaves the target");
        aui_cmd_free(&cl);
    }
    aui_scratch_free(&s);
}

/* ------------------------------------------------------------------ dirty tracking */

static void test_damage(void) {
    enum { W = 300, H = 200 };
    static uint8_t a[W * H * 4], b[W * H * 4], inc[W * H * 4];
    aui_damage *d = aui_damage_create();
    aui_cmd_list cl;
    aui_cmd_rect r;
    aui_target t;
    aui_irect rects[16], all;
    int n, k, i, outside_same = 1;
    uint64_t h1;
    all.x = all.y = 0;
    all.w = W;
    all.h = H;
    aui_cmd_init(&cl);
    memset(&r, 0, sizeof r);
    r.w = W;
    r.h = H;
    r.fill = 0xfaf8f4FFu;
    aui_cmd_add_rect(&cl, &r);
    r.x = 40.5f;
    r.y = 30;
    r.w = 80;
    r.h = 40;
    r.r[0] = r.r[1] = r.r[2] = r.r[3] = 8;
    r.fill = 0xa84c12FFu;
    aui_cmd_add_rect(&cl, &r);
    r.x = 200;
    r.y = 120;
    r.fill = 0x3f6b3aFFu;
    aui_cmd_add_rect(&cl, &r);
    n = aui_damage_compute(d, &cl, W, H, rects, 16);
    CHECK(n >= 1 && rects[0].w == W && rects[0].h == H, "first frame: everything dirty");
    h1 = aui_damage_frame_hash(d);
    t.pixels = a;
    t.w = W;
    t.h = H;
    t.stride = W * 4;
    t.format = AUI_PIX_BGRA8;
    aui_raster(&t, &cl, NULL, all);
    memcpy(inc, a, sizeof a);
    n = aui_damage_compute(d, &cl, W, H, rects, 16);
    CHECK(n == 0 && aui_damage_frame_hash(d) == h1, "same list: 0 dirty rectangles, same frame hash");
    /* change the second rectangle's colour */
    cl.cmds[1].u.rect.fill = 0xa3321fFFu;
    n = aui_damage_compute(d, &cl, W, H, rects, 16);
    CHECK(n >= 1 && aui_damage_frame_hash(d) != h1, "changed rectangle: dirty (%d)", n);
    for (k = 0; k < n; k++) {
        CHECK(rects[k].x <= 40 && rects[k].y <= 30 && rects[k].x + rects[k].w >= 121 && rects[k].y + rects[k].h >= 70 &&
                  rects[k].w * rects[k].h < W * H / 2,
              "dirty rectangle covers the change only: %d,%d %dx%d", rects[k].x, rects[k].y, rects[k].w, rects[k].h);
        t.pixels = inc;
        aui_raster(&t, &cl, NULL, rects[k]);
    }
    t.pixels = b;
    aui_raster(&t, &cl, NULL, all);
    CHECK(!memcmp(inc, b, sizeof b), "incremental redraw equals the full redraw");
    for (i = 0; i < W * H; i++) {
        int x = i % W, y = i / W, in = 0;
        for (k = 0; k < n; k++) in |= x >= rects[k].x && x < rects[k].x + rects[k].w && y >= rects[k].y && y < rects[k].y + rects[k].h;
        if (!in && memcmp(a + i * 4, inc + i * 4, 4)) outside_same = 0;
    }
    CHECK(outside_same, "pixels outside the dirty rectangles are byte for byte unchanged");
    /* invalidation and glyph content versions */
    {
        aui_irect f;
        aui_cmd_glyph g;
        f.x = 250;
        f.y = 10;
        f.w = 5;
        f.h = 5;
        aui_damage_invalidate(d, f);
        n = aui_damage_compute(d, &cl, W, H, rects, 16);
        CHECK(n == 1 && rects[0].x <= 250 && rects[0].x + rects[0].w >= 255, "aui_damage_invalidate forces a region");
        memset(&g, 0, sizeof g);
        g.x = 10;
        g.y = 150;
        g.w = g.h = 12;
        g.gen = 1;
        aui_cmd_add_glyph(&cl, &g);
        aui_damage_compute(d, &cl, W, H, rects, 16);
        cl.cmds[cl.count - 1].u.glyph.gen = 2; /* same rectangle of the atlas, new content */
        n = aui_damage_compute(d, &cl, W, H, rects, 16);
        CHECK(n == 1 && rects[0].y <= 150, "a new atlas content version of a glyph is dirty");
    }
    aui_damage_reset(d);
    n = aui_damage_compute(d, &cl, W, H, rects, 16);
    CHECK(n >= 1 && rects[0].w == W, "reset: everything dirty");
    aui_cmd_free(&cl);
    aui_damage_destroy(d);
}

/* ------------------------------------------------------------------ widgets through a context */

static double T;
static int cell_calls;

static void begin(aui_ctx *ctx) { aui_begin(ctx, 800, 600, 1.0f, T += 0.016); }

static int vt_cell(void *u, int row, int col, char *b, int cap) {
    (void)u;
    cell_calls++;
    snprintf(b, (size_t)cap, "r%d c%d", row, col);
    return 0;
}

static void vt_info(void *u, int row, aui_vtable_row *info) {
    (void)u;
    info->depth = row % 3;
    info->has_children = row % 3 != 2;
    info->expanded = 1;
}

static void click(aui_ctx *ctx, int button, float x, float y) {
    aui_in_mouse_move(ctx, x, y);
    aui_in_mouse_button(ctx, button, 1);
}

static void test_vtable(aui_ctx *ctx) {
    static const aui_vtable_col cols[] = {{"name", 200, 60, 0}, {"pid", 100, 40, AUI_TEXT_RIGHT | AUI_TEXT_TNUM}, {"x", 100, 40, 0}};
    aui_vtable_state st;
    aui_vtable_desc d;
    aui_vtable_result res;
    aui_rect r;
    int i, ev;
    r.x = 0;
    r.y = 0;
    r.w = 800;
    r.h = 600;
    memset(&d, 0, sizeof d);
    d.rows = 100000;
    d.ncols = 3;
    d.cols = cols;
    d.cell = vt_cell;
    d.row_info = vt_info;
    aui_vtable_init(&st);
#define VT_FRAME() do { begin(ctx); ev = aui_vtable(ctx, r, &st, &d, &res); aui_end(ctx); } while (0)
    cell_calls = 0;
    VT_FRAME();
    CHECK(cell_calls > 0 && cell_calls <= 3 * 22, "100,000 rows: only the visible ones are built (%d cells)", cell_calls);
    /* wheel */
    aui_in_mouse_move(ctx, 400, 300);
    aui_in_wheel(ctx, 0, -2);
    VT_FRAME();
    CHECK(st.scroll_target == 2 * 3 * 28.0f, "wheel: two notches, three rows each (%.1f)", (double)st.scroll_target);
    for (i = 0; i < 60; i++) VT_FRAME();
    CHECK(st.scroll == st.scroll_target, "smooth scrolling settles");
    /* click a row: selection, focus */
    click(ctx, AUI_MOUSE_LEFT, 400, 32 + 28 * 2 + 5);
    VT_FRAME();
    CHECK((ev & AUI_VT_SELECT) && st.sel == 6 + 2, "click selects the row under the pointer (%d)", st.sel);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    VT_FRAME();
    aui_in_key(ctx, AUI_KEY_END, 1, 0);
    VT_FRAME();
    CHECK(st.sel == 99999 && st.scroll_target == 100000 * 28.0f - (600 - 32), "End: last row, scrolled into view");
    aui_in_key(ctx, AUI_KEY_PAGEUP, 1, 0);
    VT_FRAME();
    CHECK(st.sel == 99999 - (int)((600 - 32) / 28), "PageUp moves a page (%d)", st.sel);
    aui_in_key(ctx, AUI_KEY_HOME, 1, 0);
    VT_FRAME();
    aui_in_key(ctx, AUI_KEY_DOWN, 1, 0);
    VT_FRAME();
    CHECK(st.sel == 1 && st.scroll_target == 0, "Home, Down");
    aui_in_key(ctx, AUI_KEY_LEFT, 1, 0); /* row 1 has children and is expanded: collapse */
    VT_FRAME();
    CHECK((ev & AUI_VT_TOGGLE) && res.row == 1, "Left collapses a tree row");
    for (i = 0; i < 60; i++) VT_FRAME();
    /* header: sort */
    click(ctx, AUI_MOUSE_LEFT, 250, 16);
    VT_FRAME();
    CHECK((ev & AUI_VT_SORT) && st.sort_col == 1 && !st.sort_desc, "header click sorts");
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    VT_FRAME();
    click(ctx, AUI_MOUSE_LEFT, 250, 16);
    VT_FRAME();
    CHECK(st.sort_col == 1 && st.sort_desc, "second click reverses");
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    VT_FRAME();
    /* column resize by dragging the border */
    click(ctx, AUI_MOUSE_LEFT, 200, 16);
    VT_FRAME();
    aui_in_mouse_move(ctx, 262, 16);
    VT_FRAME();
    CHECK(st.col_w[0] == 262 && aui_cursor(ctx) == AUI_CURSOR_HRESIZE, "dragging the border resizes (%.1f)", (double)st.col_w[0]);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    VT_FRAME();
    /* tree toggle on the chevron of row 0 (depth 0) */
    click(ctx, AUI_MOUSE_LEFT, 12, 32 + 14);
    VT_FRAME();
    CHECK((ev & AUI_VT_TOGGLE) && res.row == 0, "chevron click toggles");
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    VT_FRAME();
    /* right click */
    click(ctx, AUI_MOUSE_RIGHT, 300, 32 + 28 * 3 + 3);
    VT_FRAME();
    CHECK((ev & AUI_VT_CONTEXT) && st.sel == 3, "right click selects and asks for a context menu");
    aui_in_mouse_button(ctx, AUI_MOUSE_RIGHT, 0);
    VT_FRAME();
#undef VT_FRAME
}

static void test_edit(void) {
    char b[16];
    aui_input_state st;
    memset(&st, 0, sizeof st);
    st.buf = b;
    st.cap = sizeof b;
    b[0] = 0;
    aui_edit_insert(&st, "中文ab", (int)strlen("中文ab"));
    CHECK(st.len == 8 && st.cursor == 8 && !strcmp(b, "中文ab"), "insert multi-byte text");
    aui_edit_move(&st, aui_utf8_prev(b, aui_utf8_prev(b, aui_utf8_prev(b, st.cursor))), 0);
    CHECK(st.cursor == 3, "three steps left land after 中 (%d)", st.cursor);
    aui_edit_delete(&st, -1);
    CHECK(!strcmp(b, "文ab") && st.cursor == 0, "backspace removes a whole character");
    aui_edit_move(&st, 3, 0);
    aui_edit_move(&st, 5, 1);
    aui_edit_delete(&st, -1);
    CHECK(!strcmp(b, "文") && st.len == 3, "selection deleted");
    aui_edit_insert(&st, "\xE4\xB8\x41\x01\xF0\x9F\x98\x80", 8); /* broken sequence, a control char, an emoji */
    CHECK(!strcmp(b, "文\xEF\xBF\xBD" "A\xF0\x9F\x98\x80"), "insert sanitizes: U+FFFD, no control, 4-byte kept");
    aui_edit_move(&st, 0, 0);
    aui_edit_move(&st, st.len, 1);
    aui_edit_insert(&st, "一二三四五六", (int)strlen("一二三四五六"));
    CHECK(st.len == 15 && !strcmp(b, "一二三四五"), "capacity cuts at a character boundary (%d)", st.len);
}

static void test_input(aui_ctx *ctx) {
    char b[64];
    aui_input_state st;
    aui_rect r;
    aui_irect caret, caret2;
    int res;
    memset(&st, 0, sizeof st);
    st.buf = b;
    st.cap = sizeof b;
    b[0] = 0;
    r.x = 100;
    r.y = 100;
    r.w = 300;
    r.h = 32;
#define IN_FRAME() do { begin(ctx); res = aui_input(ctx, r, &st, "search"); aui_end(ctx); } while (0)
    click(ctx, AUI_MOUSE_LEFT, 150, 110);
    IN_FRAME();
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    IN_FRAME();
    aui_in_text(ctx, "中文");
    aui_in_text(ctx, "ab");
    IN_FRAME();
    CHECK((res & AUI_INPUT_CHANGED) && !strcmp(b, "中文ab"), "typing into the focused field");
    aui_in_key(ctx, AUI_KEY_LEFT, 1, 0);
    aui_in_key(ctx, AUI_KEY_LEFT, 1, 0);
    aui_in_key(ctx, AUI_KEY_LEFT, 1, AUI_MOD_SHIFT);
    IN_FRAME();
    CHECK(st.cursor == 3 && st.anchor == 6, "arrows by character, Shift selects (%d, %d)", st.cursor, st.anchor);
    aui_in_key(ctx, AUI_KEY_X, 1, AUI_MOD_CTRL);
    IN_FRAME();
    CHECK(!strcmp(b, "中ab"), "Ctrl+X cuts the selected character");
    aui_in_key(ctx, AUI_KEY_END, 1, 0);
    aui_in_key(ctx, AUI_KEY_V, 1, AUI_MOD_CTRL);
    IN_FRAME();
    CHECK(!strcmp(b, "中ab文"), "Ctrl+V pastes it back");
    aui_in_key(ctx, AUI_KEY_A, 1, AUI_MOD_CTRL);
    aui_in_key(ctx, AUI_KEY_C, 1, AUI_MOD_CTRL);
    aui_in_key(ctx, AUI_KEY_BACKSPACE, 1, 0);
    IN_FRAME();
    CHECK(st.len == 0 && ctx->clip_local && !strcmp(ctx->clip_local, "中ab文"), "Ctrl+A, Ctrl+C, Backspace");
    aui_in_text(ctx, "ab");
    IN_FRAME();
    /* IME composition: drawn at the caret, not in the buffer; the caret is reported */
    CHECK(aui_ime_rect(ctx, &caret), "a focused field asks for the IME");
    aui_in_ime(ctx, "zhong", 5);
    IN_FRAME();
    CHECK(!strcmp(b, "ab"), "composition is not inserted");
    CHECK(aui_ime_rect(ctx, &caret2) && caret2.x > caret.x && caret2.y == caret.y && caret2.h > 0,
          "IME caret follows the composition (%d -> %d)", caret.x, caret2.x);
    aui_in_ime(ctx, "", 0);
    aui_in_text(ctx, "中");
    IN_FRAME();
    CHECK(!strcmp(b, "ab中") && st.cursor == 5, "committed text is inserted");
    aui_in_key(ctx, AUI_KEY_ENTER, 1, 0);
    IN_FRAME();
    CHECK(res & AUI_INPUT_SUBMIT, "Enter submits");
    /* a click elsewhere takes the focus away */
    click(ctx, AUI_MOUSE_LEFT, 600, 500);
    IN_FRAME();
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    IN_FRAME();
    CHECK(!aui_ime_rect(ctx, NULL), "no IME without a focused field");
#undef IN_FRAME
}

static void test_imageview(aui_ctx *ctx) {
    aui_imageview_state st;
    aui_image img;
    aui_rect r;
    float ix, iy, ax = 120, ay = -40;
    static uint8_t px[64 * 32 * 4];
    img.pixels = px;
    img.w = 64;
    img.h = 32;
    img.stride = 256;
    img.gen = 1;
    r.x = 0;
    r.y = 0;
    r.w = 800;
    r.h = 600;
    aui_imageview_init(&st);
    begin(ctx);
    aui_imageview(ctx, r, &st, &img, 1);
    aui_end(ctx);
    CHECK(st.fit && aui_absf(st.zoom - (768.0f / 64.0f)) < 0.01f, "fit (%.3f)", (double)st.zoom);
    ix = st.pan_x + ax / st.zoom;
    iy = st.pan_y + ay / st.zoom;
    aui_imageview_zoom(&st, r, &img, st.zoom * 1.7f, ax, ay);
    CHECK(aui_absf(st.pan_x + ax / st.zoom - ix) < 1e-3f && aui_absf(st.pan_y + ay / st.zoom - iy) < 1e-3f,
          "zoom keeps the image point under the pointer");
    aui_imageview_zoom(&st, r, &img, 1000, 0, 0);
    CHECK(st.zoom == 16.0f, "zoom capped at 1600 %%");
    aui_imageview_zoom(&st, r, &img, 0.001f, 0, 0);
    CHECK(st.zoom == 0.1f, "zoom floored at 10 %%");
    /* drag pans by the pointer's travel in image pixels */
    st.zoom = 2;
    st.pan_x = st.pan_y = 10;
    click(ctx, AUI_MOUSE_LEFT, 400, 300);
    begin(ctx);
    aui_imageview(ctx, r, &st, &img, 1);
    aui_end(ctx);
    aui_in_mouse_move(ctx, 380, 290);
    begin(ctx);
    aui_imageview(ctx, r, &st, &img, 1);
    aui_end(ctx);
    CHECK(st.pan_x == 20 && st.pan_y == 15 && !st.fit, "drag pans (%.1f, %.1f)", (double)st.pan_x, (double)st.pan_y);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    begin(ctx);
    aui_imageview(ctx, r, &st, &img, 1);
    aui_end(ctx);
    /* mip levels */
    {
        aui_image lv[8];
        int n = aui_image_mips(&img, lv, 8);
        CHECK(n == 7 && lv[1].w == 32 && lv[1].h == 16 && lv[6].w == 1 && lv[6].h == 1, "mip chain (%d levels)", n);
        aui_image_mips_free(lv, n);
    }
    /* the wheel: 18 % a notch; a trackpad's fraction of a notch zooms by that fraction of a
     * step, never a whole one; at most 16 notches a frame */
    {
        static const float wheel[] = {0.1f, -0.1f, 2.5f, 1e9f, 0.05f};
        double want[5], p16 = 1;
        int k;
        for (k = 0; k < 16; k++) p16 *= 1.18;
        want[0] = 1.018;
        want[1] = 1 / 1.018;
        want[2] = 1.18 * 1.18 * 1.09;
        want[3] = p16;
        want[4] = 1.009;
        for (k = 0; k < 5; k++) {
            double got;
            st.fit = 0;
            st.zoom = 0.5f;
            st.pan_x = 32;
            st.pan_y = 16;
            aui_in_mouse_move(ctx, 400, 300);
            aui_in_wheel(ctx, 0, wheel[k]);
            begin(ctx);
            aui_imageview(ctx, r, &st, &img, 1);
            aui_end(ctx);
            got = (double)st.zoom / 0.5;
            CHECK(got > want[k] * 0.9999 && got < want[k] * 1.0001, "wheel %g: zoom x %.5f, want x %.5f", (double)wheel[k], got, want[k]);
        }
    }
}

static void test_menu_focus(aui_ctx *ctx) {
    static const aui_menu_item items[] = {{7, "seven", 0}, {0, NULL, AUI_MENU_SEPARATOR}, {9, "nine", 0}};
    aui_rect a, b;
    int i, got = -1;
    a.x = 10; a.y = 10; a.w = 100; a.h = 30;
    b.x = 10; b.y = 50; b.w = 100; b.h = 30;
    aui_in_mouse_move(ctx, 200, 200);
    begin(ctx);
    aui_popup_menu(ctx, items, 3);
    aui_end(ctx);
    CHECK(ctx->menu_open, "the menu is drawn by the UI");
    aui_in_mouse_move(ctx, 210, 200 + 4 + 15);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 1);
    begin(ctx);
    aui_end(ctx);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    begin(ctx);
    aui_end(ctx);
    begin(ctx);
    got = aui_menu_result(ctx);
    aui_end(ctx);
    CHECK(got == 7 && !ctx->menu_open, "choosing an item returns its id (%d)", got);
    /* Tab moves focus through the focusable widgets in order */
    for (i = 0; i < 3; i++) {
        if (i) aui_in_key(ctx, AUI_KEY_TAB, 1, 0);
        begin(ctx);
        aui_button(ctx, a, "first", AUI_BTN_PRIMARY, 0);
        aui_button(ctx, b, "second", AUI_BTN_SECONDARY, 0);
        aui_end(ctx);
    }
    CHECK(ctx->focus == aui_id_of(ctx, "second") && ctx->focus_visible, "Tab, Tab: the second button");
    aui_in_key(ctx, AUI_KEY_ENTER, 1, 0);
    begin(ctx);
    i = aui_button(ctx, a, "first", AUI_BTN_PRIMARY, 0);
    i = i * 2 + aui_button(ctx, b, "second", AUI_BTN_SECONDARY, 0);
    aui_end(ctx);
    CHECK(i == 1, "Enter activates the focused button");
}

/* labels of the synthetic font's plain glyphs (A, O): the menu measures and draws them */
static const aui_menu_item MENU5[] = {{1, "OAOA\tAO", AUI_MENU_DANGER},
                                      {2, "AOAO", 0},
                                      {0, NULL, AUI_MENU_SEPARATOR},
                                      {3, "OA\tAOAOAOAOAOAOA", 0},
                                      {4, "AAAA", AUI_MENU_DISABLED}};

static void menu_open_at(aui_ctx *ctx, int w, int h, float x, float y) {
    aui_in_mouse_move(ctx, x, y);
    aui_begin(ctx, w, h, 1.0f, T += 0.016);
    aui_popup_menu(ctx, MENU5, 5);
    aui_end(ctx);
}

static int menu_frame(aui_ctx *ctx) { /* a frame with nothing but the menu; its result */
    int r;
    begin(ctx);
    r = aui_menu_result(ctx);
    aui_end(ctx);
    return r;
}

static void key(aui_ctx *ctx, int k) { aui_in_key(ctx, k, 1, 0); aui_in_key(ctx, k, 0, 0); }

static void test_menu(aui_ctx *ctx) {
    const aui_theme *t = aui_theme_get(ctx);
    aui_rect box;
    uint32_t i;
    int got, red = 0, seq[6], k;
    float right = 0, need;
    /* opened at the pointer, wide enough for the labels, the 24-unit gap and the hints */
    menu_open_at(ctx, 800, 600, 200, 200);
    box = ctx->menu_box;
    CHECK(ctx->menu_open && box.x == 200 && box.y == 200, "menu at the pointer (%.0f, %.0f)", (double)box.x, (double)box.y);
    need = 28 + AUI_MAX(aui_text_width(ctx, "OAOA", -1, 13, 0), aui_text_width(ctx, "AAAA", -1, 13, 0)) + 24 +
           aui_text_width(ctx, "AOAOAOAOAOAOA", -1, 12, 0);
    CHECK(box.w >= need && box.w >= 168 && box.h == 5 * 2 + 30 * 4 + 9, "menu %.0f x %.0f for %.0f of labels", (double)box.w, (double)box.h,
          (double)need);
    aui_in_mouse_move(ctx, 210, 200); /* on the card's padding, not on an item */
    begin(ctx);
    aui_end(ctx);
    for (i = 0; i < ctx->cl.count; i++) { /* the danger item's red text, the hints at the right */
        const aui_cmd *c = &ctx->cl.cmds[i];
        if (c->type != AUI_CMD_GLYPH) continue;
        red += c->u.glyph.color == t->red;
        if ((float)(c->u.glyph.x + c->u.glyph.w) > right) right = (float)(c->u.glyph.x + c->u.glyph.w);
    }
    CHECK(red >= 4, "the danger item is red (%d red glyphs)", red);
    CHECK(right <= box.x + box.w - 14 + 1 && right >= box.x + box.w - 14 - 8, "shortcut hints right-aligned (ink to %.0f, box to %.0f)",
          (double)right, (double)(box.x + box.w));
    CHECK(ctx->cursor == AUI_CURSOR_ARROW, "arrow off the items");
    /* the keyboard: Down and Up over the enabled items only, wrapping; Enter chooses */
    for (k = 0; k < 6; k++) {
        key(ctx, k < 4 ? AUI_KEY_DOWN : AUI_KEY_UP);
        menu_frame(ctx);
        seq[k] = ctx->menu_hover;
    }
    CHECK(seq[0] == 0 && seq[1] == 1 && seq[2] == 3 && seq[3] == 0 && seq[4] == 3 && seq[5] == 1,
          "Down / Up skip the separator and the disabled item: %d %d %d %d %d %d", seq[0], seq[1], seq[2], seq[3], seq[4], seq[5]);
    key(ctx, AUI_KEY_ENTER); /* keys are the menu's at aui_begin: the choice is this frame's result */
    got = menu_frame(ctx);
    CHECK(got == 2 && !ctx->menu_open, "Enter chooses the highlighted item (%d)", got);
    /* Escape closes without a choice; Space chooses */
    menu_open_at(ctx, 800, 600, 200, 200);
    key(ctx, AUI_KEY_ESCAPE);
    got = menu_frame(ctx);
    CHECK(!ctx->menu_open && got == -1, "Escape closes without a choice");
    menu_open_at(ctx, 800, 600, 200, 200);
    key(ctx, AUI_KEY_UP);
    key(ctx, AUI_KEY_SPACE);
    got = menu_frame(ctx);
    CHECK(got == 3, "Up then Space chooses the last enabled item (%d)", got);
    /* the mouse: hand on an item; a press on one item released on another chooses nothing;
     * a disabled item cannot be clicked; a click chooses */
    menu_open_at(ctx, 800, 600, 200, 200);
    aui_in_mouse_move(ctx, 260, 205 + 15);
    menu_frame(ctx);
    CHECK(ctx->menu_hover == 0 && ctx->cursor == AUI_CURSOR_HAND, "hover and hand on an item");
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 1);
    menu_frame(ctx);
    aui_in_mouse_move(ctx, 260, 205 + 45);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    got = menu_frame(ctx);
    got = menu_frame(ctx) > 0 ? 1 : got;
    CHECK(ctx->menu_open && got <= 0, "pressed on one item, released on another: nothing chosen");
    aui_in_mouse_move(ctx, 260, 205 + 30 * 3 + 9 + 15); /* the disabled item */
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 1);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    menu_frame(ctx);
    CHECK(ctx->menu_open && ctx->menu_hover == -1 && ctx->cursor == AUI_CURSOR_ARROW, "a disabled item: no hover, no click");
    aui_in_mouse_move(ctx, 260, 205 + 30 * 2 + 9 + 15);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 1);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    menu_frame(ctx);
    got = menu_frame(ctx);
    CHECK(got == 3 && !ctx->menu_open, "a click chooses (%d)", got);
    /* a click outside closes it and reaches nothing under it */
    {
        aui_rect b = {20, 20, 100, 30};
        menu_open_at(ctx, 800, 600, 200, 200);
        aui_in_mouse_move(ctx, 50, 30);
        aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 1);
        begin(ctx);
        got = aui_button(ctx, b, "under", AUI_BTN_PRIMARY, 0);
        aui_end(ctx);
        aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
        begin(ctx);
        got |= aui_button(ctx, b, "under", AUI_BTN_PRIMARY, 0);
        aui_end(ctx);
        CHECK(!ctx->menu_open && !got, "a click outside closes the menu and is not a click on the button under it");
    }
    /* near the bottom-right corner it opens up and to the left of the pointer, 6 units in */
    menu_open_at(ctx, 800, 600, 790, 590);
    menu_frame(ctx);
    box = ctx->menu_box;
    CHECK(box.x + box.w == 790 && box.y + box.h == 590, "flipped at the corner (%.0f, %.0f)", (double)box.x, (double)box.y);
    aui_in_focus(ctx, 0);
    CHECK(!ctx->menu_open && !ctx->menu_request, "losing the window's focus closes the menu");
    aui_in_focus(ctx, 1);
    /* a window too short to flip into: pushed inwards, 6 units from the edges */
    menu_open_at(ctx, 400, 200, 395, 100);
    aui_begin(ctx, 400, 200, 1.0f, T += 0.016);
    aui_end(ctx);
    box = ctx->menu_box;
    CHECK(box.x >= 6 && box.y >= 6 && box.x + box.w <= 394 && box.y + box.h <= 194, "kept inside a small window (%.0f, %.0f, %.0f, %.0f)",
          (double)box.x, (double)box.y, (double)box.w, (double)box.h);
    /* a menu asked for and lost before it opened does not open later */
    aui_in_mouse_move(ctx, 100, 100);
    begin(ctx);
    aui_popup_menu(ctx, MENU5, 5);
    aui_in_focus(ctx, 0);
    aui_end(ctx);
    aui_in_focus(ctx, 1);
    menu_frame(ctx);
    CHECK(!ctx->menu_open, "a menu asked for while the focus went away stays closed");
    /* modal: typing while it is open reaches no text field */
    {
        char text[16] = "";
        aui_input_state st;
        aui_rect r = {10, 300, 200, 30};
        memset(&st, 0, sizeof st);
        st.buf = text;
        st.cap = sizeof text;
        click(ctx, AUI_MOUSE_LEFT, 50, 315);
        begin(ctx);
        aui_input(ctx, r, &st, NULL);
        aui_end(ctx);
        aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
        begin(ctx); /* the field keeps the focus; a menu opens over it */
        aui_input(ctx, r, &st, NULL);
        aui_popup_menu(ctx, MENU5, 5);
        aui_end(ctx);
        aui_in_text(ctx, "A");
        key(ctx, AUI_KEY_BACKSPACE);
        begin(ctx);
        aui_input(ctx, r, &st, NULL);
        aui_end(ctx);
        CHECK(st.len == 0 && ctx->menu_open && ctx->focus, "keys and text go to the open menu, not to the focused field");
        key(ctx, AUI_KEY_ESCAPE);
        begin(ctx);
        aui_input(ctx, r, &st, NULL);
        aui_end(ctx);
        aui_in_text(ctx, "A");
        begin(ctx);
        aui_input(ctx, r, &st, NULL);
        aui_end(ctx);
        CHECK(st.len == 1 && !ctx->menu_open, "the menu closed, the field types again");
    }
}

static void window_frame(aui_ctx *ctx, int w, int h, float s, int *clicked) {
    aui_rect bar, rest, btn;
    int c;
    aui_begin(ctx, w, h, s, T += 0.016);
    bar.x = 0;
    bar.y = 0;
    bar.w = (float)w / s;
    bar.h = 52;
    aui_window_drag_rect(ctx, bar);
    rest = bar;
    aui_window_controls(ctx, &rest);
    btn.x = 100;
    btn.y = 10;
    btn.w = 80;
    btn.h = 32;
    c = aui_button(ctx, btn, "in-bar", AUI_BTN_SECONDARY, 0);
    if (clicked) *clicked = c;
    aui_end(ctx);
}

static int win_click(aui_ctx *ctx, float x, float y) { /* a click on a window control; the action asked for */
    aui_in_mouse_move(ctx, x, y);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 1);
    window_frame(ctx, 800, 600, 1.0f, NULL);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    window_frame(ctx, 800, 600, 1.0f, NULL);
    return aui_ctx_take_window_action(ctx);
}

static int edge_rects(aui_ctx *ctx, int w, int h) { /* the 1-pixel border strips in the display list */
    uint32_t i;
    int n = 0;
    for (i = 0; i < ctx->cl.count; i++) {
        const aui_cmd_rect *r = &ctx->cl.cmds[i].u.rect;
        if (ctx->cl.cmds[i].type != AUI_CMD_RECT) continue;
        n += (r->h == 1 && r->w == (float)w && (r->y == 0 || r->y == (float)(h - 1))) ||
             (r->w == 1 && r->h == (float)(h - 2) && (r->x == 0 || r->x == (float)(w - 1)));
    }
    return n;
}

static void test_window(aui_ctx *ctx) {
    static const struct { float x, y; int hit; const char *what; } cases[] = {
        {2, 300, AUI_HIT_LEFT, "left edge"},          {797, 300, AUI_HIT_RIGHT, "right edge"},
        {400, 598, AUI_HIT_BOTTOM, "bottom edge"},    {300, 5, AUI_HIT_TOP, "top edge over the title bar"},
        {2, 2, AUI_HIT_TOPLEFT, "top-left corner"},    {797, 8, AUI_HIT_TOPRIGHT, "top-right corner, 10 units"},
        {8, 597, AUI_HIT_BOTTOMLEFT, "bottom-left"},   {791, 591, AUI_HIT_BOTTOMRIGHT, "bottom-right, 10 units"},
        {300, 7, AUI_HIT_CAPTION, "title bar"},        {9, 26, AUI_HIT_CAPTION, "title bar beside the edge"},
        {140, 26, AUI_HIT_CLIENT, "a button in the title bar"},
        {779, 26, AUI_HIT_CLIENT, "the close button"}, {779, 3, AUI_HIT_TOP, "4 units of top edge over the close button"},
        {779, 5, AUI_HIT_CLIENT, "the close button below those 4 units"},
        {300, 100, AUI_HIT_CLIENT, "the page"},        {9, 300, AUI_HIT_CLIENT, "just inside the left edge"}};
    int k, clicked = 0;
    ctx->decorated = 0;
    ctx->maximized = 0;
    window_frame(ctx, 800, 600, 1.0f, NULL);
    for (k = 0; k < (int)(sizeof cases / sizeof cases[0]); k++) {
        int hit = aui_window_hit(ctx, cases[k].x, cases[k].y);
        CHECK(hit == cases[k].hit, "window hit: %s (%.0f, %.0f) is %d, want %d", cases[k].what, (double)cases[k].x, (double)cases[k].y,
              hit, cases[k].hit);
    }
    CHECK(edge_rects(ctx, 800, 600) == 4, "a 1-pixel border on all four sides");
    /* maximized: no edges, no border; the title bar reaches the screen's top */
    ctx->maximized = 1;
    window_frame(ctx, 800, 600, 1.0f, NULL);
    CHECK(aui_window_hit(ctx, 2, 300) == AUI_HIT_CLIENT && aui_window_hit(ctx, 400, 1) == AUI_HIT_CAPTION &&
              aui_window_hit(ctx, 797, 1) == AUI_HIT_CLIENT, "maximized: no resize edges, the close button in the corner");
    CHECK(edge_rects(ctx, 800, 600) == 0, "maximized: no border");
    CHECK(win_click(ctx, 800 - 63, 26) == AUI_WIN_RESTORE, "maximized: the middle button restores");
    ctx->maximized = 0;
    /* a system frame: no edges, no border */
    ctx->decorated = 1;
    window_frame(ctx, 800, 600, 1.0f, NULL);
    CHECK(aui_window_hit(ctx, 2, 300) == AUI_HIT_CLIENT && edge_rects(ctx, 800, 600) == 0, "decorated: no edges, no border");
    ctx->decorated = 0;
    /* the regions scale with the window: 6 units are 12 pixels at 200 % */
    window_frame(ctx, 1600, 1200, 2.0f, NULL);
    CHECK(aui_window_hit(ctx, 10, 600) == AUI_HIT_LEFT && aui_window_hit(ctx, 13, 600) == AUI_HIT_CLIENT &&
              aui_window_hit(ctx, 600, 26) == AUI_HIT_CAPTION && aui_window_hit(ctx, 280, 52) == AUI_HIT_CLIENT,
          "hit regions at 200 %%");
    window_frame(ctx, 800, 600, 1.0f, NULL);
    /* an open menu takes every point */
    menu_open_at(ctx, 800, 600, 400, 300);
    CHECK(aui_window_hit(ctx, 2, 300) == AUI_HIT_CLIENT && aui_window_hit(ctx, 300, 26) == AUI_HIT_CLIENT, "an open menu: client everywhere");
    key(ctx, AUI_KEY_ESCAPE);
    window_frame(ctx, 800, 600, 1.0f, NULL);
    /* the buttons */
    CHECK(win_click(ctx, 800 - 105, 26) == AUI_WIN_MINIMIZE, "minimize");
    CHECK(win_click(ctx, 800 - 63, 26) == AUI_WIN_MAXIMIZE, "maximize");
    CHECK(win_click(ctx, 800 - 21, 26) == AUI_WIN_CLOSE, "close");
    aui_in_mouse_move(ctx, 800 - 21, 26); /* pressed on close, released elsewhere: nothing */
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 1);
    window_frame(ctx, 800, 600, 1.0f, NULL);
    aui_in_mouse_move(ctx, 400, 300);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    window_frame(ctx, 800, 600, 1.0f, NULL);
    CHECK(aui_ctx_take_window_action(ctx) == AUI_WIN_NONE, "a press on close released elsewhere does nothing");
    aui_in_mouse_move(ctx, 140, 26); /* the application's button in the title bar still clicks */
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 1);
    window_frame(ctx, 800, 600, 1.0f, NULL);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    window_frame(ctx, 800, 600, 1.0f, &clicked);
    CHECK(clicked, "a button in the title bar is clicked as usual");
    aui_in_mouse_leave(ctx);
    window_frame(ctx, 800, 600, 1.0f, NULL);
}

/* tooltip targets: two neighbours, the top-right corner, the bottom edge (synthetic glyphs A, O) */
static const aui_rect TIP_A = {100, 10, 32, 32}, TIP_B = {140, 10, 32, 32}, TIP_C = {758, 0, 42, 52}, TIP_D = {100, 570, 80, 30};

static void tip_frame(aui_ctx *ctx, double t) {
    aui_begin(ctx, 800, 600, 1.0f, t);
    aui_tooltip(ctx, TIP_A, "OAOA\tAO");
    aui_tooltip(ctx, TIP_B, "AOAO");
    aui_tooltip(ctx, TIP_C, "AAAAAAAAAAAAAAAAAAAA");
    aui_tooltip(ctx, TIP_D, "OOOO");
    aui_tooltip(ctx, TIP_A, ""); /* no text: no tooltip, and no harm to the one above */
    aui_tooltip(ctx, TIP_A, NULL);
    aui_end(ctx);
}

static void tip_at(aui_ctx *ctx, aui_rect r) { aui_in_mouse_move(ctx, r.x + r.w * 0.5f, r.y + r.h * 0.5f); }

static void test_tooltip(aui_ctx *ctx) {
    const aui_theme *t = aui_theme_get(ctx);
    double now = aui_time();
    float nf;
    uint32_t i;
    int card = 0, hint = 0;
    aui_rect box;
    aui_in_mouse_move(ctx, 400, 300);
    tip_frame(ctx, now - 0.2);
    CHECK(!ctx->tip_visible && !ctx->tip_id, "no tooltip off the targets");
    /* cold: the pointer arrived 0.1 s ago (and trembles a little): nothing yet, one wake-up
     * asked for the rest of the 0.45 s; at 0.5 s it shows and asks for nothing more */
    tip_at(ctx, TIP_A);
    tip_frame(ctx, now - 0.10);
    aui_in_mouse_move(ctx, 118, 27);
    tip_frame(ctx, now);
    nf = (float)aui_next_frame(ctx);
    CHECK(!ctx->tip_visible && nf > 0.30f && nf <= 0.351f, "hovered 0.1 s: hidden, next frame in %.3f s", (double)nf);
    tip_frame(ctx, now + 0.40);
    CHECK(ctx->tip_visible && aui_next_frame(ctx) < 0, "hovered 0.5 s: shown, and no frame asked for while it rests");
    tip_frame(ctx, now + 2.0);
    CHECK(ctx->tip_visible && aui_next_frame(ctx) < 0, "resting: still shown, still no frame asked for");
    CHECK(!strcmp(ctx->tip_text, "OAOA") && !strcmp(ctx->tip_key, "AO"), "text and shortcut hint split at the tab");
    box = ctx->tip_box;
    CHECK(box.y == 10 + 32 + 6 && box.h == 26 && aui_absf(box.x + box.w * 0.5f - 116) <= 1, "under its target, centred (%.0f, %.0f)",
          (double)box.x, (double)box.y);
    CHECK(box.w >= 20 + aui_text_width(ctx, "OAOA", -1, 12, 0) + 10 + aui_text_width(ctx, "AO", -1, 12, 0), "wide enough for both texts");
    for (i = 0; i < ctx->cl.count; i++) {
        const aui_cmd *c = &ctx->cl.cmds[i];
        if (c->type == AUI_CMD_RECT && c->u.rect.x == box.x && c->u.rect.y == box.y && c->u.rect.w == box.w && c->u.rect.r[0] == 6 &&
            c->u.rect.fill == t->canvas && c->u.rect.stroke == t->line)
            card++;
        if (c->type == AUI_CMD_GLYPH && c->u.glyph.color == t->muted) hint++;
    }
    CHECK(card == 1 && hint >= 2, "the card (radius 6, canvas, line) and the muted hint (%d, %d)", card, hint);
    /* warm: sliding on to the neighbour, its tooltip comes after 0.10 s */
    tip_at(ctx, TIP_B);
    tip_frame(ctx, now + 2.05);
    CHECK(!ctx->tip_visible && ctx->tip_delay == 0.10 && aui_absf((float)(ctx->want_frame - ctx->time) - 0.10f) < 1e-4f,
          "the neighbour: hidden for its 0.10 s");
    tip_frame(ctx, now + 2.10);
    CHECK(!ctx->tip_visible, "neighbour at 0.05 s: hidden");
    tip_frame(ctx, now + 2.16);
    CHECK(ctx->tip_visible && !strcmp(ctx->tip_text, "AOAO") && !ctx->tip_key[0], "neighbour at 0.11 s: shown");
    /* leaving every target hides it at once; back 0.5 s later the delay is the cold one */
    aui_in_mouse_move(ctx, 400, 300);
    tip_frame(ctx, now + 2.2);
    CHECK(!ctx->tip_visible && !ctx->tip_id, "off the targets: hidden at once");
    tip_at(ctx, TIP_A);
    tip_frame(ctx, now + 2.7);
    CHECK(!ctx->tip_visible && ctx->tip_delay == 0.45, "back after 0.5 s: the cold delay again");
    tip_frame(ctx, now + 3.2);
    CHECK(ctx->tip_visible, "shown again");
    /* a press hides it at once, and the pressed target stays quiet until the pointer leaves */
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 1);
    CHECK(!ctx->tip_visible, "a press hides it at once");
    tip_frame(ctx, now + 3.3);
    aui_in_mouse_button(ctx, AUI_MOUSE_LEFT, 0);
    tip_frame(ctx, now + 3.4);
    tip_frame(ctx, now + 5.0);
    CHECK(!ctx->tip_visible && aui_next_frame(ctx) < 0, "after the click, none on the clicked target, no wake-up either");
    tip_at(ctx, TIP_B);
    tip_frame(ctx, now + 5.1);
    tip_frame(ctx, now + 5.6);
    CHECK(ctx->tip_visible, "another target after the click: shown");
    /* an open popup menu hides it */
    aui_begin(ctx, 800, 600, 1.0f, now + 5.7);
    aui_tooltip(ctx, TIP_B, "AOAO");
    aui_popup_menu(ctx, MENU5, 5);
    aui_end(ctx);
    CHECK(!ctx->tip_visible && ctx->menu_open, "a popup menu hides it");
    tip_frame(ctx, now + 6.5);
    CHECK(!ctx->tip_visible, "none while the menu is open");
    key(ctx, AUI_KEY_ESCAPE);
    tip_frame(ctx, now + 6.6);
    /* the window losing the focus hides it */
    tip_at(ctx, TIP_A);
    tip_frame(ctx, now + 7.0);
    tip_frame(ctx, now + 7.5);
    CHECK(ctx->tip_visible, "shown before the focus goes");
    aui_in_focus(ctx, 0);
    CHECK(!ctx->tip_visible && !ctx->tip_id, "losing the focus hides it at once");
    tip_frame(ctx, now + 8.5);
    CHECK(!ctx->tip_visible, "none while unfocused");
    aui_in_focus(ctx, 1);
    /* the top-right corner: pushed left, 6 units from the edge; the bottom edge: flipped up */
    tip_at(ctx, TIP_C);
    tip_frame(ctx, now + 9.0);
    tip_frame(ctx, now + 9.5);
    box = ctx->tip_box;
    CHECK(ctx->tip_visible && box.x + box.w == 800 - 6 && box.x >= 6 && box.y == 52 + 6, "top-right: kept 6 units in (%.0f + %.0f)",
          (double)box.x, (double)box.w);
    tip_at(ctx, TIP_D);
    tip_frame(ctx, now + 10.0);
    tip_frame(ctx, now + 10.5);
    box = ctx->tip_box;
    CHECK(ctx->tip_visible && box.y == 570 - 26 - 6 && box.y + box.h <= 600 - 6, "bottom edge: above its target (%.0f)", (double)box.y);
    /* the pointer leaving the window hides it */
    aui_in_mouse_leave(ctx);
    tip_frame(ctx, now + 10.6);
    CHECK(!ctx->tip_visible && !ctx->tip_id, "the pointer out of the window: hidden");
}

/* ------------------------------------------------------------------ SVG paths, icons, cursors */

/* the points of d emitted at scale k (path units to pixels); -1 when no path came out */
static int svg_points(const char *d, float k, aui_vec2 *out, int cap) {
    aui_cmd_list cl;
    int n = -1, i;
    aui_cmd_init(&cl);
    aui_svg_emit(&cl, d, 0, 0, k, 1, 0x000000FFu, AUI_PATH_STROKE);
    if (cl.count == 1) {
        n = (int)cl.cmds[0].u.path.pts_len;
        for (i = 0; i < n && i < cap; i++) out[i] = cl.pts[cl.cmds[0].u.path.pts_off + (uint32_t)i];
    }
    aui_cmd_free(&cl);
    return n;
}

static int near2(aui_vec2 p, float x, float y, float tol) { return aui_absf(p.x - x) <= tol && aui_absf(p.y - y) <= tol; }

/* coverage of d filled at scale k on a w x h target, in pixels */
static float svg_area(const char *d, float k, int w, int h) {
    aui_cmd_list cl;
    uint8_t *px = calloc((size_t)w * (size_t)h, 4);
    aui_target t;
    aui_irect all;
    float sum = 0;
    int i;
    aui_cmd_init(&cl);
    aui_svg_emit(&cl, d, 0, 0, k, 0, 0x000000FFu, AUI_PATH_FILL);
    t.pixels = px;
    t.w = w;
    t.h = h;
    t.stride = w * 4;
    t.format = AUI_PIX_RGBA8;
    all.x = all.y = 0;
    all.w = w;
    all.h = h;
    aui_raster(&t, &cl, NULL, all);
    for (i = 0; i < w * h; i++) sum += (float)px[(size_t)i * 4 + 3] / 255.0f;
    aui_cmd_free(&cl);
    free(px);
    return sum;
}

static void test_svg(void) {
    aui_vec2 p[4096];
    int n, i, bad = 0, worst = 0;
    float dmax = 0;
    /* atan2 by quadrant */
    CHECK(aui_absf(aui_atan2f(1, 1) - AUI_PI / 4) < 1e-5f && aui_absf(aui_atan2f(1, -1) - 3 * AUI_PI / 4) < 1e-5f &&
              aui_absf(aui_atan2f(-1, -1) + 3 * AUI_PI / 4) < 1e-5f && aui_absf(aui_atan2f(0, -1) - AUI_PI) < 1e-5f &&
              aui_absf(aui_atan2f(-2, 0) + AUI_PI / 2) < 1e-5f && aui_atan2f(0, 0) == 0,
          "atan2 in every quadrant");
    for (i = 0; i < 1000; i++) { /* the angle back through sin and cos */
        float y = rndf(-50, 50), x = rndf(-50, 50), r = aui_sqrtf(x * x + y * y), a = aui_atan2f(y, x);
        if (r > 0.01f) dmax = AUI_MAX(dmax, AUI_MAX(aui_absf(r * aui_cosf(a) - x), aui_absf(r * aui_sinf(a) - y)));
    }
    CHECK(dmax < 2e-3f, "atan2 agrees with sin and cos (%.6f)", (double)dmax);
    /* moveto with implicit linetos, absolute and relative; H V; compact numbers */
    n = svg_points("M1 2 3 4", 1, p, 64);
    CHECK(n == 2 && near2(p[0], 1, 2, 0) && near2(p[1], 3, 4, 0), "M with an implicit L");
    n = svg_points("m1 2 3 4 1 1", 1, p, 64);
    CHECK(n == 3 && near2(p[1], 4, 6, 0) && near2(p[2], 5, 7, 0), "m with implicit l, relative");
    n = svg_points("M10-5L.5.5l1e1-2E0", 1, p, 64);
    CHECK(n == 3 && near2(p[0], 10, -5, 0) && near2(p[1], 0.5f, 0.5f, 0) && near2(p[2], 10.5f, -1.5f, 1e-5f),
          "compact numbers: 10-5, .5.5, 1e1, -2E0");
    n = svg_points("M0 0H5V6h-1v-2L0 0", 1, p, 64);
    CHECK(n == 6 && near2(p[1], 5, 0, 0) && near2(p[2], 5, 6, 0) && near2(p[3], 4, 6, 0) && near2(p[4], 4, 4, 0), "H V h v");
    /* Z closes explicitly, and drawing after it starts from the subpath's start */
    n = svg_points("M1 1h4v4zl2 0", 1, p, 64);
    CHECK(n == 7 && near2(p[3], 1, 1, 0) && p[4].x >= AUI_PATH_MOVE && near2(p[5], 1, 1, 0) && near2(p[6], 3, 1, 0),
          "Z closes, the next line starts at the subpath's start");
    n = svg_points("M1 1M2 2L3 3", 1, p, 64);
    CHECK(n == 2 && near2(p[0], 2, 2, 0), "a lone moveto draws nothing");
    n = svg_points("L5 5", 1, p, 64);
    CHECK(n < 0, "path data must begin with a moveto");
    /* arc flags written as single digits: rx 2, ry 2, rot 0, large 0, sweep 1, to (4, 0) */
    n = svg_points("M0 0a2 2 0 014 0", 1, p, 4096);
    CHECK(n > 4 && near2(p[n - 1], 4, 0, 1e-4f), "compact arc flags: a2 2 0 014 0 ends at (4, 0)");
    for (i = 0, dmax = 0, worst = 0; i < n; i++) {
        float dx = p[i].x - 2, dy = p[i].y;
        dmax = AUI_MAX(dmax, aui_absf(aui_sqrtf(dx * dx + dy * dy) - 2));
        worst |= p[i].y > 1e-3f; /* sweep 1 in y-down coordinates: over the top, y <= 0 */
    }
    CHECK(dmax < 1e-3f && !worst, "the arc is the upper half of the circle (2, 0) r 2 (off by %.5f)", (double)dmax);
    n = svg_points("M0 0A2 2 0 0 0 4 0", 1, p, 4096);
    CHECK(n > 4 && p[n / 2].y > 1.9f, "sweep 0 goes under (%.2f)", (double)p[n / 2].y);
    n = svg_points("M0 0a1 1 0 0 1 10 0", 1, p, 4096);
    CHECK(n > 4 && near2(p[n / 2], 5, -5, 0.05f), "radii too small for the endpoints are scaled up");
    /* curves: C S Q T, absolute and relative, reflected controls; flattened within 0.1 pixel */
    n = svg_points("M0 0C0 40 40 40 40 0", 3, p, 4096);
    for (i = 0, dmax = 0; i <= 200; i++) { /* the true curve against the polyline */
        float tt = (float)i / 200, u = 1 - tt, x = 3 * (3 * u * tt * tt * 40 + tt * tt * tt * 40), y = 3 * (3 * u * u * tt * 40 + 3 * u * tt * tt * 40);
        float best = 1e9f;
        int k;
        for (k = 0; k + 1 < n; k++) {
            float ax = p[k].x, ay = p[k].y, bx = p[k + 1].x - ax, by = p[k + 1].y - ay, l2 = bx * bx + by * by;
            float s = l2 > 0 ? AUI_CLAMP(((x - ax) * bx + (y - ay) * by) / l2, 0, 1) : 0, ex = ax + bx * s - x, ey = ay + by * s - y;
            best = AUI_MIN(best, aui_sqrtf(ex * ex + ey * ey));
        }
        dmax = AUI_MAX(dmax, best);
    }
    CHECK(n > 2 && n <= 33 && dmax < 0.1f, "cubic flattened to %.3f px in %d points", (double)dmax, n);
    n = svg_points("M0 0c0 10 10 10 10 0s10-10 10 0", 1, p, 4096);
    CHECK(n > 3 && near2(p[n - 1], 20, 0, 1e-4f), "c and s with the reflected control");
    for (i = 0, worst = 0; i < n; i++) worst |= p[i].x > 10.5f && p[i].y > 0.5f; /* reflected: the second hump is below 0 */
    CHECK(!worst, "s reflects the previous control point");
    n = svg_points("M0 0Q5 10 10 0T20 0q5 10 10 0t10 0", 1, p, 4096);
    CHECK(n > 4 && near2(p[n - 1], 40, 0, 1e-4f), "Q T q t end where they should");
    /* the area of a filled circle made of two arcs, scale 4: within 2 % of pi r^2 */
    {
        float area = svg_area("M2 12a10 10 0 1 0 20 0a10 10 0 1 0-20 0z", 4, 100, 100), want = AUI_PI * 40 * 40;
        CHECK(aui_absf(area - want) / want < 0.02f, "filled circle: %.1f px for %.1f", (double)area, (double)want);
    }
    /* a zero-length stroked subpath is a dot */
    {
        aui_cmd_list cl;
        uint8_t px[32 * 32 * 4];
        aui_target t = {px, 32, 32, 32 * 4, AUI_PIX_RGBA8};
        aui_irect all = {0, 0, 32, 32};
        memset(px, 0, sizeof px);
        aui_cmd_init(&cl);
        aui_svg_emit(&cl, "M4 4h.01", 0, 0, 4, 6, 0x000000FFu, 0);
        aui_raster(&t, &cl, NULL, all);
        CHECK(px[(16 * 32 + 16) * 4 + 3] == 255 && px[(16 * 32 + 20) * 4 + 3] < 255 && px[(16 * 32 + 23) * 4 + 3] == 0,
              "M4 4h.01 stroked: a round dot");
        aui_cmd_free(&cl);
    }
    /* malformed data: the path ends where it breaks, never past 4096 points or the limits */
    {
        static const char alpha[] = "MmLlHhVvCcSsQqTtAaZz0123456789.-+eE, \t01";
        static const char *seeds[] = {"M12 2a10 10 0 1 0 0 20", "M0 0c1 2 3 4 5 6s7 8 9 10", "M1 1q2 2 3 3t4 4z", "M3 3h18v18H3z"};
        static char buf[20000];
        for (i = 0; i < 400; i++) {
            int len, k, kind = i % 5;
            if (kind == 0) { /* random characters of the grammar */
                len = 1 + (int)(rnd() % 120);
                for (k = 0; k < len; k++) buf[k] = alpha[rnd() % (sizeof alpha - 1)];
                buf[len] = 0;
            } else if (kind == 1) { /* a valid path, truncated */
                const char *s = seeds[rnd() % 4];
                len = (int)(rnd() % (uint32_t)strlen(s));
                memcpy(buf, s, (size_t)len);
                buf[len] = 0;
            } else if (kind == 2) { /* a valid path with characters changed */
                const char *s = seeds[rnd() % 4];
                len = (int)strlen(s);
                memcpy(buf, s, (size_t)len + 1);
                for (k = 0; k < 4; k++) buf[rnd() % (uint32_t)len] = alpha[rnd() % (sizeof alpha - 1)];
            } else if (kind == 3) { /* impossible numbers */
                static const char *odd[] = {"M1e38 1e38L1 1", "M0 0L1e999 2", "Mnan 0L1 1", "M0 0Linf 1", "M0 0a1e30 1e30 0 1 1 5 5",
                                            "M0 0a0 0 0 1 1 5 5", "M0 0L99999999999999999999 1", "M0 0 1e-999 1e+3",
                                            "M--1 2", "M1..2 3", "M0 0A1 1 0 2 1 3 3", "M0 0C1 1 1 1", "Z1 2 3", ".5.5.5"};
                snprintf(buf, sizeof buf, "%s", odd[rnd() % (sizeof odd / sizeof odd[0])]);
            } else { /* very long: 20000 characters of linetos and arcs */
                for (len = 0, k = 0; len < (int)sizeof buf - 40; k++)
                    len += snprintf(buf + len, sizeof buf - (size_t)len, k % 3 ? "l%d %d" : "a3 3 0 1%d 2 1", (int)(rnd() % 9) - 4,
                                    (int)(rnd() % 2));
                buf[0] = 'M';
            }
            n = svg_points(buf, 3, p, 4096);
            if (n > 4096) bad++;
            for (k = 0; k < n && k < 4096; k++)
                if (p[k].x < AUI_PATH_MOVE && !(p[k].x > -1e7f && p[k].x < 1e7f && p[k].y > -1e7f && p[k].y < 1e7f)) bad++;
        }
        CHECK(!bad, "400 malformed paths: no point past the limits (%d)", bad);
    }
}

static void test_icons(void) {
    aui_ctx *ctx = aui_create();
    uint8_t px[64 * 64 * 4];
    aui_target t = {px, 64, 64, 64 * 4, AUI_PIX_RGBA8};
    aui_irect all = {0, 0, 64, 64};
    aui_rect r = {8, 8, 48, 48};
    int i, empty = 0, outside = 0, names = 0, j;
    ctx->decorated = 1; /* no window border in the display list: only the icon */
    for (i = 0; i < AUI_ICON_COUNT; i++) {
        int x, y, ink = 0;
        aui_begin(ctx, 64, 64, 1.0f, 1.0 + i);
        aui_icon(ctx, i, r, 0x000000FFu, 0);
        aui_end(ctx);
        memset(px, 0, sizeof px);
        aui_raster(&t, aui_cmds(ctx), NULL, all);
        for (y = 0; y < 64; y++)
            for (x = 0; x < 64; x++) {
                int a = px[(y * 64 + x) * 4 + 3];
                if (!a) continue;
                ink++;
                if (x < 9 || x >= 55 || y < 9 || y >= 55) outside++; /* [2, 22] scaled is [12, 52], and half a stroke */
            }
        if (ink < 20) empty++; /* the thinnest, minimize, is one 30-pixel line */
        if (!aui_icon_name(i)[0]) names++;
        for (j = 0; j < i; j++) names += !strcmp(aui_icon_name(i), aui_icon_name(j));
    }
    CHECK(AUI_ICON_COUNT == 61, "61 icons (%d)", AUI_ICON_COUNT);
    CHECK(!empty && !outside, "every icon draws, within its 2-unit margin (%d empty, %d pixels outside)", empty, outside);
    CHECK(!names && !aui_icon_name(-1)[0] && !aui_icon_name(AUI_ICON_COUNT)[0], "every icon has a name of its own");
    aui_destroy(ctx);
}

/* the vector cursors: a light rim and a dark body on a 32-unit canvas, a soft black shadow that
 * fades out inside the image, 48 frames for PROGRESS and WAIT, the frame for a clock */
static void test_cursors(void) {
    static const float scales[3] = {1.0f, 1.5f, 2.0f};
    static uint8_t a[96 * 96 * 4], b[96 * 96 * 4], frames[AUI_CURSOR_FRAMES][48 * 48 * 4];
    int c, k, d, i, bad = 0, hot = 0, swap = 0, noshadow = 0, norim = 0, nobody = 0, noclear = 0, edge = 0, minshadow = 1 << 30;
    CHECK(aui_cursor_size(1.0f) == 32 && aui_cursor_size(1.5f) == 48 && aui_cursor_size(2.0f) == 64 && aui_cursor_size(3.0f) == 96 &&
              aui_cursor_size(9.0f) == 96 && aui_cursor_size(0.5f) == 32,
          "cursor sizes 32 / 48 / 64 / 96, from 32 to 96");
    for (k = 0; k < 3; k++)
        for (d = 0; d < 2; d++)
            for (c = 0; c < AUI_CURSOR_COUNT; c++) {
                int size = aui_cursor_size(scales[k]), hx = -1, hy = -1, hx2, hy2, x, y, shadow = 0, rim = 0, body = 0, clear = 0;
                aui_cursor_raster(c, size, d, 0.3f, AUI_PIX_RGBA8, a, &hx, &hy);
                aui_cursor_raster(c, size, d, 0.3f, AUI_PIX_BGRA8, b, &hx2, &hy2);
                hot += hx < 0 || hy < 0 || hx >= size || hy >= size || hx != hx2 || hy != hy2;
                for (y = 0; y < size; y++)
                    for (x = 0; x < size; x++) {
                        const uint8_t *q = a + (y * size + x) * 4, *r = b + (y * size + x) * 4;
                        int lo = AUI_MIN(q[0], AUI_MIN(q[1], q[2])), hi = AUI_MAX(q[0], AUI_MAX(q[1], q[2]));
                        bad += q[0] > q[3] || q[1] > q[3] || q[2] > q[3]; /* premultiplied */
                        shadow += hi == 0 && q[3] > 0 && q[3] < 160;      /* pure black, half transparent */
                        rim += q[3] >= 230 && lo >= 200;
                        body += c == AUI_CURSOR_NOT_ALLOWED ? q[3] == 255 && q[0] > 150 && q[1] < 130 && q[2] < 120
                                                            : q[3] == 255 && hi < 60;
                        clear += q[3] == 0;
                        swap += q[0] != r[2] || q[1] != r[1] || q[2] != r[0] || q[3] != r[3];
                        if (x == 0 || y == 0 || x == size - 1 || y == size - 1) edge = AUI_MAX(edge, q[3]);
                    }
                minshadow = AUI_MIN(minshadow, shadow);
                noshadow += shadow < size;
                norim += rim < 3;
                nobody += body < 3;
                noclear += clear < size * size / 3;
            }
    CHECK(!hot, "hotspots inside the image, the same in both formats (%d)", hot);
    CHECK(!bad, "premultiplied: no channel above alpha (%d)", bad);
    CHECK(!noshadow, "every cursor at 32, 48 and 64 px in both themes casts a soft black shadow (at least %d pixels)", minshadow);
    CHECK(edge <= 8, "no shadow cut off: the outermost pixels nearly clear (alpha %d at most)", edge);
    CHECK(!norim && !nobody, "a light rim and a dark body (red for not-allowed) in both themes (%d, %d)", norim, nobody);
    CHECK(!noclear, "every cursor stands on a clear background (%d)", noclear);
    CHECK(!swap, "RGBA and BGRA are the same pixels (%d)", swap);
    {
        int hx, hy;
        aui_cursor_raster(AUI_CURSOR_ARROW, 64, 0, 0, AUI_PIX_RGBA8, a, &hx, &hy);
        CHECK(a[(hy * 64 + hx) * 4 + 3] > 0 && a[((hy - 3) * 64 + hx) * 4 + 3] < 40 && a[(hy * 64 + hx - 3) * 4 + 3] < 40 && hx == 11 &&
                  hy == 6,
              "the arrow's hotspot is the pixel of its tip (%d, %d)", hx, hy);
        aui_cursor_raster(AUI_CURSOR_HAND, 64, 0, 0, AUI_PIX_RGBA8, a, &hx, &hy);
        CHECK(hx == 23 && hy == 8 && a[(hy * 64 + hx) * 4 + 3] > 0 && a[((hy - 3) * 64 + hx) * 4 + 3] < 40,
              "the hand's hotspot is its fingertip (%d, %d)", hx, hy);
        aui_cursor_raster(AUI_CURSOR_WAIT, 64, 0, 0, AUI_PIX_RGBA8, a, &hx, &hy);
        CHECK(hx == 31 && hy == 31, "the wait cursor's hotspot is its centre (%d, %d)", hx, hy);
    }
    /* the animations: 48 frames, all different, each from the next too, the loop closing as
     * smoothly as it runs, a clay comet that fades */
    for (c = AUI_CURSOR_PROGRESS; c <= AUI_CURSOR_WAIT; c++) {
        long diff[AUI_CURSOR_FRAMES], sum = 0;
        int f, g, same = 0, equal = 0, hx, hy, nocomet = 0, nofade = 0;
        const char *name = c == AUI_CURSOR_WAIT ? "WAIT" : "PROGRESS";
        for (f = 0; f < AUI_CURSOR_FRAMES; f++) {
            int bright = 0, faded = 0;
            aui_cursor_raster(c, 48, 0, (float)f / AUI_CURSOR_FRAMES, AUI_PIX_RGBA8, frames[f], &hx, &hy);
            for (i = 0; i < 48 * 48; i++) {
                const uint8_t *q = frames[f] + i * 4;
                if (q[3] == 255 && q[0] > q[1] && q[1] > q[2] && q[0] > q[2] + 60) bright += q[0] > 170;
                if (q[3] == 255 && q[0] > q[2] + 12 && q[0] > 40 && q[0] < 120) faded++;
            }
            nocomet += bright < 3;
            nofade += faded < 3;
        }
        for (f = 0; f < AUI_CURSOR_FRAMES; f++) {
            const uint8_t *x = frames[f], *y = frames[(f + 1) % AUI_CURSOR_FRAMES];
            diff[f] = 0;
            for (i = 0; i < 48 * 48 * 4; i++) diff[f] += x[i] > y[i] ? x[i] - y[i] : y[i] - x[i];
            same += diff[f] == 0;
            if (f < AUI_CURSOR_FRAMES - 1) sum += diff[f];
            for (g = f + 1; g < AUI_CURSOR_FRAMES; g++) equal += !memcmp(frames[f], frames[g], 48 * 48 * 4);
        }
        sum /= AUI_CURSOR_FRAMES - 1;
        CHECK(!same && !equal, "%s: 48 frames, all different (%d equal pairs)", name, equal);
        CHECK(diff[AUI_CURSOR_FRAMES - 1] * 2 > sum && diff[AUI_CURSOR_FRAMES - 1] < sum * 2,
              "%s: the loop closes as smoothly as it runs (%ld against %ld)", name, diff[AUI_CURSOR_FRAMES - 1], sum);
        CHECK(!nocomet && !nofade, "%s: a bright clay head and a fading tail in every frame (%d, %d)", name, nocomet, nofade);
    }
    {
        int hx, hy;
        aui_cursor_raster(AUI_CURSOR_PROGRESS, 48, 0, 1.25f, AUI_PIX_RGBA8, a, &hx, &hy);
        aui_cursor_raster(AUI_CURSOR_PROGRESS, 48, 0, 0.25f, AUI_PIX_RGBA8, b, &hx, &hy);
        CHECK(!memcmp(a, b, 48 * 48 * 4), "phase wraps around 1");
        aui_cursor_raster(-3, 48, 0, 0, AUI_PIX_RGBA8, a, &hx, &hy);
        aui_cursor_raster(AUI_CURSOR_ARROW, 48, 0, 0, AUI_PIX_RGBA8, b, &hx, &hy);
        CHECK(!memcmp(a, b, 48 * 48 * 4), "an unknown cursor draws the arrow");
    }
    /* the frame for a clock: 48 a turn of 0.8 s, so one every sixtieth of a second */
    {
        double big = 1e300, inf = big * big, nan = inf - inf, t;
        int last = 0, steps = 0, back = 0, seen[AUI_CURSOR_FRAMES] = {0}, off = 0, n;
        CHECK(aui_cursor_anim_frame(0.0) == 0 && aui_cursor_anim_frame(AUI_CURSOR_PERIOD) == 0 && aui_cursor_anim_frame(-1e-6) == 47 &&
                  aui_cursor_anim_frame(-0.4) == 24 && aui_cursor_anim_frame(0.4) == 24 && aui_cursor_anim_frame(0.8 - 1e-6) == 47,
              "anim frame at 0, a whole turn, just before 0, half a turn either side, just before a turn");
        CHECK(aui_cursor_anim_frame(nan) == 0 && aui_cursor_anim_frame(inf) == 0 && aui_cursor_anim_frame(-inf) == 0,
              "anim frame of NaN and infinities: 0");
        for (n = 0, t = 1e9; n < 7; n++, t *= 10) off += aui_cursor_anim_frame(t) < 0 || aui_cursor_anim_frame(t) >= AUI_CURSOR_FRAMES;
        for (n = 0; n <= 200; n++) off += aui_cursor_anim_frame(n * AUI_CURSOR_PERIOD + 1e-9) != 0;
        CHECK(!off, "anim frame in [0, 47] at huge clocks, 0 just past every turn (%d off)", off);
        for (n = 0; n <= 80000; n++) { /* a tenth of a millisecond at a time over a turn */
            int f = aui_cursor_anim_frame(n * 1e-5);
            if (n == 80000) break;
            seen[f] = 1;
            steps += f != last;
            back += f < last || f > last + 1;
            last = f;
        }
        for (n = 0, off = 0; n < AUI_CURSOR_FRAMES; n++) off += !seen[n] || aui_cursor_anim_frame(n / 60.0 + 1e-6) != n;
        CHECK(!back && steps == AUI_CURSOR_FRAMES - 1 && !off, "anim frame steps 0, 1, ... 47 over a turn, frame n from n / 60 s (%d, %d, %d)",
              back, steps, off);
    }
}

/* the image command's every byte is defined: two frames of the same image hash the same */
static void test_image_hash(void) {
    static uint8_t px[8 * 8 * 4];
    aui_cmd_list a, b;
    aui_cmd_image im;
    aui_damage *d = aui_damage_create();
    aui_irect out[8];
    uint64_t h1;
    int pass;
    CHECK(sizeof(aui_cmd_image) == offsetof(aui_cmd_image, reserved2) + sizeof(uint32_t), "aui_cmd_image has no tail padding");
    aui_cmd_init(&a);
    aui_cmd_init(&b);
    for (pass = 0; pass < 2; pass++) {
        memset(&im, pass ? 0x00 : 0xA5, sizeof im); /* garbage in whatever the fields below leave */
        im.x = 4;
        im.y = 4;
        im.w = im.h = 16;
        im.sx = im.sy = 0;
        im.sw = im.sh = 8;
        im.pixels = px;
        im.img_w = im.img_h = 8;
        im.stride = 32;
        im.gen = 7;
        im.radius = 0;
        im.tint = 0xFFFFFFFFu;
        im.filter = AUI_FILTER_NEAREST;
        im.flags = 0;
        aui_cmd_add_image(pass ? &b : &a, &im);
    }
    CHECK(!memcmp(&a.cmds[0], &b.cmds[0], sizeof(aui_cmd)), "image commands are byte-identical whatever the reserved fields held");
    aui_damage_compute(d, &a, 64, 64, out, 8);
    h1 = aui_damage_frame_hash(d);
    CHECK(aui_damage_compute(d, &b, 64, 64, out, 8) == 0 && aui_damage_frame_hash(d) == h1, "the same image two frames: nothing dirty");
    aui_cmd_free(&a);
    aui_cmd_free(&b);
    aui_damage_destroy(d);
}

static void test_atlas(void) {
    buf f = make_ttf(1);
    aui_font font;
    aui_atlas_t a;
    aui_scratch s;
    const aui_glyph_entry *e, *first;
    uint8_t keep[128 * 128];
    int i, px, ok = 1;
    uint16_t fu, fv, fw, fh;
    memset(&s, 0, sizeof s);
    aui_ttf_open(&font, f.p, f.n, 0, NULL);
    aui_atlas_init(&a);
    /* thousands of distinct sizes over many frames: the atlas grows to 2048 and then evicts */
    for (i = 0; i < 2400; i++) {
        a.frame++;
        e = aui_atlas_get(&a, &font, 0, (uint32_t)(1 + (i & 1)), 20.0f + (float)(i % 400) * 0.25f, (i / 400) & 3, &s);
        if (!e) ok = 0;
    }
    CHECK(ok, "every glyph placed while older bands can be evicted");
    CHECK(a.size == AUI_ATLAS_MAX && a.evictions > 0, "grown to %d x %d, %u evictions", a.size, a.size, a.evictions);
    CHECK((size_t)a.size * (size_t)a.size <= 4u * 1024 * 1024, "atlas pixels bounded by 4 MiB");
    CHECK(a.nslots_used <= AUI_GLYPH_SLOTS, "glyph table bounded");
    /* within one frame nothing in use is evicted: the first glyph keeps its pixels */
    a.frame++;
    first = aui_atlas_get(&a, &font, 0, 1, 90, 1, &s);
    CHECK(first && first->w > 0, "a glyph for the frame");
    if (!first) return;
    fu = first->u;
    fv = first->v;
    fw = first->w;
    fh = first->h;
    for (i = 0; i < fh; i++) memcpy(keep + i * 128, a.px + (size_t)(fv + i) * (size_t)a.size + fu, fw);
    for (px = 0, i = 0; i < 6000; i++)
        if (!aui_atlas_get(&a, &font, 1 + (i % 7), (uint32_t)(1 + (i & 1)), 30.0f + (float)(i % 300) * 0.25f, i & 3, &s)) px++;
    for (i = 0, ok = 1; i < fh; i++) ok &= !memcmp(keep + i * 128, a.px + (size_t)(fv + i) * (size_t)a.size + fu, fw);
    CHECK(ok, "glyphs drawn earlier in the frame are never overwritten (%d refused for the frame)", px);
    aui_atlas_free(&a);
    aui_scratch_free(&s);
    free(f.p);
}

static void test_system_fonts(void) {
    aui_ctx *ctx = aui_create();
    int n = aui_font_autodetect(ctx), i;
    const aui_font_info *fi;
    if (!n) {
        printf("system fonts: none found, skipped\n");
        aui_destroy(ctx);
        return;
    }
    for (i = 0; i < aui_font_count(ctx, AUI_FONT_UI); i++) {
        const char *base, *c;
        fi = aui_font_get(ctx, AUI_FONT_UI, i);
        for (base = c = fi->path; *c; c++) /* the file name only: logs carry no home directory */
            if (*c == '/' || *c == '\\') base = c + 1;
        printf("system font: %s (%s, %d glyphs)\n", fi->family, base, fi->glyphs);
    }
    {
        aui_scratch s;
        aui_glyph_bitmap bm;
        int font;
        uint32_t gid;
        memset(&s, 0, sizeof s);
        aui_fonts_lookup(&ctx->fonts, AUI_FONT_UI, 'g', &font, &gid);
        CHECK(font >= 0 && gid > 0, "a Latin glyph in the system fonts");
        if (font >= 0 && !aui_ttf_raster(&ctx->fonts.font[font / 4][font % 4], gid, 40, 0, &bm, &s)) {
            CHECK(bm.w > 5 && bm.h > 10 && coverage_sum(&bm) > 40, "g rasterized: %dx%d", bm.w, bm.h);
            free(bm.a8);
        }
        aui_fonts_lookup(&ctx->fonts, AUI_FONT_UI, 0xE9, &font, &gid); /* usually a compound glyph */
        if (font >= 0 && gid) CHECK(aui_ttf_outline(&ctx->fonts.font[font / 4][font % 4], gid, 0.05f, 0, &s.segs, &s.seg_cap) > 4, "é outline");
        aui_fonts_lookup(&ctx->fonts, AUI_FONT_UI, 0x6C38, &font, &gid);
        if (font >= 0 && gid && !aui_ttf_raster(&ctx->fonts.font[font / 4][font % 4], gid, 40, 0, &bm, &s)) {
            CHECK(bm.w > 20 && coverage_sum(&bm) > 150, "永 rasterized: %dx%d", bm.w, bm.h);
            printf("system fonts: 永 at 40 px is %d x %d, coverage %.0f px\n", bm.w, bm.h, (double)coverage_sum(&bm));
            free(bm.a8);
        } else {
            printf("system fonts: no CJK glyph for 永 (no CJK font installed)\n");
        }
        aui_scratch_free(&s);
    }
    aui_destroy(ctx);
}

#if defined(__linux__)
static void test_x11(void);
#endif

int main(int argc, char **argv) {
    aui_ctx *ctx;
    buf f = make_ttf(1);
    int fuzz = 400, i;
    for (i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--fuzz") && i + 1 < argc) fuzz = atoi(argv[++i]);
    printf("test_core: Acuens UI %s, SIMD %s (best %s)\n", AUI_VERSION, aui_simd_name(aui_simd_level()), aui_simd_name(aui_simd_best()));
    test_utf8();
    test_font();
    test_coverage();
    test_kernels();
    test_raster();
    test_damage();
    test_edit();
    test_atlas();
    ctx = aui_create();
    aui_font_add_memory(ctx, AUI_FONT_UI, f.p, f.n, 0, "synthetic");
    test_vtable(ctx);
    test_input(ctx);
    test_imageview(ctx);
    test_menu_focus(ctx);
    test_menu(ctx);
    test_window(ctx);
    test_tooltip(ctx);
    aui_destroy(ctx);
    test_image_hash();
    test_svg();
    test_icons();
    test_cursors();
    free(f.p);
    test_system_fonts();
#if defined(__linux__)
    test_x11();
#endif
    test_fuzz(fuzz);
    printf("test_core: %d checks, %d failures: %s\n", checks, failures, failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}

#if defined(__linux__)
/* ------------------------------------------------------------------ X11 wire encoding */

static size_t xauth_entry(uint8_t *p, unsigned family, const char *addr, const char *num, const uint8_t *cookie, size_t clen) {
    const char *name = "MIT-MAGIC-COOKIE-1";
    const uint8_t *s[4];
    size_t len[4], k, o = 0;
    s[0] = (const uint8_t *)addr;
    s[1] = (const uint8_t *)num;
    s[2] = (const uint8_t *)name;
    s[3] = cookie;
    len[0] = strlen(addr);
    len[1] = strlen(num);
    len[2] = strlen(name);
    len[3] = clen;
    p[o++] = (uint8_t)(family >> 8);
    p[o++] = (uint8_t)family;
    for (k = 0; k < 4; k++) {
        p[o++] = (uint8_t)(len[k] >> 8);
        p[o++] = (uint8_t)len[k];
        memcpy(p + o, s[k], len[k]);
        o += len[k];
    }
    return o;
}

static void test_x11(void) {
    uint8_t req[64], auth[256];
    char host[64];
    int n, disp = -1, screen = -1;
    char path[256];
    aui_x11_cookie ck;
    CHECK(aui_x11_parse_display(":0", path, sizeof path, &disp, &screen) == 0 && disp == 0 && screen == 0 &&
              !strcmp(path, "/tmp/.X11-unix/X0"), "DISPLAY :0");
    CHECK(aui_x11_parse_display("unix:12.1", path, sizeof path, &disp, &screen) == 0 && disp == 12 && screen == 1, "DISPLAY unix:12.1");
    CHECK(aui_x11_parse_display("/tmp/x/sock:3", path, sizeof path, &disp, &screen) == 0 && disp == 3 && !strcmp(path, "/tmp/x/sock"),
          "DISPLAY as a socket path");
    CHECK(aui_x11_parse_display("example.org:0", path, sizeof path, &disp, &screen) < 0, "TCP displays refused");
    /* an Xauthority file: another host's entry, a wildcard for display 5, ours for display 7 */
    {
        static const uint8_t cookie[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        size_t len = 0;
        strcpy(host, "testhost");
        len += xauth_entry(auth + len, 256, "otherhost", "7", cookie, 16);
        len += xauth_entry(auth + len, 0xFFFF, "", "5", cookie, 16);
        len += xauth_entry(auth + len, 256, host, "7", cookie + 1, 15);
        CHECK(aui_x11_find_cookie(auth, len, host, 7, &ck) == 0 && ck.len == 15 && ck.data[0] == 2, "Xauthority: our host's entry for display 7");
        CHECK(aui_x11_find_cookie(auth, len, host, 5, &ck) == 0 && ck.len == 16, "Xauthority: wildcard entry");
        CHECK(aui_x11_find_cookie(auth, len, host, 9, &ck) < 0, "Xauthority: no entry for display 9");
        CHECK(aui_x11_find_cookie(auth, len - 3, host, 7, &ck) < 0, "Xauthority: truncated file refused");
        aui_x11_find_cookie(auth, len, host, 5, &ck);
    }
    n = aui_x11_encode_setup(req, sizeof req, &ck);
    CHECK(n == 12 + 20 + 16 && req[0] == 'l' && req[2] == 11 && req[6] == 18 && !memcmp(req + 12, "MIT-MAGIC-COOKIE-1", 18),
          "connection setup with the cookie, padded");
    n = aui_x11_encode_put_image(req, sizeof req, 0x200001, 0x200002, 640, 3, 10, 20, 24);
    CHECK(n == 24 && req[0] == 72 && req[1] == 2 && (req[2] | req[3] << 8) == (24 + 640 * 3 * 4) / 4, "PutImage header");
    CHECK(aui_x11_rows_per_request(65535, 3840) == (65535 * 4 - 24) / (3840 * 4) && aui_x11_rows_per_request(4096, 3840) == 1,
          "PutImage slices follow maximum_request_length");
    {
        uint8_t ev[32];
        aui_x11_event e;
        memset(ev, 0, sizeof ev);
        ev[0] = 4; /* ButtonPress */
        ev[1] = 5; /* wheel down */
        ev[20] = 0x2C; ev[21] = 0x01; ev[22] = 0xFE; ev[23] = 0xFF; /* root (300, -2): a window partly off screen */
        ev[24] = 100; ev[25] = 0; ev[26] = 50; ev[27] = 0;
        ev[28] = 1; /* Shift */
        CHECK(aui_x11_decode_event(ev, &e) == 4 && e.detail == 5 && e.x == 100 && e.y == 50 && (e.state & 1), "ButtonPress decoded");
        CHECK(e.root_x == 300 && e.root_y == -2, "root position decoded, signed (%d, %d)", e.root_x, e.root_y);
        memset(ev, 0, sizeof ev);
        ev[0] = 28; /* PropertyNotify */
        ev[4] = 0x05; ev[5] = 0x00; ev[6] = 0x40; ev[7] = 0x00; /* window 0x400005 */
        ev[8] = 0xD2; ev[9] = 0x00;                         /* atom 210 */
        ev[16] = 1;                                         /* Deleted */
        CHECK(aui_x11_decode_event(ev, &e) == 28 && e.window == 0x400005 && e.atom == 210 && e.state == 1, "PropertyNotify decoded");
        ev[0] = 22; /* ConfigureNotify */
        ev[20] = 0x80; ev[21] = 0x07; ev[22] = 0x38; ev[23] = 0x04;
        CHECK(aui_x11_decode_event(ev, &e) == 22 && e.width == 1920 && e.height == 1080, "ConfigureNotify decoded");
    }
    CHECK(aui_x11_keysym_text(0x61, 0) == 'a' && aui_x11_keysym_text(0x41, 0) == 'A' && aui_x11_keysym_text(0x01004E2D, 0) == 0x4E2D &&
              aui_x11_keysym_text(0xFF0D, 0) == 0, "keysyms to text");
    CHECK(aui_x11_keysym_key(0xFF51) == AUI_KEY_LEFT && aui_x11_keysym_key(0x76) == AUI_KEY_V && aui_x11_keysym_key(0xFF55) == AUI_KEY_PAGEUP,
          "keysyms to keys");
}
#endif
