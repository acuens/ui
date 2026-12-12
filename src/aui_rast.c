/*
 * aui_rast.c - CPU rasterizer of the five display list primitives.
 *
 * Every kernel exists as a plain C99 scalar reference; SSE2 (x86-64 baseline), AVX2
 * (chosen at run time with CPUID, compiled per function with target("avx2"), never with a
 * global -mavx2) and NEON (aarch64) versions perform the same integer and float operations
 * in the same order, so they agree with the reference to the last bit or within 1 LSB.
 *
 * Each output pixel is a pure function of its coordinates and of the command, never of
 * where a span or a dirty rectangle starts: a partial redraw writes exactly the bytes a
 * full redraw would.
 */
#include "aui_internal.h"

#if defined(AUI_HAVE_SSE2) && defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#define AUI_HAVE_AVX2 1
#include <immintrin.h>
#include <cpuid.h>
#endif
#if defined(AUI_HAVE_NEON)
#include <arm_neon.h>
#endif

/* ------------------------------------------------------------------ math */

float aui_sinf(float x) {
    float k, x2;
    int neg = 0;
    if (!(x > -1.0e7f && x < 1.0e7f)) return 0.0f;
    k = aui_floorf(x * (1.0f / (2.0f * AUI_PI)) + 0.5f);
    x -= k * (2.0f * AUI_PI); /* [-pi, pi] */
    if (x < 0.0f) { x = -x; neg = 1; }
    if (x > 0.5f * AUI_PI) x = AUI_PI - x; /* [0, pi/2] */
    x2 = x * x;
    x = x * (1.0f + x2 * (-1.0f / 6 + x2 * (1.0f / 120 + x2 * (-1.0f / 5040 + x2 * (1.0f / 362880 - x2 / 39916800.0f)))));
    return neg ? -x : x;
}

float aui_cosf(float x) { return aui_sinf(x + 0.5f * AUI_PI); }

/* ------------------------------------------------------------------ colours and scratch */

uint32_t aui_pack(aui_color c, int format) {
    uint32_t r = c >> 24, g = (c >> 16) & 0xFF, b = (c >> 8) & 0xFF, a = c & 0xFF;
    if (format == AUI_PIX_RGBA8) return r | g << 8 | b << 16 | a << 24;
    return b | g << 8 | r << 16 | a << 24;
}

uint32_t aui_pack_premul(aui_color c, int format) {
    uint32_t a = c & 0xFF;
    uint32_t r = aui_div255((c >> 24) * a), g = aui_div255(((c >> 16) & 0xFF) * a), b = aui_div255(((c >> 8) & 0xFF) * a);
    return aui_pack(r << 24 | g << 16 | b << 8 | a, format);
}

void *aui_grow(void *p, size_t *cap, size_t want, size_t elem) {
    size_t n;
    void *q;
    if (want <= *cap) return p;
    n = *cap ? *cap : 64;
    while (n < want) n *= 2;
    q = realloc(p, n * elem);
    if (!q) return NULL;
    *cap = n;
    return q;
}

void aui_scratch_free(aui_scratch *s) {
    free(s->acc);
    free(s->m0);
    free(s->m1);
    free(s->px);
    free(s->segs);
    memset(s, 0, sizeof *s);
}

static int scratch_need(aui_scratch *s, size_t acc, size_t m, size_t px) {
    if (acc) {
        float *a = aui_grow(s->acc, &s->acc_cap, acc, sizeof(float));
        if (!a) return -1;
        s->acc = a;
    }
    if (m) {
        uint8_t *m0 = aui_grow(s->m0, &s->m0_cap, m, 1), *m1;
        if (!m0) return -1;
        s->m0 = m0;
        m1 = aui_grow(s->m1, &s->m1_cap, m, 1);
        if (!m1) return -1;
        s->m1 = m1;
    }
    if (px) {
        uint32_t *p = aui_grow(s->px, &s->px_cap, px, sizeof(uint32_t));
        if (!p) return -1;
        s->px = p;
    }
    return 0;
}

/* ------------------------------------------------------------------ analytic coverage */

static inline void acc_add(float *row, int w, int i, float v) {
    if (i < 0) i = 0;
    if (i < w) row[i] += v;
}

/* One row of a line: the signed area right of the line within the row, spread over the
 * cells it crosses (font-rs style accumulation). xa, xb in absolute pixels. */
static void acc_span(float *row, int w, int x0, float xa, float xb, float d) {
    float lo = xa < xb ? xa : xb, hi = xa < xb ? xb : xa;
    float lof = aui_floorf(lo), hic = aui_ceilf(hi);
    int loi = (int)lof - x0, hii = (int)hic - x0;
    if (hii <= loi + 1) {
        float xmf = 0.5f * (xa + xb) - lof;
        acc_add(row, w, loi, d - d * xmf);
        acc_add(row, w, loi + 1, d * xmf);
    } else {
        float s = 1.0f / (hi - lo);
        float x0f = lo - lof;
        float a0 = 0.5f * s * (1.0f - x0f) * (1.0f - x0f);
        float x1f = hi - hic + 1.0f;
        float am = 0.5f * s * x1f * x1f;
        acc_add(row, w, loi, d * a0);
        if (hii == loi + 2) {
            acc_add(row, w, loi + 1, d * (1.0f - a0 - am));
        } else {
            float a1 = s * (1.5f - x0f);
            float a2 = a1 + (float)(hii - loi - 3) * s;
            int xi = loi + 2, xe = hii - 1;
            acc_add(row, w, loi + 1, d * (a1 - a0));
            if (xi < 0) { /* cells left of the region: their sum lands in cell 0 */
                int k = (xe < 0 ? xe : 0) - xi;
                row[0] += (float)k * (d * s);
                xi += k;
            }
            if (xe > w) xe = w;
            for (; xi < xe; xi++) row[xi] += d * s;
            acc_add(row, w, hii - 1, d * (1.0f - a2 - am));
        }
        acc_add(row, w, hii, d * am);
    }
}

void aui_cover_fill(const aui_seg *segs, int n, int x0, int y0, int w, int h, uint8_t *out, int out_stride, float *acc) {
    int i, x, y;
    if (w <= 0 || h <= 0) return;
    memset(acc, 0, sizeof(float) * (size_t)w * (size_t)h);
    for (i = 0; i < n; i++) {
        float ax = segs[i].x0, ay = segs[i].y0, bx = segs[i].x1, by = segs[i].y1, dir = 1.0f, dxdy;
        int r, r0, r1;
        if (ay == by || !(ay == ay) || !(by == by)) continue;
        if (ay > by) {
            float t = ax; ax = bx; bx = t;
            t = ay; ay = by; by = t;
            dir = -1.0f;
        }
        if (by <= (float)y0 || ay >= (float)(y0 + h)) continue;
        dxdy = (bx - ax) / (by - ay);
        r0 = aui_ifloor(ay);
        r1 = aui_iceil(by);
        if (r0 < y0) r0 = y0;
        if (r1 > y0 + h) r1 = y0 + h;
        for (r = r0; r < r1; r++) {
            float yt = (float)r > ay ? (float)r : ay;
            float yb = (float)(r + 1) < by ? (float)(r + 1) : by;
            float xt = ax + (yt - ay) * dxdy;
            float xb = yb == by ? bx : ax + (yb - ay) * dxdy;
            acc_span(acc + (size_t)(r - y0) * (size_t)w, w, x0, xt, xb, (yb - yt) * dir);
        }
    }
    for (y = 0; y < h; y++) {
        const float *a = acc + (size_t)y * (size_t)w;
        uint8_t *o = out + (size_t)y * (size_t)out_stride;
        float s = 0.0f;
        for (x = 0; x < w; x++) {
            float v;
            s += a[x];
            v = s < 0.0f ? -s : s;
            if (v > 1.0f) v = 1.0f;
            o[x] = (uint8_t)(v * 255.0f + 0.5f);
        }
    }
}

/* ------------------------------------------------------------------ scalar reference kernels */

static void k_fill_c(uint32_t *d, int n, uint32_t c) {
    int i;
    for (i = 0; i < n; i++) d[i] = c;
}

static inline uint32_t over_c(uint32_t d, uint32_t s) { /* s premultiplied */
    uint32_t ia = 255u - (s >> 24), r = 0;
    int k;
    for (k = 0; k < 32; k += 8) {
        uint32_t v = ((s >> k) & 0xFF) + aui_div255(((d >> k) & 0xFF) * ia);
        r |= (v > 255u ? 255u : v) << k;
    }
    return r;
}

static inline uint32_t scale_c(uint32_t c, uint32_t m) {
    return aui_div255((c & 0xFF) * m) | aui_div255(((c >> 8) & 0xFF) * m) << 8 | aui_div255(((c >> 16) & 0xFF) * m) << 16 |
           aui_div255((c >> 24) * m) << 24;
}

static void k_blend_c(uint32_t *d, int n, uint32_t cp) {
    int i;
    for (i = 0; i < n; i++) d[i] = over_c(d[i], cp);
}

static void k_blend_mask_c(uint32_t *d, const uint8_t *m, int n, uint32_t cp) {
    int i;
    for (i = 0; i < n; i++)
        if (m[i]) d[i] = over_c(d[i], m[i] == 255 ? cp : scale_c(cp, m[i]));
}

static void k_blend_mask2_c(uint32_t *d, const uint8_t *mf, const uint8_t *ms, int n, uint32_t fp, uint32_t sp) {
    int i, k;
    for (i = 0; i < n; i++) {
        uint32_t a = scale_c(fp, mf[i]), b = scale_c(sp, ms[i]), s = 0;
        for (k = 0; k < 32; k += 8) {
            uint32_t v = ((a >> k) & 0xFF) + ((b >> k) & 0xFF);
            s |= (v > 255u ? 255u : v) << k;
        }
        d[i] = over_c(d[i], s);
    }
}

static void k_blend_src_c(uint32_t *d, const uint32_t *src, const uint8_t *m, int n) {
    int i;
    for (i = 0; i < n; i++) d[i] = over_c(d[i], m ? scale_c(src[i], m[i]) : src[i]);
}

static inline float rr_dist(float px, float py, const aui_rrect_params *p, int top) {
    float qx = aui_absf(px - p->cx) - p->hw, qy = aui_absf(py - p->cy) - p->hh;
    float r = px < p->cx ? (top ? p->r[0] : p->r[3]) : (top ? p->r[1] : p->r[2]);
    float mx, my;
    qx = qx + r;
    qy = qy + r;
    mx = qx > 0.0f ? qx : 0.0f;
    my = qy > 0.0f ? qy : 0.0f;
    return aui_sqrtf(mx * mx + my * my) + AUI_MIN(AUI_MAX(qx, qy), 0.0f) - r;
}

static inline float clamp01(float v) { return AUI_MIN(AUI_MAX(v, 0.0f), 1.0f); }

static void k_rrect_row_c(uint8_t *fill, uint8_t *stroke, int x0, int n, float py, const aui_rrect_params *p) {
    int i, top = py < p->cy;
    for (i = 0; i < n; i++) {
        float px = (float)(x0 + i) + 0.5f;
        float d = rr_dist(px, py, p, top);
        float outer = clamp01(0.5f - d);
        int o8 = (int)(outer * 255.0f + 0.5f);
        if (p->sw > 0.0f) {
            float inner = clamp01(0.5f - d - p->sw);
            int f8 = (int)(inner * 255.0f + 0.5f);
            fill[i] = (uint8_t)f8;
            stroke[i] = (uint8_t)(o8 - f8);
        } else {
            fill[i] = (uint8_t)o8;
        }
    }
}

static inline uint32_t premul_px(uint32_t c) { /* RGBA bytes, straight -> premultiplied */
    uint32_t a = c >> 24;
    if (a == 255) return c;
    return aui_div255((c & 0xFF) * a) | aui_div255(((c >> 8) & 0xFF) * a) << 8 | aui_div255(((c >> 16) & 0xFF) * a) << 16 |
           a << 24;
}

static inline uint32_t swap_rb(uint32_t c) { return (c & 0xFF00FF00u) | (c & 0xFF) << 16 | ((c >> 16) & 0xFF); }

static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* bilinear: 16.16 fixed point, 7-bit weights, clamp to edge, taps premultiplied */
static void k_bilinear_row_c(uint32_t *out, const uint8_t *img, int stride, int iw, int ih, int64_t u, int64_t du,
                             int64_t v, int n, int swap) {
    int64_t vv = v - 32768;
    int iy = (int)(vv >> 16), fy = (int)((vv >> 9) & 127);
    const uint32_t *r0 = (const uint32_t *)(const void *)(img + (size_t)clampi(iy, 0, ih - 1) * (size_t)stride);
    const uint32_t *r1 = (const uint32_t *)(const void *)(img + (size_t)clampi(iy + 1, 0, ih - 1) * (size_t)stride);
    int i, k;
    for (i = 0; i < n; i++) {
        int64_t uu = u + du * i - 32768;
        int ix = (int)(uu >> 16), fx = (int)((uu >> 9) & 127);
        int xa = clampi(ix, 0, iw - 1), xb = clampi(ix + 1, 0, iw - 1);
        uint32_t p00 = premul_px(r0[xa]), p01 = premul_px(r0[xb]), p10 = premul_px(r1[xa]), p11 = premul_px(r1[xb]);
        uint32_t res = 0;
        for (k = 0; k < 32; k += 8) {
            int t = (int)((p00 >> k) & 0xFF) * (128 - fx) + (int)((p01 >> k) & 0xFF) * fx;
            int b = (int)((p10 >> k) & 0xFF) * (128 - fx) + (int)((p11 >> k) & 0xFF) * fx;
            res |= (uint32_t)((t * (128 - fy) + b * fy + 8192) >> 14) << k;
        }
        out[i] = swap ? swap_rb(res) : res;
    }
}

static const aui_kernels K_SCALAR = {k_fill_c, k_blend_c, k_blend_mask_c, k_blend_mask2_c,
                                     k_blend_src_c, k_rrect_row_c, k_bilinear_row_c};

/* ------------------------------------------------------------------ SSE2 */

#if defined(AUI_HAVE_SSE2)

static inline __m128i div255_16(__m128i x) {
    x = _mm_add_epi16(x, _mm_set1_epi16(128));
    return _mm_srli_epi16(_mm_add_epi16(x, _mm_srli_epi16(x, 8)), 8);
}

static inline __m128i alpha_bcast16(__m128i x) { /* 16-bit lanes: channel 3 of each pixel to all four */
    return _mm_shufflehi_epi16(_mm_shufflelo_epi16(x, 0xFF), 0xFF);
}

/* s, d: two pixels in 16-bit lanes; s premultiplied */
static inline __m128i over16(__m128i d, __m128i s) {
    __m128i ia = _mm_sub_epi16(_mm_set1_epi16(255), alpha_bcast16(s));
    __m128i r = _mm_add_epi16(s, div255_16(_mm_mullo_epi16(d, ia)));
    return _mm_min_epi16(r, _mm_set1_epi16(255));
}

static inline __m128i expand_mask4(const uint8_t *m) { /* 4 mask bytes -> each repeated 4 times */
    uint32_t w;
    __m128i v;
    memcpy(&w, m, 4);
    v = _mm_cvtsi32_si128((int)w);
    v = _mm_unpacklo_epi8(v, v);
    return _mm_unpacklo_epi16(v, v);
}

static void k_fill_sse2(uint32_t *d, int n, uint32_t c) {
    __m128i v = _mm_set1_epi32((int)c);
    int i = 0;
    for (; i + 4 <= n; i += 4) _mm_storeu_si128((__m128i *)(void *)(d + i), v);
    for (; i < n; i++) d[i] = c;
}

static void k_blend_sse2(uint32_t *d, int n, uint32_t cp) {
    __m128i z = _mm_setzero_si128(), s = _mm_unpacklo_epi8(_mm_set1_epi32((int)cp), z);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        __m128i x = _mm_loadu_si128((const __m128i *)(const void *)(d + i));
        __m128i lo = over16(_mm_unpacklo_epi8(x, z), s), hi = over16(_mm_unpackhi_epi8(x, z), s);
        _mm_storeu_si128((__m128i *)(void *)(d + i), _mm_packus_epi16(lo, hi));
    }
    for (; i < n; i++) d[i] = over_c(d[i], cp);
}

static void k_blend_mask_sse2(uint32_t *d, const uint8_t *m, int n, uint32_t cp) {
    __m128i z = _mm_setzero_si128(), c = _mm_unpacklo_epi8(_mm_set1_epi32((int)cp), z);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        uint32_t mw;
        __m128i mm, x, lo, hi;
        memcpy(&mw, m + i, 4);
        if (!mw) continue;
        mm = expand_mask4(m + i);
        x = _mm_loadu_si128((const __m128i *)(const void *)(d + i));
        lo = over16(_mm_unpacklo_epi8(x, z), div255_16(_mm_mullo_epi16(c, _mm_unpacklo_epi8(mm, z))));
        hi = over16(_mm_unpackhi_epi8(x, z), div255_16(_mm_mullo_epi16(c, _mm_unpackhi_epi8(mm, z))));
        _mm_storeu_si128((__m128i *)(void *)(d + i), _mm_packus_epi16(lo, hi));
    }
    for (; i < n; i++)
        if (m[i]) d[i] = over_c(d[i], m[i] == 255 ? cp : scale_c(cp, m[i]));
}

static void k_blend_mask2_sse2(uint32_t *d, const uint8_t *mf, const uint8_t *ms, int n, uint32_t fp, uint32_t sp) {
    __m128i z = _mm_setzero_si128(), f = _mm_unpacklo_epi8(_mm_set1_epi32((int)fp), z);
    __m128i s = _mm_unpacklo_epi8(_mm_set1_epi32((int)sp), z), lim = _mm_set1_epi16(255);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        __m128i a = expand_mask4(mf + i), b = expand_mask4(ms + i);
        __m128i x = _mm_loadu_si128((const __m128i *)(const void *)(d + i));
        __m128i slo = _mm_min_epi16(_mm_add_epi16(div255_16(_mm_mullo_epi16(f, _mm_unpacklo_epi8(a, z))),
                                                  div255_16(_mm_mullo_epi16(s, _mm_unpacklo_epi8(b, z)))), lim);
        __m128i shi = _mm_min_epi16(_mm_add_epi16(div255_16(_mm_mullo_epi16(f, _mm_unpackhi_epi8(a, z))),
                                                  div255_16(_mm_mullo_epi16(s, _mm_unpackhi_epi8(b, z)))), lim);
        __m128i lo = over16(_mm_unpacklo_epi8(x, z), slo), hi = over16(_mm_unpackhi_epi8(x, z), shi);
        _mm_storeu_si128((__m128i *)(void *)(d + i), _mm_packus_epi16(lo, hi));
    }
    if (i < n) k_blend_mask2_c(d + i, mf + i, ms + i, n - i, fp, sp);
}

static void k_blend_src_sse2(uint32_t *d, const uint32_t *src, const uint8_t *m, int n) {
    __m128i z = _mm_setzero_si128();
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        __m128i x = _mm_loadu_si128((const __m128i *)(const void *)(d + i));
        __m128i sv = _mm_loadu_si128((const __m128i *)(const void *)(src + i));
        __m128i slo = _mm_unpacklo_epi8(sv, z), shi = _mm_unpackhi_epi8(sv, z);
        if (m) {
            __m128i mm = expand_mask4(m + i);
            slo = div255_16(_mm_mullo_epi16(slo, _mm_unpacklo_epi8(mm, z)));
            shi = div255_16(_mm_mullo_epi16(shi, _mm_unpackhi_epi8(mm, z)));
        }
        _mm_storeu_si128((__m128i *)(void *)(d + i),
                         _mm_packus_epi16(over16(_mm_unpacklo_epi8(x, z), slo), over16(_mm_unpackhi_epi8(x, z), shi)));
    }
    if (i < n) k_blend_src_c(d + i, src + i, m ? m + i : NULL, n - i);
}

static void k_rrect_row_sse2(uint8_t *fill, uint8_t *stroke, int x0, int n, float py, const aui_rrect_params *p) {
    int top = py < p->cy, i = 0;
    const __m128 sign = _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF));
    const __m128 cx = _mm_set1_ps(p->cx), hw = _mm_set1_ps(p->hw), zero = _mm_setzero_ps(), one = _mm_set1_ps(1.0f);
    const __m128 half = _mm_set1_ps(0.5f), k255 = _mm_set1_ps(255.0f), sw = _mm_set1_ps(p->sw);
    const __m128 rl = _mm_set1_ps(top ? p->r[0] : p->r[3]), rr = _mm_set1_ps(top ? p->r[1] : p->r[2]);
    const __m128 qy0 = _mm_set1_ps(aui_absf(py - p->cy) - p->hh);
    const __m128i step = _mm_set_epi32(3, 2, 1, 0);
    for (; i + 4 <= n; i += 4) {
        __m128 px = _mm_add_ps(_mm_cvtepi32_ps(_mm_add_epi32(_mm_set1_epi32(x0 + i), step)), half);
        __m128 qx = _mm_sub_ps(_mm_and_ps(_mm_sub_ps(px, cx), sign), hw);
        __m128 lt = _mm_cmplt_ps(px, cx);
        __m128 r = _mm_or_ps(_mm_and_ps(lt, rl), _mm_andnot_ps(lt, rr));
        __m128 qy, mx, my, d, outer, o8i;
        __m128i o8, f8;
        qx = _mm_add_ps(qx, r);
        qy = _mm_add_ps(qy0, r);
        mx = _mm_max_ps(qx, zero);
        my = _mm_max_ps(qy, zero);
        d = _mm_sub_ps(_mm_add_ps(_mm_sqrt_ps(_mm_add_ps(_mm_mul_ps(mx, mx), _mm_mul_ps(my, my))),
                                  _mm_min_ps(_mm_max_ps(qx, qy), zero)), r);
        outer = _mm_min_ps(_mm_max_ps(_mm_sub_ps(half, d), zero), one);
        o8i = _mm_add_ps(_mm_mul_ps(outer, k255), half);
        o8 = _mm_cvttps_epi32(o8i);
        if (p->sw > 0.0f) {
            __m128 inner = _mm_min_ps(_mm_max_ps(_mm_sub_ps(_mm_sub_ps(half, d), sw), zero), one);
            __m128i s8;
            uint32_t fw, sw4;
            f8 = _mm_cvttps_epi32(_mm_add_ps(_mm_mul_ps(inner, k255), half));
            s8 = _mm_sub_epi32(o8, f8);
            f8 = _mm_packus_epi16(_mm_packs_epi32(f8, f8), f8);
            s8 = _mm_packus_epi16(_mm_packs_epi32(s8, s8), s8);
            fw = (uint32_t)_mm_cvtsi128_si32(f8);
            sw4 = (uint32_t)_mm_cvtsi128_si32(s8);
            memcpy(fill + i, &fw, 4);
            memcpy(stroke + i, &sw4, 4);
        } else {
            uint32_t fw;
            f8 = _mm_packus_epi16(_mm_packs_epi32(o8, o8), o8);
            fw = (uint32_t)_mm_cvtsi128_si32(f8);
            memcpy(fill + i, &fw, 4);
        }
    }
    if (i < n) k_rrect_row_c(fill + i, stroke ? stroke + i : NULL, x0 + i, n - i, py, p);
}

static inline __m128i premul16(__m128i x) { /* two pixels in 16-bit lanes, alpha kept */
    const __m128i amask = _mm_set_epi16(-1, 0, 0, 0, -1, 0, 0, 0);
    __m128i m = div255_16(_mm_mullo_epi16(x, alpha_bcast16(x)));
    return _mm_or_si128(_mm_and_si128(amask, x), _mm_andnot_si128(amask, m));
}

static void k_bilinear_row_sse2(uint32_t *out, const uint8_t *img, int stride, int iw, int ih, int64_t u, int64_t du,
                                int64_t v, int n, int swap) {
    int64_t vv = v - 32768;
    int iy = (int)(vv >> 16), fy = (int)((vv >> 9) & 127);
    const uint32_t *r0 = (const uint32_t *)(const void *)(img + (size_t)clampi(iy, 0, ih - 1) * (size_t)stride);
    const uint32_t *r1 = (const uint32_t *)(const void *)(img + (size_t)clampi(iy + 1, 0, ih - 1) * (size_t)stride);
    __m128i z = _mm_setzero_si128();
    __m128i wy = _mm_set_epi16((short)fy, (short)(128 - fy), (short)fy, (short)(128 - fy), (short)fy, (short)(128 - fy),
                               (short)fy, (short)(128 - fy));
    __m128i rnd = _mm_set1_epi32(8192);
    int i;
    for (i = 0; i < n; i++) {
        int64_t uu = u + du * i - 32768;
        int ix = (int)(uu >> 16), fx = (int)((uu >> 9) & 127);
        int xa = clampi(ix, 0, iw - 1), xb = clampi(ix + 1, 0, iw - 1);
        __m128i top = _mm_unpacklo_epi8(_mm_set_epi32(0, 0, (int)r0[xb], (int)r0[xa]), z); /* p00 | p01 */
        __m128i bot = _mm_unpacklo_epi8(_mm_set_epi32(0, 0, (int)r1[xb], (int)r1[xa]), z); /* p10 | p11 */
        __m128i wx = _mm_set_epi16((short)fx, (short)fx, (short)fx, (short)fx, (short)(128 - fx), (short)(128 - fx),
                                   (short)(128 - fx), (short)(128 - fx));
        __m128i t, b, r;
        top = _mm_mullo_epi16(premul16(top), wx);
        bot = _mm_mullo_epi16(premul16(bot), wx);
        t = _mm_add_epi16(top, _mm_srli_si128(top, 8)); /* low 4 lanes: p00*(128-fx) + p01*fx */
        b = _mm_add_epi16(bot, _mm_srli_si128(bot, 8));
        r = _mm_madd_epi16(_mm_unpacklo_epi16(t, b), wy);
        r = _mm_srai_epi32(_mm_add_epi32(r, rnd), 14);
        r = _mm_packus_epi16(_mm_packs_epi32(r, r), r);
        out[i] = (uint32_t)_mm_cvtsi128_si32(r);
        if (swap) out[i] = swap_rb(out[i]);
    }
}

static const aui_kernels K_SSE2 = {k_fill_sse2, k_blend_sse2, k_blend_mask_sse2, k_blend_mask2_sse2,
                                   k_blend_src_sse2, k_rrect_row_sse2, k_bilinear_row_sse2};
#endif /* SSE2 */

/* ------------------------------------------------------------------ AVX2 (run-time dispatch) */

#if defined(AUI_HAVE_AVX2)
#define AVX2_FN __attribute__((target("avx2")))

AVX2_FN static inline __m256i div255_16x(__m256i x) {
    x = _mm256_add_epi16(x, _mm256_set1_epi16(128));
    return _mm256_srli_epi16(_mm256_add_epi16(x, _mm256_srli_epi16(x, 8)), 8);
}

AVX2_FN static inline __m256i over16x(__m256i d, __m256i s) {
    __m256i ia = _mm256_sub_epi16(_mm256_set1_epi16(255), _mm256_shufflehi_epi16(_mm256_shufflelo_epi16(s, 0xFF), 0xFF));
    __m256i r = _mm256_add_epi16(s, div255_16x(_mm256_mullo_epi16(d, ia)));
    return _mm256_min_epi16(r, _mm256_set1_epi16(255));
}

AVX2_FN static inline __m256i expand_mask8(const uint8_t *m) { /* 8 bytes -> 32, per 128-bit lane order */
    __m128i v = _mm_loadl_epi64((const __m128i *)(const void *)m);
    __m128i lo = _mm_shuffle_epi8(v, _mm_set_epi8(3, 3, 3, 3, 2, 2, 2, 2, 1, 1, 1, 1, 0, 0, 0, 0));
    __m128i hi = _mm_shuffle_epi8(v, _mm_set_epi8(7, 7, 7, 7, 6, 6, 6, 6, 5, 5, 5, 5, 4, 4, 4, 4));
    return _mm256_inserti128_si256(_mm256_castsi128_si256(lo), hi, 1);
}

AVX2_FN static void k_fill_avx2(uint32_t *d, int n, uint32_t c) {
    __m256i v = _mm256_set1_epi32((int)c);
    int i = 0;
    for (; i + 8 <= n; i += 8) _mm256_storeu_si256((__m256i *)(void *)(d + i), v);
    for (; i < n; i++) d[i] = c;
}

AVX2_FN static void k_blend_avx2(uint32_t *d, int n, uint32_t cp) {
    __m256i z = _mm256_setzero_si256(), s = _mm256_unpacklo_epi8(_mm256_set1_epi32((int)cp), z);
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        __m256i x = _mm256_loadu_si256((const __m256i *)(const void *)(d + i));
        __m256i lo = over16x(_mm256_unpacklo_epi8(x, z), s), hi = over16x(_mm256_unpackhi_epi8(x, z), s);
        _mm256_storeu_si256((__m256i *)(void *)(d + i), _mm256_packus_epi16(lo, hi));
    }
    for (; i < n; i++) d[i] = over_c(d[i], cp);
}

AVX2_FN static void k_blend_mask_avx2(uint32_t *d, const uint8_t *m, int n, uint32_t cp) {
    __m256i z = _mm256_setzero_si256(), c = _mm256_unpacklo_epi8(_mm256_set1_epi32((int)cp), z);
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t mw;
        __m256i mm, x, lo, hi;
        memcpy(&mw, m + i, 8);
        if (!mw) continue;
        mm = expand_mask8(m + i);
        x = _mm256_loadu_si256((const __m256i *)(const void *)(d + i));
        lo = over16x(_mm256_unpacklo_epi8(x, z), div255_16x(_mm256_mullo_epi16(c, _mm256_unpacklo_epi8(mm, z))));
        hi = over16x(_mm256_unpackhi_epi8(x, z), div255_16x(_mm256_mullo_epi16(c, _mm256_unpackhi_epi8(mm, z))));
        _mm256_storeu_si256((__m256i *)(void *)(d + i), _mm256_packus_epi16(lo, hi));
    }
    for (; i < n; i++)
        if (m[i]) d[i] = over_c(d[i], m[i] == 255 ? cp : scale_c(cp, m[i]));
}

AVX2_FN static void k_blend_mask2_avx2(uint32_t *d, const uint8_t *mf, const uint8_t *ms, int n, uint32_t fp, uint32_t sp) {
    __m256i z = _mm256_setzero_si256(), f = _mm256_unpacklo_epi8(_mm256_set1_epi32((int)fp), z);
    __m256i s = _mm256_unpacklo_epi8(_mm256_set1_epi32((int)sp), z), lim = _mm256_set1_epi16(255);
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        __m256i a = expand_mask8(mf + i), b = expand_mask8(ms + i);
        __m256i x = _mm256_loadu_si256((const __m256i *)(const void *)(d + i));
        __m256i slo = _mm256_min_epi16(_mm256_add_epi16(div255_16x(_mm256_mullo_epi16(f, _mm256_unpacklo_epi8(a, z))),
                                                        div255_16x(_mm256_mullo_epi16(s, _mm256_unpacklo_epi8(b, z)))), lim);
        __m256i shi = _mm256_min_epi16(_mm256_add_epi16(div255_16x(_mm256_mullo_epi16(f, _mm256_unpackhi_epi8(a, z))),
                                                        div255_16x(_mm256_mullo_epi16(s, _mm256_unpackhi_epi8(b, z)))), lim);
        __m256i lo = over16x(_mm256_unpacklo_epi8(x, z), slo), hi = over16x(_mm256_unpackhi_epi8(x, z), shi);
        _mm256_storeu_si256((__m256i *)(void *)(d + i), _mm256_packus_epi16(lo, hi));
    }
    if (i < n) k_blend_mask2_c(d + i, mf + i, ms + i, n - i, fp, sp);
}

AVX2_FN static void k_blend_src_avx2(uint32_t *d, const uint32_t *src, const uint8_t *m, int n) {
    __m256i z = _mm256_setzero_si256();
    int i = 0;
    for (; i + 8 <= n; i += 8) {
        __m256i x = _mm256_loadu_si256((const __m256i *)(const void *)(d + i));
        __m256i sv = _mm256_loadu_si256((const __m256i *)(const void *)(src + i));
        __m256i slo = _mm256_unpacklo_epi8(sv, z), shi = _mm256_unpackhi_epi8(sv, z);
        if (m) {
            __m256i mm = expand_mask8(m + i);
            slo = div255_16x(_mm256_mullo_epi16(slo, _mm256_unpacklo_epi8(mm, z)));
            shi = div255_16x(_mm256_mullo_epi16(shi, _mm256_unpackhi_epi8(mm, z)));
        }
        _mm256_storeu_si256((__m256i *)(void *)(d + i),
                            _mm256_packus_epi16(over16x(_mm256_unpacklo_epi8(x, z), slo), over16x(_mm256_unpackhi_epi8(x, z), shi)));
    }
    if (i < n) k_blend_src_c(d + i, src + i, m ? m + i : NULL, n - i);
}

AVX2_FN static void k_rrect_row_avx2(uint8_t *fill, uint8_t *stroke, int x0, int n, float py, const aui_rrect_params *p) {
    int top = py < p->cy, i = 0;
    const __m256 sign = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
    const __m256 cx = _mm256_set1_ps(p->cx), hw = _mm256_set1_ps(p->hw), zero = _mm256_setzero_ps();
    const __m256 one = _mm256_set1_ps(1.0f), half = _mm256_set1_ps(0.5f), k255 = _mm256_set1_ps(255.0f);
    const __m256 sw = _mm256_set1_ps(p->sw);
    const __m256 rl = _mm256_set1_ps(top ? p->r[0] : p->r[3]), rr = _mm256_set1_ps(top ? p->r[1] : p->r[2]);
    const __m256 qy0 = _mm256_set1_ps(aui_absf(py - p->cy) - p->hh);
    const __m256i step = _mm256_set_epi32(7, 6, 5, 4, 3, 2, 1, 0);
    for (; i + 8 <= n; i += 8) {
        __m256 px = _mm256_add_ps(_mm256_cvtepi32_ps(_mm256_add_epi32(_mm256_set1_epi32(x0 + i), step)), half);
        __m256 qx = _mm256_sub_ps(_mm256_and_ps(_mm256_sub_ps(px, cx), sign), hw);
        __m256 lt = _mm256_cmp_ps(px, cx, _CMP_LT_OQ);
        __m256 r = _mm256_or_ps(_mm256_and_ps(lt, rl), _mm256_andnot_ps(lt, rr));
        __m256 qy, mx, my, d, outer;
        __m256i o8, f8;
        qx = _mm256_add_ps(qx, r);
        qy = _mm256_add_ps(qy0, r);
        mx = _mm256_max_ps(qx, zero);
        my = _mm256_max_ps(qy, zero);
        d = _mm256_sub_ps(_mm256_add_ps(_mm256_sqrt_ps(_mm256_add_ps(_mm256_mul_ps(mx, mx), _mm256_mul_ps(my, my))),
                                        _mm256_min_ps(_mm256_max_ps(qx, qy), zero)), r);
        outer = _mm256_min_ps(_mm256_max_ps(_mm256_sub_ps(half, d), zero), one);
        o8 = _mm256_cvttps_epi32(_mm256_add_ps(_mm256_mul_ps(outer, k255), half));
        if (p->sw > 0.0f) {
            __m256 inner = _mm256_min_ps(_mm256_max_ps(_mm256_sub_ps(_mm256_sub_ps(half, d), sw), zero), one);
            __m256i s8;
            f8 = _mm256_cvttps_epi32(_mm256_add_ps(_mm256_mul_ps(inner, k255), half));
            s8 = _mm256_sub_epi32(o8, f8);
            /* 8 x int32 -> 8 bytes: pack within lanes, then gather the lanes' low dwords */
            f8 = _mm256_packus_epi16(_mm256_packs_epi32(f8, f8), f8);
            s8 = _mm256_packus_epi16(_mm256_packs_epi32(s8, s8), s8);
            _mm_storel_epi64((__m128i *)(void *)(fill + i), _mm_unpacklo_epi32(_mm256_castsi256_si128(f8),
                                                                                 _mm256_extracti128_si256(f8, 1)));
            _mm_storel_epi64((__m128i *)(void *)(stroke + i), _mm_unpacklo_epi32(_mm256_castsi256_si128(s8),
                                                                                   _mm256_extracti128_si256(s8, 1)));
        } else {
            /* each 128-bit lane packs its four values into its low dword */
            f8 = _mm256_packus_epi16(_mm256_packs_epi32(o8, o8), o8);
            _mm_storel_epi64((__m128i *)(void *)(fill + i), _mm_unpacklo_epi32(_mm256_castsi256_si128(f8),
                                                                                 _mm256_extracti128_si256(f8, 1)));
        }
    }
    if (i < n) k_rrect_row_c(fill + i, stroke ? stroke + i : NULL, x0 + i, n - i, py, p);
}

static const aui_kernels K_AVX2 = {k_fill_avx2, k_blend_avx2, k_blend_mask_avx2, k_blend_mask2_avx2,
                                   k_blend_src_avx2, k_rrect_row_avx2, k_bilinear_row_sse2};

static int cpu_has_avx2(void) {
    unsigned a, b, c, d, lo, hi;
    if (!__get_cpuid(1, &a, &b, &c, &d)) return 0;
    if (!(c & (1u << 27)) || !(c & (1u << 28))) return 0; /* OSXSAVE, AVX */
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    (void)hi;
    if ((lo & 6u) != 6u) return 0; /* the OS saves XMM and YMM state */
    if (__get_cpuid_max(0, NULL) < 7) return 0;
    __cpuid_count(7, 0, a, b, c, d);
    return (b & (1u << 5)) != 0;
}
#endif /* AVX2 */

/* ------------------------------------------------------------------ NEON */

#if defined(AUI_HAVE_NEON)

static inline uint16x8_t div255_n(uint16x8_t x) {
    x = vaddq_u16(x, vdupq_n_u16(128));
    return vshrq_n_u16(vaddq_u16(x, vshrq_n_u16(x, 8)), 8);
}

static inline uint16x8_t abcast_n(uint16x8_t x) { /* alpha (lane 3 and 7) to its pixel's lanes */
    static const uint8_t idx[16] = {6, 7, 6, 7, 6, 7, 6, 7, 14, 15, 14, 15, 14, 15, 14, 15};
    return vreinterpretq_u16_u8(vqtbl1q_u8(vreinterpretq_u8_u16(x), vld1q_u8(idx)));
}

static inline uint16x8_t over_n(uint16x8_t d, uint16x8_t s) {
    uint16x8_t ia = vsubq_u16(vdupq_n_u16(255), abcast_n(s));
    return vminq_u16(vaddq_u16(s, div255_n(vmulq_u16(d, ia))), vdupq_n_u16(255));
}

static inline uint8x16_t expand_mask4_n(const uint8_t *m) {
    static const uint8_t idx[16] = {0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3};
    uint32_t w;
    memcpy(&w, m, 4);
    return vqtbl1q_u8(vreinterpretq_u8_u32(vdupq_n_u32(w)), vld1q_u8(idx));
}

static void k_fill_neon(uint32_t *d, int n, uint32_t c) {
    uint32x4_t v = vdupq_n_u32(c);
    int i = 0;
    for (; i + 4 <= n; i += 4) vst1q_u32(d + i, v);
    for (; i < n; i++) d[i] = c;
}

static void k_blend_neon(uint32_t *d, int n, uint32_t cp) {
    uint16x8_t s = vmovl_u8(vreinterpret_u8_u32(vdup_n_u32(cp)));
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        uint8x16_t x = vld1q_u8((const uint8_t *)(d + i));
        uint16x8_t lo = over_n(vmovl_u8(vget_low_u8(x)), s), hi = over_n(vmovl_u8(vget_high_u8(x)), s);
        vst1q_u8((uint8_t *)(d + i), vcombine_u8(vqmovn_u16(lo), vqmovn_u16(hi)));
    }
    for (; i < n; i++) d[i] = over_c(d[i], cp);
}

static void k_blend_mask_neon(uint32_t *d, const uint8_t *m, int n, uint32_t cp) {
    uint8x8_t c8 = vreinterpret_u8_u32(vdup_n_u32(cp));
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        uint32_t mw;
        uint8x16_t mm, x;
        uint16x8_t lo, hi;
        memcpy(&mw, m + i, 4);
        if (!mw) continue;
        mm = expand_mask4_n(m + i);
        x = vld1q_u8((const uint8_t *)(d + i));
        lo = over_n(vmovl_u8(vget_low_u8(x)), div255_n(vmull_u8(c8, vget_low_u8(mm))));
        hi = over_n(vmovl_u8(vget_high_u8(x)), div255_n(vmull_u8(c8, vget_high_u8(mm))));
        vst1q_u8((uint8_t *)(d + i), vcombine_u8(vqmovn_u16(lo), vqmovn_u16(hi)));
    }
    for (; i < n; i++)
        if (m[i]) d[i] = over_c(d[i], m[i] == 255 ? cp : scale_c(cp, m[i]));
}

static void k_blend_mask2_neon(uint32_t *d, const uint8_t *mf, const uint8_t *ms, int n, uint32_t fp, uint32_t sp) {
    uint8x8_t f8 = vreinterpret_u8_u32(vdup_n_u32(fp)), s8 = vreinterpret_u8_u32(vdup_n_u32(sp));
    uint16x8_t lim = vdupq_n_u16(255);
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        uint8x16_t a = expand_mask4_n(mf + i), b = expand_mask4_n(ms + i);
        uint8x16_t x = vld1q_u8((const uint8_t *)(d + i));
        uint16x8_t slo = vminq_u16(vaddq_u16(div255_n(vmull_u8(f8, vget_low_u8(a))), div255_n(vmull_u8(s8, vget_low_u8(b)))), lim);
        uint16x8_t shi = vminq_u16(vaddq_u16(div255_n(vmull_u8(f8, vget_high_u8(a))), div255_n(vmull_u8(s8, vget_high_u8(b)))), lim);
        uint16x8_t lo = over_n(vmovl_u8(vget_low_u8(x)), slo), hi = over_n(vmovl_u8(vget_high_u8(x)), shi);
        vst1q_u8((uint8_t *)(d + i), vcombine_u8(vqmovn_u16(lo), vqmovn_u16(hi)));
    }
    if (i < n) k_blend_mask2_c(d + i, mf + i, ms + i, n - i, fp, sp);
}

static void k_blend_src_neon(uint32_t *d, const uint32_t *src, const uint8_t *m, int n) {
    int i = 0;
    for (; i + 4 <= n; i += 4) {
        uint8x16_t x = vld1q_u8((const uint8_t *)(d + i)), sv = vld1q_u8((const uint8_t *)(src + i));
        uint16x8_t slo, shi;
        if (m) {
            uint8x16_t mm = expand_mask4_n(m + i);
            slo = div255_n(vmull_u8(vget_low_u8(sv), vget_low_u8(mm)));
            shi = div255_n(vmull_u8(vget_high_u8(sv), vget_high_u8(mm)));
        } else {
            slo = vmovl_u8(vget_low_u8(sv));
            shi = vmovl_u8(vget_high_u8(sv));
        }
        vst1q_u8((uint8_t *)(d + i), vcombine_u8(vqmovn_u16(over_n(vmovl_u8(vget_low_u8(x)), slo)),
                                                 vqmovn_u16(over_n(vmovl_u8(vget_high_u8(x)), shi))));
    }
    if (i < n) k_blend_src_c(d + i, src + i, m ? m + i : NULL, n - i);
}

static void k_rrect_row_neon(uint8_t *fill, uint8_t *stroke, int x0, int n, float py, const aui_rrect_params *p) {
    int top = py < p->cy, i = 0;
    const float32x4_t cx = vdupq_n_f32(p->cx), hw = vdupq_n_f32(p->hw), zero = vdupq_n_f32(0.0f), one = vdupq_n_f32(1.0f);
    const float32x4_t half = vdupq_n_f32(0.5f), k255 = vdupq_n_f32(255.0f), sw = vdupq_n_f32(p->sw);
    const float32x4_t rl = vdupq_n_f32(top ? p->r[0] : p->r[3]), rr = vdupq_n_f32(top ? p->r[1] : p->r[2]);
    const float32x4_t qy0 = vdupq_n_f32(aui_absf(py - p->cy) - p->hh);
    static const int32_t stepv[4] = {0, 1, 2, 3};
    const int32x4_t step = vld1q_s32(stepv);
    for (; i + 4 <= n; i += 4) {
        float32x4_t px = vaddq_f32(vcvtq_f32_s32(vaddq_s32(vdupq_n_s32(x0 + i), step)), half);
        float32x4_t qx = vsubq_f32(vabsq_f32(vsubq_f32(px, cx)), hw);
        uint32x4_t lt = vcltq_f32(px, cx);
        float32x4_t r = vbslq_f32(lt, rl, rr);
        float32x4_t qy, mx, my, d, outer;
        int32x4_t o8, f8;
        uint8_t tmp[8];
        qx = vaddq_f32(qx, r);
        qy = vaddq_f32(qy0, r);
        mx = vmaxq_f32(qx, zero);
        my = vmaxq_f32(qy, zero);
        d = vsubq_f32(vaddq_f32(vsqrtq_f32(vaddq_f32(vmulq_f32(mx, mx), vmulq_f32(my, my))), vminq_f32(vmaxq_f32(qx, qy), zero)), r);
        outer = vminq_f32(vmaxq_f32(vsubq_f32(half, d), zero), one);
        o8 = vcvtq_s32_f32(vaddq_f32(vmulq_f32(outer, k255), half));
        if (p->sw > 0.0f) {
            float32x4_t inner = vminq_f32(vmaxq_f32(vsubq_f32(vsubq_f32(half, d), sw), zero), one);
            int32x4_t s8;
            f8 = vcvtq_s32_f32(vaddq_f32(vmulq_f32(inner, k255), half));
            s8 = vsubq_s32(o8, f8);
            vst1_u8(tmp, vqmovun_s16(vcombine_s16(vqmovn_s32(f8), vqmovn_s32(s8))));
            memcpy(fill + i, tmp, 4);
            memcpy(stroke + i, tmp + 4, 4);
        } else {
            vst1_u8(tmp, vqmovun_s16(vcombine_s16(vqmovn_s32(o8), vqmovn_s32(o8))));
            memcpy(fill + i, tmp, 4);
        }
    }
    if (i < n) k_rrect_row_c(fill + i, stroke ? stroke + i : NULL, x0 + i, n - i, py, p);
}

static inline uint16x8_t premul_n(uint16x8_t x) {
    static const uint16_t am[8] = {0, 0, 0, 0xFFFF, 0, 0, 0, 0xFFFF};
    uint16x8_t m = div255_n(vmulq_u16(x, abcast_n(x)));
    return vbslq_u16(vld1q_u16(am), x, m);
}

static void k_bilinear_row_neon(uint32_t *out, const uint8_t *img, int stride, int iw, int ih, int64_t u, int64_t du,
                                int64_t v, int n, int swap) {
    int64_t vv = v - 32768;
    int iy = (int)(vv >> 16), fy = (int)((vv >> 9) & 127);
    const uint32_t *r0 = (const uint32_t *)(const void *)(img + (size_t)clampi(iy, 0, ih - 1) * (size_t)stride);
    const uint32_t *r1 = (const uint32_t *)(const void *)(img + (size_t)clampi(iy + 1, 0, ih - 1) * (size_t)stride);
    int i;
    for (i = 0; i < n; i++) {
        int64_t uu = u + du * i - 32768;
        int ix = (int)(uu >> 16), fx = (int)((uu >> 9) & 127);
        int xa = clampi(ix, 0, iw - 1), xb = clampi(ix + 1, 0, iw - 1);
        uint32_t tp[2], bt[2];
        uint16x8_t top, bot, wx;
        uint16x4_t t, b;
        uint32x4_t r;
        static const uint16_t sel[8] = {0, 0, 0, 0, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF};
        tp[0] = r0[xa]; tp[1] = r0[xb];
        bt[0] = r1[xa]; bt[1] = r1[xb];
        top = premul_n(vmovl_u8(vld1_u8((const uint8_t *)tp)));
        bot = premul_n(vmovl_u8(vld1_u8((const uint8_t *)bt)));
        wx = vbslq_u16(vld1q_u16(sel), vdupq_n_u16((uint16_t)fx), vdupq_n_u16((uint16_t)(128 - fx)));
        top = vmulq_u16(top, wx);
        bot = vmulq_u16(bot, wx);
        t = vadd_u16(vget_low_u16(top), vget_high_u16(top));
        b = vadd_u16(vget_low_u16(bot), vget_high_u16(bot));
        r = vmlal_n_u16(vmull_n_u16(t, (uint16_t)(128 - fy)), b, (uint16_t)fy);
        r = vshrq_n_u32(vaddq_u32(r, vdupq_n_u32(8192)), 14);
        {
            uint16x4_t r16 = vmovn_u32(r);
            uint8x8_t r8 = vqmovn_u16(vcombine_u16(r16, r16));
            out[i] = vget_lane_u32(vreinterpret_u32_u8(r8), 0);
        }
        if (swap) out[i] = swap_rb(out[i]);
    }
}

static const aui_kernels K_NEON = {k_fill_neon, k_blend_neon, k_blend_mask_neon, k_blend_mask2_neon,
                                   k_blend_src_neon, k_rrect_row_neon, k_bilinear_row_neon};
#endif /* NEON */

/* ------------------------------------------------------------------ dispatch */

static int g_best = -1, g_level = -1;
static const aui_kernels *g_k = &K_SCALAR;

const aui_kernels *aui_kernels_for(int level) {
    switch (level) {
    case AUI_SIMD_SCALAR: return &K_SCALAR;
#if defined(AUI_HAVE_SSE2)
    case AUI_SIMD_SSE2: return &K_SSE2;
#endif
#if defined(AUI_HAVE_AVX2)
    case AUI_SIMD_AVX2: return cpu_has_avx2() ? &K_AVX2 : NULL;
#endif
#if defined(AUI_HAVE_NEON)
    case AUI_SIMD_NEON: return &K_NEON;
#endif
    default: return NULL;
    }
}

int aui_simd_best(void) {
    if (g_best < 0) {
        g_best = AUI_SIMD_SCALAR;
#if defined(AUI_HAVE_SSE2)
        g_best = AUI_SIMD_SSE2;
#endif
#if defined(AUI_HAVE_AVX2)
        if (cpu_has_avx2()) g_best = AUI_SIMD_AVX2;
#endif
#if defined(AUI_HAVE_NEON)
        g_best = AUI_SIMD_NEON;
#endif
    }
    return g_best;
}

int aui_simd_set(int level) {
    int best = aui_simd_best();
    const aui_kernels *k = level >= 0 && level <= best ? aui_kernels_for(level) : NULL;
    if (!k) {
        level = best;
        k = aui_kernels_for(level);
    }
    if (!k) {
        level = AUI_SIMD_SCALAR;
        k = &K_SCALAR;
    }
    g_level = level;
    g_k = k;
    return level;
}

/* AUI_SIMD=scalar|sse2|avx2|neon in the environment caps the level (tests, comparisons) */
int aui_simd_level(void) {
    if (g_level < 0) {
        const char *e = getenv("AUI_SIMD");
        int want = aui_simd_best(), i;
        for (i = 0; e && i < 4; i++)
            if (!strcmp(e, i == 0 ? "scalar" : i == 1 ? "sse2" : i == 2 ? "avx2" : "neon")) want = i;
        aui_simd_set(want);
    }
    return g_level;
}

const char *aui_simd_name(int level) {
    static const char *names[] = {"scalar", "SSE2", "AVX2", "NEON"};
    return level >= 0 && level <= 3 ? names[level] : "?";
}

/* ------------------------------------------------------------------ primitives */

typedef struct rctx {
    const aui_target *t;
    const aui_kernels *k;
    aui_irect clip;     /* raster clip: command clip and the requested region */
    aui_irect cclip;    /* the command clip alone (deterministic geometry) */
    aui_scratch *s;
} rctx;

static inline uint32_t *row_ptr(const aui_target *t, int x, int y) {
    return (uint32_t *)(void *)(t->pixels + (size_t)y * (size_t)t->stride) + x;
}

static aui_irect isect(aui_irect a, aui_irect b) {
    int x0 = AUI_MAX(a.x, b.x), y0 = AUI_MAX(a.y, b.y);
    int x1 = AUI_MIN(a.x + a.w, b.x + b.w), y1 = AUI_MIN(a.y + a.h, b.y + b.h);
    aui_irect r;
    r.x = x0;
    r.y = y0;
    r.w = x1 > x0 ? x1 - x0 : 0;
    r.h = y1 > y0 ? y1 - y0 : 0;
    return r;
}

static void draw_rect(rctx *c, const aui_cmd_rect *cr) {
    const aui_target *t = c->t;
    aui_rrect_params p;
    float lim;
    int x0, y0, x1, y1, y, k;
    int has_fill = (cr->fill & 0xFF) != 0, has_stroke = (cr->stroke & 0xFF) != 0 && cr->stroke_w > 0.0f;
    uint32_t fp, sp, fopaque;
    if (!(cr->w > 0.0f && cr->h > 0.0f) || (!has_fill && !has_stroke)) return;
    x0 = AUI_MAX(aui_ifloor(cr->x), c->clip.x);
    y0 = AUI_MAX(aui_ifloor(cr->y), c->clip.y);
    x1 = AUI_MIN(aui_iceil(cr->x + cr->w), c->clip.x + c->clip.w);
    y1 = AUI_MIN(aui_iceil(cr->y + cr->h), c->clip.y + c->clip.h);
    if (x1 <= x0 || y1 <= y0) return;
    p.hw = cr->w * 0.5f;
    p.hh = cr->h * 0.5f;
    p.cx = cr->x + p.hw;
    p.cy = cr->y + p.hh;
    lim = AUI_MIN(p.hw, p.hh);
    for (k = 0; k < 4; k++) p.r[k] = AUI_CLAMP(cr->r[k], 0.0f, lim);
    p.sw = has_stroke ? AUI_MIN(cr->stroke_w, lim) : 0.0f;
    fp = has_fill ? aui_pack_premul(cr->fill, t->format) : 0;
    sp = has_stroke ? aui_pack_premul(cr->stroke, t->format) : 0;
    fopaque = (cr->fill & 0xFF) == 0xFF;
    if (scratch_need(c->s, 0, (size_t)(x1 - x0) + 16, 0)) return;
    for (y = y0; y < y1; y++) {
        float py = (float)y + 0.5f, ay = aui_absf(py - p.cy), margin = 1.0f + p.sw;
        float lb, rb;
        int ia, ib;
        uint32_t *row = row_ptr(t, 0, y);
        /* the interior span [ia, ib): pixels at least 1 + stroke width inside the outline,
         * whose coverage is exactly full fill and no stroke, what the SDF kernel gives them */
        ia = ib = x1;
        if (ay - p.hh <= -margin) {
            float rl = py < p.cy ? p.r[0] : p.r[3], rr = py < p.cy ? p.r[1] : p.r[2];
            float el = ay - (p.hh - rl), er = ay - (p.hh - rr);
            int ok = 1;
            lb = p.cx - p.hw + margin;
            rb = p.cx + p.hw - margin;
            if (el > 0.0f) { /* inside the corner's height: the circle limits the span */
                float rad = rl - margin;
                if (rad <= el) ok = 0;
                else lb = p.cx - p.hw + rl - aui_sqrtf(rad * rad - el * el);
            }
            if (er > 0.0f) {
                float rad = rr - margin;
                if (rad <= er) ok = 0;
                else rb = p.cx + p.hw - rr + aui_sqrtf(rad * rad - er * er);
            }
            if (ok) {
                ia = AUI_CLAMP(aui_iceil(lb - 0.5f), x0, x1);
                ib = AUI_CLAMP(aui_ifloor(rb - 0.5f) + 1, x0, x1);
                if (ib <= ia) ia = ib = x1;
            }
        }
        /* edge parts [x0, ia) and [ib, x1) through the SDF kernel */
        for (k = 0; k < 2; k++) {
            int s0 = k ? ib : x0, n = k ? x1 - ib : ia - x0;
            if (n <= 0) continue;
            c->k->rrect_row(c->s->m0, c->s->m1, s0, n, py, &p);
            if (has_stroke) c->k->blend_mask2(row + s0, c->s->m0, c->s->m1, n, fp, sp);
            else c->k->blend_mask(row + s0, c->s->m0, n, fp);
        }
        if (ib > ia && has_fill) {
            if (fopaque) c->k->fill(row + ia, ib - ia, fp);
            else c->k->blend(row + ia, ib - ia, fp);
        }
    }
}

static void draw_glyph(rctx *c, const aui_cmd_glyph *g, const aui_atlas_view *atlas) {
    aui_irect r, d;
    int y;
    uint32_t cp;
    if (!atlas || !atlas->a8 || !g->w || !g->h) return;
    if ((int)g->u + g->w > atlas->w || (int)g->v + g->h > atlas->h) return;
    d.x = g->x;
    d.y = g->y;
    d.w = g->w;
    d.h = g->h;
    r = isect(d, c->clip);
    if (!r.w || !r.h) return;
    cp = aui_pack_premul(g->color, c->t->format);
    for (y = r.y; y < r.y + r.h; y++) {
        const uint8_t *m = atlas->a8 + (size_t)(g->v + (y - g->y)) * (size_t)atlas->stride + g->u + (r.x - g->x);
        c->k->blend_mask(row_ptr(c->t, r.x, y), m, r.w, cp);
    }
}

static void draw_image(rctx *c, const aui_cmd_image *im) {
    const aui_target *t = c->t;
    aui_rrect_params p;
    int x0, y0, x1, y1, fx0, y, i, n, need_mask, swap = t->format == AUI_PIX_BGRA8;
    int64_t du, dv, u_first, v_first;
    uint32_t tint = 0;
    int has_tint = im->tint != 0xFFFFFFFFu;
    if (!im->pixels || im->img_w <= 0 || im->img_h <= 0 || im->stride < im->img_w * 4) return;
    if (!(im->w > 0.0f && im->h > 0.0f && im->sw > 0.0f && im->sh > 0.0f)) return;
    if ((im->tint & 0xFF) == 0) return;
    fx0 = aui_ifloor(im->x);
    x0 = AUI_MAX(fx0, c->clip.x);
    y0 = AUI_MAX(aui_ifloor(im->y), c->clip.y);
    x1 = AUI_MIN(aui_iceil(im->x + im->w), c->clip.x + c->clip.w);
    y1 = AUI_MIN(aui_iceil(im->y + im->h), c->clip.y + c->clip.h);
    if (x1 <= x0 || y1 <= y0) return;
    n = x1 - x0;
    if (scratch_need(c->s, 0, (size_t)n + 16, (size_t)n + 16)) return;
    p.hw = im->w * 0.5f;
    p.hh = im->h * 0.5f;
    p.cx = im->x + p.hw;
    p.cy = im->y + p.hh;
    p.r[0] = p.r[1] = p.r[2] = p.r[3] = AUI_CLAMP(im->radius, 0.0f, AUI_MIN(p.hw, p.hh));
    p.sw = 0.0f;
    need_mask = p.r[0] > 0.0f || im->x != (float)fx0 || im->y != aui_floorf(im->y) || im->w != aui_floorf(im->w) ||
                im->h != aui_floorf(im->h);
    if (has_tint) tint = aui_pack_premul(im->tint, t->format);
    /* source position of pixel centres, 16.16; pixel x maps to u_first + (x - fx0) * du */
    du = (int64_t)((double)im->sw / (double)im->w * 65536.0);
    dv = (int64_t)((double)im->sh / (double)im->h * 65536.0);
    u_first = (int64_t)(((double)im->sx + ((double)fx0 + 0.5 - (double)im->x) * ((double)im->sw / (double)im->w)) * 65536.0);
    v_first = (int64_t)(((double)im->sy + ((double)aui_ifloor(im->y) + 0.5 - (double)im->y) * ((double)im->sh / (double)im->h)) * 65536.0);
    for (y = y0; y < y1; y++) {
        uint32_t *src = c->s->px;
        int64_t v = v_first + dv * (y - aui_ifloor(im->y));
        int64_t u = u_first + du * (x0 - fx0);
        if (im->filter == AUI_FILTER_BILINEAR && !(im->flags & AUI_IMAGE_REPEAT)) {
            c->k->bilinear_row(src, im->pixels, im->stride, im->img_w, im->img_h, u, du, v, n, swap);
        } else {
            int sy = (int)(v >> 16);
            const uint32_t *srow;
            if (im->flags & AUI_IMAGE_REPEAT) sy = ((sy % im->img_h) + im->img_h) % im->img_h;
            else sy = clampi(sy, 0, im->img_h - 1);
            srow = (const uint32_t *)(const void *)(im->pixels + (size_t)sy * (size_t)im->stride);
            for (i = 0; i < n; i++) {
                int sx = (int)((u + du * i) >> 16);
                uint32_t px;
                if (im->flags & AUI_IMAGE_REPEAT) sx = ((sx % im->img_w) + im->img_w) % im->img_w;
                else sx = clampi(sx, 0, im->img_w - 1);
                px = premul_px(srow[sx]);
                src[i] = swap ? swap_rb(px) : px;
            }
        }
        if (has_tint)
            for (i = 0; i < n; i++) {
                uint32_t s = src[i], r = 0;
                int k;
                for (k = 0; k < 32; k += 8) r |= aui_div255(((s >> k) & 0xFF) * ((tint >> k) & 0xFF)) << k;
                src[i] = r;
            }
        if (need_mask) {
            c->k->rrect_row(c->s->m0, NULL, x0, n, (float)y + 0.5f, &p);
            c->k->blend_src(row_ptr(t, x0, y), src, c->s->m0, n);
        } else {
            c->k->blend_src(row_ptr(t, x0, y), src, NULL, n);
        }
    }
}

/* ---- paths */

static inline void seg_put(aui_seg *g, int *ns, aui_vec2 a, aui_vec2 b) {
    g[*ns].x0 = a.x;
    g[*ns].y0 = a.y;
    g[*ns].x1 = b.x;
    g[*ns].y1 = b.y;
    (*ns)++;
}

/* The stroke's segments first (closing ones for CLOSED paths, a dot for a lone point),
 * then the implicit closing segments a fill of an open path needs: the fill uses all of
 * them (every contour closed), the stroke the first *nstroke. */
static int path_segments(const aui_vec2 *pts, uint32_t n, int closed, aui_scratch *s, int *nstroke) {
    int ns = 0, pass;
    aui_seg *g = aui_grow(s->segs, &s->seg_cap, (size_t)n * 2 + 2, sizeof(aui_seg));
    if (!g) return -1;
    s->segs = g;
    *nstroke = 0;
    for (pass = 0; pass < 2; pass++) {
        uint32_t i, k, start = 0;
        for (i = 0; i <= n; i++) {
            uint32_t cnt;
            if (i < n && pts[i].x < AUI_PATH_MOVE) continue;
            cnt = i - start; /* subpath [start, i) */
            if (pass == 0) {
                if (cnt == 1) seg_put(g, &ns, pts[start], pts[start]);
                for (k = start; k + 1 < i; k++) seg_put(g, &ns, pts[k], pts[k + 1]);
                if (closed && cnt >= 2) seg_put(g, &ns, pts[i - 1], pts[start]);
            } else if (!closed && cnt >= 2) {
                seg_put(g, &ns, pts[i - 1], pts[start]);
            }
            start = i + 1;
        }
        if (pass == 0) *nstroke = ns;
    }
    return ns;
}

/* coverage of round-capped segments (capsules), max-combined: a stroke without seams */
static void stroke_rows(const aui_seg *g, int ns, float hw, int rx0, int ry0, int w, int h, uint8_t *mask, int mstride) {
    int i, y, x;
    float R = hw + 0.5f;
    for (i = 0; i < ns; i++) {
        float ax = g[i].x0, ay = g[i].y0, vx = g[i].x1 - ax, vy = g[i].y1 - ay;
        float l2 = vx * vx + vy * vy, inv = l2 > 0.0f ? 1.0f / l2 : 0.0f;
        int sy0 = aui_ifloor(AUI_MIN(ay, ay + vy) - R), sy1 = aui_iceil(AUI_MAX(ay, ay + vy) + R);
        if (sy0 < ry0) sy0 = ry0;
        if (sy1 > ry0 + h) sy1 = ry0 + h;
        for (y = sy0; y < sy1; y++) {
            float py = (float)y + 0.5f, xa, xb;
            int ix0, ix1;
            uint8_t *mrow = mask + (size_t)(y - ry0) * (size_t)mstride;
            if (vy == 0.0f) {
                xa = AUI_MIN(ax, ax + vx);
                xb = AUI_MAX(ax, ax + vx);
            } else {
                float ta = AUI_CLAMP((py - R - ay) / vy, 0.0f, 1.0f), tb = AUI_CLAMP((py + R - ay) / vy, 0.0f, 1.0f);
                xa = AUI_MIN(ax + vx * ta, ax + vx * tb);
                xb = AUI_MAX(ax + vx * ta, ax + vx * tb);
            }
            ix0 = AUI_MAX(aui_ifloor(xa - R), rx0);
            ix1 = AUI_MIN(aui_iceil(xb + R), rx0 + w);
            for (x = ix0; x < ix1; x++) {
                float px = (float)x + 0.5f, t = ((px - ax) * vx + (py - ay) * vy) * inv, dx, dy, cov;
                int c8;
                t = AUI_CLAMP(t, 0.0f, 1.0f);
                dx = px - (ax + vx * t);
                dy = py - (ay + vy * t);
                cov = clamp01(R - aui_sqrtf(dx * dx + dy * dy));
                c8 = (int)(cov * 255.0f + 0.5f);
                if (c8 > mrow[x - rx0]) mrow[x - rx0] = (uint8_t)c8;
            }
        }
    }
}

#define STRIP 64

static void draw_path(rctx *c, const aui_cmd_list *cl, const aui_cmd_path *cp) {
    const aui_vec2 *pts;
    float bx0 = 1e30f, by0 = 1e30f, bx1 = -1e30f, by1 = -1e30f, pad, hw = cp->width * 0.5f;
    uint32_t i;
    int ns, nstroke, rx0, rx1, ry0, ry1, ax0, aw, ys, fill = (cp->flags & AUI_PATH_FILL) != 0;
    int stroke = (cp->flags & AUI_PATH_STROKE) != 0 && cp->width > 0.0f;
    uint32_t col;
    if (!fill && !stroke) stroke = cp->width > 0.0f;
    if ((!fill && !stroke) || (cp->color & 0xFF) == 0) return;
    if ((uint64_t)cp->pts_off + cp->pts_len > cl->npts || cp->pts_len == 0) return;
    pts = cl->pts + cp->pts_off;
    for (i = 0; i < cp->pts_len; i++) {
        if (pts[i].x >= AUI_PATH_MOVE) continue;
        if (!(pts[i].x > -1e7f && pts[i].x < 1e7f && pts[i].y > -1e7f && pts[i].y < 1e7f)) return;
        bx0 = AUI_MIN(bx0, pts[i].x);
        by0 = AUI_MIN(by0, pts[i].y);
        bx1 = AUI_MAX(bx1, pts[i].x);
        by1 = AUI_MAX(by1, pts[i].y);
    }
    if (bx0 > bx1) return;
    pad = (stroke ? hw : 0.0f) + 1.0f;
    rx0 = AUI_MAX(aui_ifloor(bx0 - pad), c->clip.x);
    ry0 = AUI_MAX(aui_ifloor(by0 - pad), c->clip.y);
    rx1 = AUI_MIN(aui_iceil(bx1 + pad), c->clip.x + c->clip.w);
    ry1 = AUI_MIN(aui_iceil(by1 + pad), c->clip.y + c->clip.h);
    if (rx1 <= rx0 || ry1 <= ry0) return;
    /* fill coverage accumulates from a left edge fixed by the command and its clip */
    ax0 = fill ? AUI_MAX(aui_ifloor(bx0 - pad), c->cclip.x) : rx0;
    if (ax0 > rx0) ax0 = rx0;
    aw = rx1 - ax0;
    ns = path_segments(pts, cp->pts_len, (cp->flags & AUI_PATH_CLOSED) != 0, c->s, &nstroke);
    if (ns <= 0) return;
    if (scratch_need(c->s, fill ? (size_t)aw * STRIP : 0, (size_t)aw * STRIP, 0)) return;
    col = aui_pack_premul(cp->color, c->t->format);
    for (ys = ry0 - ((ry0 % STRIP) + STRIP) % STRIP; ys < ry1; ys += STRIP) {
        int s0 = AUI_MAX(ys, ry0), s1 = AUI_MIN(ys + STRIP, ry1), h = s1 - s0, y;
        uint8_t *mask = c->s->m0;
        if (h <= 0) continue;
        if (fill) aui_cover_fill(c->s->segs, ns, ax0, s0, aw, h, mask, aw, c->s->acc);
        else memset(mask, 0, (size_t)aw * (size_t)h);
        if (stroke) stroke_rows(c->s->segs, nstroke, hw, ax0, s0, aw, h, mask, aw);
        for (y = 0; y < h; y++)
            c->k->blend_mask(row_ptr(c->t, rx0, s0 + y), mask + (size_t)y * (size_t)aw + (rx0 - ax0), rx1 - rx0, col);
    }
}

/* ------------------------------------------------------------------ entry points */

void aui_raster_ex(const aui_target *t, const aui_cmd_list *cl, const aui_atlas_view *atlas, aui_irect clip,
                   const aui_irect *bboxes, aui_scratch *s) {
    aui_irect full, cmdclip;
    rctx c;
    uint32_t i;
    if (!t || !t->pixels || !cl || t->w <= 0 || t->h <= 0) return;
    full.x = full.y = 0;
    full.w = t->w;
    full.h = t->h;
    clip = isect(clip, full);
    if (!clip.w || !clip.h) return;
    aui_simd_level();
    c.t = t;
    c.k = g_k;
    c.s = s;
    cmdclip = full;
    c.cclip = cmdclip;
    c.clip = clip;
    for (i = 0; i < cl->count; i++) {
        const aui_cmd *cmd = &cl->cmds[i];
        if (cmd->type == AUI_CMD_CLIP) {
            cmdclip = isect(cmd->u.clip, full);
            c.cclip = cmdclip;
            c.clip = isect(cmdclip, clip);
            continue;
        }
        if (!c.clip.w || !c.clip.h) continue;
        if (bboxes) {
            aui_irect b = isect(bboxes[i], c.clip);
            if (!b.w || !b.h) continue;
        }
        switch (cmd->type) {
        case AUI_CMD_RECT: draw_rect(&c, &cmd->u.rect); break;
        case AUI_CMD_PATH: draw_path(&c, cl, &cmd->u.path); break;
        case AUI_CMD_GLYPH: draw_glyph(&c, &cmd->u.glyph, atlas); break;
        case AUI_CMD_IMAGE: draw_image(&c, &cmd->u.image); break;
        default: break;
        }
    }
}

void aui_raster(const aui_target *t, const aui_cmd_list *cl, const aui_atlas_view *atlas, aui_irect clip) {
    aui_scratch s;
    memset(&s, 0, sizeof s);
    aui_raster_ex(t, cl, atlas, clip, NULL, &s);
    aui_scratch_free(&s);
}
