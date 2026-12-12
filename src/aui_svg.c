/*
 * aui_svg.c - SVG path data ("d") parsed and flattened into PATH commands, and the built-in
 * icon set: 61 icons drawn on a 24 x 24 grid, kept as SVG path strings.
 *
 * Every command of SVG 1.1 / 2 paths: M L H V C S Q T A Z, absolute and relative, with the
 * compact forms real files use (implicit repetition, "10-5", ".5.5", "1e-3", arc flags
 * written as single digits: "a2 2 0 014 0"). Curves are flattened to less than 0.1 pixel:
 * cubic and quadratic Beziers by Wang's formula (at most 32 steps), elliptical arcs from the
 * centre parameterization of the SVG specification (with this file's own atan2, no libm).
 * Malformed data stops the path where it breaks, as SVG renderers do; a path never holds
 * more than 4096 points, and coordinates past +-1e6 end it.
 */
#include "aui_internal.h"

#define SVG_MAX_PTS 4096
#define SVG_LIMIT 1.0e6f /* largest coordinate, in path units */

/* atan2 without libm: the polynomial of Abramowitz and Stegun 4.4.49 on [0, 1] (error under
 * 2e-8, float rounding aside) and reflection into the other octants */
float aui_atan2f(float y, float x) {
    float ax = aui_absf(x), ay = aui_absf(y), a, s, r;
    if (!(ax > 0.0f) && !(ay > 0.0f)) return 0.0f;
    a = ax < ay ? ax / ay : ay / ax;
    s = a * a;
    r = a * (0.9999993329f +
             s * (-0.3332985605f +
                  s * (0.1994653599f + s * (-0.1390853351f + s * (0.0964200441f + s * (-0.0559098861f + s * (0.0218612288f - s * 0.0040540580f)))))));
    if (ay > ax) r = 0.5f * AUI_PI - r;
    if (x < 0.0f) r = AUI_PI - r;
    return y < 0.0f ? -r : r;
}

typedef struct svgb {
    aui_vec2 *p;
    int n, cap, sub;    /* points; first point of the current subpath, -1: none */
    float ox, oy, k;    /* output = (ox, oy) + k * path */
    float tol;          /* flattening tolerance, path units */
    int stop;           /* the point limit or an impossible coordinate was reached */
} svgb;

static void put(svgb *b, float x, float y) {
    float px = b->ox + x * b->k, py = b->oy + y * b->k;
    if (b->stop) return;
    if (b->n >= b->cap - 1 || !(px > -1.0e7f && px < 1.0e7f && py > -1.0e7f && py < 1.0e7f)) {
        b->stop = 1;
        return;
    }
    b->p[b->n].x = px;
    b->p[b->n++].y = py;
}

/* a subpath of a single point (a lone moveto) draws nothing in SVG: it is taken back */
static void end_sub(svgb *b) {
    if (b->sub >= 0 && b->n - b->sub < 2) b->n = b->sub > 0 ? b->sub - 1 : 0;
    b->sub = -1;
}

static void begin_sub(svgb *b, float x, float y) {
    end_sub(b);
    if (b->n > 0) {
        if (b->n >= b->cap - 2) {
            b->stop = 1;
            return;
        }
        b->p[b->n].x = AUI_PATH_MOVE;
        b->p[b->n++].y = 0;
    }
    b->sub = b->n;
    put(b, x, y);
}

static void cubic(svgb *b, float x0, float y0, float x1, float y1, float x2, float y2, float x3, float y3) {
    float ax = x0 - 2 * x1 + x2, ay = y0 - 2 * y1 + y2, bx = x1 - 2 * x2 + x3, by = y1 - 2 * y2 + y3;
    float m = AUI_MAX(aui_sqrtf(ax * ax + ay * ay), aui_sqrtf(bx * bx + by * by));
    int n = (int)aui_ceilf(aui_sqrtf(0.75f * m / b->tol)), i; /* Wang's formula, degree 3 */
    n = AUI_CLAMP(n, 1, 32);
    for (i = 1; i <= n; i++) {
        float t = (float)i / (float)n, u = 1 - t, c0 = u * u * u, c1 = 3 * u * u * t, c2 = 3 * u * t * t, c3 = t * t * t;
        put(b, c0 * x0 + c1 * x1 + c2 * x2 + c3 * x3, c0 * y0 + c1 * y1 + c2 * y2 + c3 * y3);
    }
}

static void quad(svgb *b, float x0, float y0, float x1, float y1, float x2, float y2) {
    float ax = x0 - 2 * x1 + x2, ay = y0 - 2 * y1 + y2;
    int n = (int)aui_ceilf(aui_sqrtf(0.25f * aui_sqrtf(ax * ax + ay * ay) / b->tol)), i; /* degree 2 */
    n = AUI_CLAMP(n, 1, 32);
    for (i = 1; i <= n; i++) {
        float t = (float)i / (float)n, u = 1 - t;
        put(b, u * u * x0 + 2 * u * t * x1 + t * t * x2, u * u * y0 + 2 * u * t * y1 + t * t * y2);
    }
}

/* SVG 1.1 F.6.5: endpoint to centre parameterization, radii scaled up when too small (F.6.6) */
static void arc(svgb *b, float x1, float y1, float rx, float ry, float rot, int large, int sweep, float x2, float y2) {
    float cp, sp, dx, dy, xp, yp, lam, num, den, co, cxp, cyp, cx, cy, ux, uy, vx, vy, th, dth, step;
    int n, i;
    if (x1 == x2 && y1 == y2) return;
    rx = aui_absf(rx);
    ry = aui_absf(ry);
    if (!(rx > 0.0f) || !(ry > 0.0f)) {
        put(b, x2, y2);
        return;
    }
    rot *= AUI_PI / 180.0f;
    cp = aui_cosf(rot);
    sp = aui_sinf(rot);
    dx = (x1 - x2) * 0.5f;
    dy = (y1 - y2) * 0.5f;
    xp = cp * dx + sp * dy;
    yp = -sp * dx + cp * dy;
    lam = (xp * xp) / (rx * rx) + (yp * yp) / (ry * ry);
    if (lam > 1.0f) {
        lam = aui_sqrtf(lam);
        rx *= lam;
        ry *= lam;
    }
    num = rx * rx * ry * ry - rx * rx * yp * yp - ry * ry * xp * xp;
    den = rx * rx * yp * yp + ry * ry * xp * xp;
    co = num > 0.0f && den > 0.0f ? aui_sqrtf(num / den) : 0.0f;
    if (large == sweep) co = -co;
    cxp = co * rx * yp / ry;
    cyp = -co * ry * xp / rx;
    cx = cp * cxp - sp * cyp + (x1 + x2) * 0.5f;
    cy = sp * cxp + cp * cyp + (y1 + y2) * 0.5f;
    ux = (xp - cxp) / rx;
    uy = (yp - cyp) / ry;
    vx = (-xp - cxp) / rx;
    vy = (-yp - cyp) / ry;
    th = aui_atan2f(uy, ux);
    dth = aui_atan2f(ux * vy - uy * vx, ux * vx + uy * vy);
    if (!sweep && dth > 0.0f) dth -= 2 * AUI_PI;
    else if (sweep && dth < 0.0f) dth += 2 * AUI_PI;
    if (!(cx == cx && cy == cy && dth == dth)) { /* NaN somewhere: a straight line */
        put(b, x2, y2);
        return;
    }
    /* chord error r (1 - cos(step / 2)) < tolerance */
    step = 2.0f * aui_sqrtf(2.0f * b->tol / AUI_MAX(AUI_MAX(rx, ry), b->tol));
    n = (int)aui_ceilf(aui_absf(dth) / AUI_MAX(step, 0.01f));
    n = AUI_CLAMP(n, 2, 128);
    for (i = 1; i < n; i++) {
        float t = th + dth * (float)i / (float)n, ct = aui_cosf(t), st = aui_sinf(t);
        put(b, cx + rx * ct * cp - ry * st * sp, cy + rx * ct * sp + ry * st * cp);
    }
    put(b, x2, y2);
}

static const char *skip(const char *s) {
    while (*s == ' ' || *s == ',' || *s == '\t' || *s == '\n' || *s == '\r' || *s == '\f') s++;
    return s;
}

static int isdig(int c) { return c >= '0' && c <= '9'; }

/* a number: [sign] digits [. digits] [e [sign] digits], at least one digit; within the limit */
static int num(const char **ps, float *out) {
    const char *s = skip(*ps);
    double v = 0;
    int neg = 0, digits = 0, ex = 0;
    if (*s == '+' || *s == '-') neg = *s++ == '-';
    for (; isdig(*s); s++, digits++) {
        if (v < 1e15) v = v * 10 + (*s - '0');
        else ex++;
    }
    if (*s == '.') {
        for (s++; isdig(*s); s++, digits++)
            if (v < 1e15) {
                v = v * 10 + (*s - '0');
                ex--;
            }
    }
    if (!digits) return 0;
    if ((*s == 'e' || *s == 'E') && (isdig(s[1]) || ((s[1] == '+' || s[1] == '-') && isdig(s[2])))) {
        int e = 0, eneg = 0;
        s++;
        if (*s == '+' || *s == '-') eneg = *s++ == '-';
        for (; isdig(*s); s++)
            if (e < 1000) e = e * 10 + (*s - '0');
        ex += eneg ? -e : e;
    }
    for (; ex > 0 && v < 1e12; ex--) v *= 10;
    for (; ex < 0 && v > 1e-12; ex++) v /= 10;
    if (ex < 0) v = 0;
    if (ex > 0 || v > SVG_LIMIT) return 0; /* too large: the path ends here */
    *out = (float)(neg ? -v : v);
    *ps = s;
    return 1;
}

static int flag(const char **ps, int *f) {
    const char *s = skip(*ps);
    if (*s != '0' && *s != '1') return 0;
    *f = *s - '0';
    *ps = s + 1;
    return 1;
}

static int nums(const char **ps, float *v, int n) {
    const char *s = *ps;
    int i;
    for (i = 0; i < n; i++)
        if (!num(&s, &v[i])) return 0;
    *ps = s;
    return 1;
}

/* flattens d (up to its end or a '|') into b; returns the point count */
static int flatten(svgb *b, const char *d) {
    const char *s = d;
    float cx = 0, cy = 0, sx = 0, sy = 0, qx = 0, qy = 0, v[7];
    int cmd = 0, prev = 0, open = 0; /* open: drawing continues the current subpath */
    b->n = 0;
    b->sub = -1;
    b->stop = 0;
    if (!s) return 0;
    while (!b->stop) {
        int rel, lc;
        s = skip(s);
        if (!*s || *s == '|') break;
        if ((*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z')) {
            if (!strchr("MmLlHhVvCcSsQqTtAaZz", *s)) break;
            cmd = *s++;
        } else if (!cmd || cmd == 'Z' || cmd == 'z') {
            break; /* numbers with no command to take them */
        } else if (cmd == 'M' || cmd == 'm') {
            cmd = cmd == 'M' ? 'L' : 'l'; /* coordinates after a moveto are linetos */
        }
        rel = cmd >= 'a';
        lc = rel ? cmd : cmd + 32;
        if (!prev && lc != 'm') break; /* path data begins with a moveto, or it is in error */
        if (lc != 'm' && lc != 'z' && !open) { /* drawing after a closepath: a new subpath at its start */
            begin_sub(b, cx, cy);
            open = 1;
        }
        switch (lc) {
        case 'm':
            if (!nums(&s, v, 2)) goto done;
            cx = sx = rel ? cx + v[0] : v[0];
            cy = sy = rel ? cy + v[1] : v[1];
            begin_sub(b, cx, cy);
            open = 1;
            break;
        case 'z':
            if (b->sub >= 0) put(b, sx, sy); /* the closing segment, explicit */
            cx = sx;
            cy = sy;
            open = 0;
            break;
        case 'l':
            if (!nums(&s, v, 2)) goto done;
            cx = rel ? cx + v[0] : v[0];
            cy = rel ? cy + v[1] : v[1];
            put(b, cx, cy);
            break;
        case 'h':
            if (!nums(&s, v, 1)) goto done;
            cx = rel ? cx + v[0] : v[0];
            put(b, cx, cy);
            break;
        case 'v':
            if (!nums(&s, v, 1)) goto done;
            cy = rel ? cy + v[0] : v[0];
            put(b, cx, cy);
            break;
        case 'c':
        case 's': {
            float x1, y1;
            int k = lc == 'c' ? 6 : 4, i;
            if (!nums(&s, v, k)) goto done;
            if (rel)
                for (i = 0; i < k; i += 2) {
                    v[i] += cx;
                    v[i + 1] += cy;
                }
            if (lc == 's') { /* the first control point: the previous one reflected */
                x1 = prev == 'c' || prev == 's' ? 2 * cx - qx : cx;
                y1 = prev == 'c' || prev == 's' ? 2 * cy - qy : cy;
                memmove(v + 2, v, sizeof(float) * 4);
                v[0] = x1;
                v[1] = y1;
            }
            cubic(b, cx, cy, v[0], v[1], v[2], v[3], v[4], v[5]);
            qx = v[2];
            qy = v[3];
            cx = v[4];
            cy = v[5];
            break;
        }
        case 'q':
        case 't': {
            int k = lc == 'q' ? 4 : 2;
            if (!nums(&s, v, k)) goto done;
            if (rel) {
                v[0] += cx;
                v[1] += cy;
                if (k == 4) {
                    v[2] += cx;
                    v[3] += cy;
                }
            }
            if (lc == 't') {
                v[2] = v[0];
                v[3] = v[1];
                v[0] = prev == 'q' || prev == 't' ? 2 * cx - qx : cx;
                v[1] = prev == 'q' || prev == 't' ? 2 * cy - qy : cy;
            }
            quad(b, cx, cy, v[0], v[1], v[2], v[3]);
            qx = v[0];
            qy = v[1];
            cx = v[2];
            cy = v[3];
            break;
        }
        default: { /* 'a' */
            int large, sweep;
            if (!nums(&s, v, 3) || !flag(&s, &large) || !flag(&s, &sweep) || !nums(&s, v + 3, 2)) goto done;
            if (rel) {
                v[3] += cx;
                v[4] += cy;
            }
            arc(b, cx, cy, v[0], v[1], v[2], large, sweep, v[3], v[4]);
            cx = v[3];
            cy = v[4];
            break;
        }
        }
        prev = lc;
    }
done:
    end_sub(b);
    return b->n;
}

void aui_svg_emit(aui_cmd_list *cl, const char *d, float ox, float oy, float scale, float stroke_w, aui_color color,
                  uint32_t flags) {
    aui_vec2 pts[SVG_MAX_PTS];
    svgb b;
    int n;
    b.p = pts;
    b.cap = SVG_MAX_PTS;
    b.ox = ox;
    b.oy = oy;
    b.k = scale;
    b.tol = 0.1f / AUI_MAX(scale, 1e-6f);
    n = flatten(&b, d);
    flags &= AUI_PATH_FILL | AUI_PATH_STROKE;
    if (!flags) flags = AUI_PATH_STROKE;
    if (n > 0) aui_cmd_add_path(cl, pts, (uint32_t)n, stroke_w, color, flags);
}

void aui_svg_path(aui_ctx *ctx, const char *d, float viewbox, aui_rect r, aui_color color, float stroke_w, uint32_t flags) {
    aui_vec2 pts[SVG_MAX_PTS];
    svgb b;
    float side = AUI_MIN(r.w, r.h);
    int n;
    if (!(viewbox > 0.0f) || !(side > 0.0f)) return;
    b.p = pts;
    b.cap = SVG_MAX_PTS;
    b.k = side / viewbox;
    b.ox = r.x + (r.w - side) * 0.5f;
    b.oy = r.y + (r.h - side) * 0.5f;
    b.tol = 0.1f / (b.k * aui_scale(ctx)); /* a tenth of a physical pixel */
    n = flatten(&b, d);
    flags &= AUI_PATH_FILL | AUI_PATH_STROKE;
    if (!flags) flags = AUI_PATH_STROKE;
    if (n > 0) aui_draw_path(ctx, pts, n, stroke_w, color, flags);
}

/* ------------------------------------------------------------------ icons */

/* One entry an icon, in AUI_ICON_* order: name '\0' path '\0'. A path holds parts separated by
 * '|': a part drawn as a stroke, or, after '#', filled and stroked (rounded corners), or after
 * '*', filled only. The window controls (minimize, maximize, restore) are drawn on whole pixels
 * instead and have no path. Original geometry, 24 x 24 grid, drawing within [2, 22]. */
static const char ICONS[] =
    "search\0M4 10.5a6.5 6.5 0 1 0 13 0a6.5 6.5 0 1 0-13 0M15.3 15.3l5.2 5.2\0"
    "close\0M6 6l12 12M18 6L6 18\0"
    "pause\0#M7.5 5.5h2.5v13H7.5zM14 5.5h2.5v13H14z\0"
    "play\0#M7 5.2v13.6c0 .6.6.9 1.1.6l10.6-6.8a.7.7 0 0 0 0-1.2L8.1 4.6C7.6 4.3 7 4.6 7 5.2z\0"
    "tree\0M6 7.5v9a2.5 2.5 0 0 0 2.5 2.5H12M6 11.5h6|M3.5 3.5h5v4h-5zM13 9.5h7.5v4H13zM13 17h7.5v4H13z\0"
    "folder\0M3.5 7.5a2 2 0 0 1 2-2h4l2 2.5h7a2 2 0 0 1 2 2V17a2 2 0 0 1-2 2h-13a2 2 0 0 1-2-2z\0"
    "sun\0M8 12a4 4 0 1 0 8 0a4 4 0 1 0-8 0M12 2.5v2M12 19.5v2M2.5 12h2M19.5 12h2M5.3 5.3l1.4 1.4M17.3 17.3l1.4 1.4"
    "M5.3 18.7l1.4-1.4M17.3 6.7l1.4-1.4\0"
    "moon\0#M20 14.6A8.6 8.6 0 1 1 9.4 4a6.8 6.8 0 0 0 10.6 10.6z\0"
    "chevron-right\0M9 6l6 6-6 6\0"
    "chevron-down\0M6 9l6 6 6-6\0"
    "sort-up\0#M12 7.5l5 7H7z\0"
    "sort-down\0#M12 16.5l-5-7h10z\0"
    "fit\0M4 9V6a2 2 0 0 1 2-2h3M15 4h3a2 2 0 0 1 2 2v3M20 15v3a2 2 0 0 1-2 2h-3M9 20H6a2 2 0 0 1-2-2v-3\0"
    "actual\0M4 6a2 2 0 0 1 2-2h12a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2z|#M9.5 9.5h5v5h-5z\0"
    "frame\0M4 6a2 2 0 0 1 2-2h7a2 2 0 0 1 2 2v7a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2zM9 17.5v.5a2 2 0 0 0 2 2h7a2 2 0 0 0 2-2v-7"
    "a2 2 0 0 0-2-2h-.5\0"
    "file\0M6.5 2.5H14l4.5 4.5v12.5a2 2 0 0 1-2 2h-10a2 2 0 0 1-2-2v-15a2 2 0 0 1 2-2zM13.5 2.5V7.5h5\0"
    "minimize\0\0"
    "maximize\0\0"
    "restore\0\0"
    "chevron-left\0M15 6l-6 6 6 6\0"
    "chevron-up\0M6 15l6-6 6 6\0"
    "arrow-left\0M19 12H5M11 6l-6 6 6 6\0"
    "arrow-right\0M5 12h14M13 6l6 6-6 6\0"
    "arrow-up\0M12 19V5M6 11l6-6 6 6\0"
    "arrow-down\0M12 5v14M6 13l6 6 6-6\0"
    "menu\0M4 6.5h16M4 12h16M4 17.5h16\0"
    "more-h\0*M7.6 12a1.6 1.6 0 1 1-3.2 0a1.6 1.6 0 1 1 3.2 0zM13.6 12a1.6 1.6 0 1 1-3.2 0a1.6 1.6 0 1 1 3.2 0z"
    "M19.6 12a1.6 1.6 0 1 1-3.2 0a1.6 1.6 0 1 1 3.2 0z\0"
    "more-v\0*M12 7.6a1.6 1.6 0 1 1 0-3.2a1.6 1.6 0 1 1 0 3.2zM12 13.6a1.6 1.6 0 1 1 0-3.2a1.6 1.6 0 1 1 0 3.2z"
    "M12 19.6a1.6 1.6 0 1 1 0-3.2a1.6 1.6 0 1 1 0 3.2z\0"
    "sidebar\0M4 6a2 2 0 0 1 2-2h12a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2zM9.5 4v16\0"
    "external\0M13.5 4H20v6.5M20 4l-9 9M18 14v4a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2V8a2 2 0 0 1 2-2h4\0"
    "cpu\0M7 5h10a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2H7a2 2 0 0 1-2-2V7a2 2 0 0 1 2-2zM9.5 9.5h5v5h-5z"
    "M9 2.5V5M15 2.5V5M9 19v2.5M15 19v2.5M2.5 9H5M2.5 15H5M19 9h2.5M19 15h2.5\0"
    "memory\0M3 8a2 2 0 0 1 2-2h14a2 2 0 0 1 2 2v8H3zM7 16v3M12 16v3M17 16v3M7.5 10v2.5M12 10v2.5M16.5 10v2.5\0"
    "network\0M9.5 3h5v4.5h-5zM3 16.5h5V21H3zM16 16.5h5V21h-5zM12 7.5V12M5.5 16.5V12h13v4.5\0"
    "terminal\0M4 6a2 2 0 0 1 2-2h12a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2zM8 9l3 3-3 3M13 15h3\0"
    "power\0M12 3v8M7.4 6.5a7.5 7.5 0 1 0 9.2 0\0"
    "refresh\0M20 12a8 8 0 1 1-2.4-5.7M20 4v4.5h-4.5\0"
    "lock\0M5 12a1.5 1.5 0 0 1 1.5-1.5h11A1.5 1.5 0 0 1 19 12v7a1.5 1.5 0 0 1-1.5 1.5h-11A1.5 1.5 0 0 1 5 19z"
    "M8 10.5V7.5a4 4 0 0 1 8 0v3\0"
    "unlock\0M5 12a1.5 1.5 0 0 1 1.5-1.5h11A1.5 1.5 0 0 1 19 12v7a1.5 1.5 0 0 1-1.5 1.5h-11A1.5 1.5 0 0 1 5 19z"
    "M8 10.5V7.5a4 4 0 0 1 7.8-1.2\0"
    "settings\0M9.8 5 10.6 2.5h2.8l.8 2.5 1.2.5 2.3-1.2 2 2-1.2 2.3.5 1.2 2.5.8v2.8l-2.5.8-.5 1.2 1.2 2.3-2 2-2.3-1.2"
    "-1.2.5-.8 2.5h-2.8l-.8-2.5-1.2-.5-2.3 1.2-2-2 1.2-2.3-.5-1.2-2.5-.8v-2.8l2.5-.8.5-1.2-1.2-2.3 2-2 2.3 1.2z"
    "M9 12a3 3 0 1 0 6 0a3 3 0 1 0-6 0\0"
    "filter\0M4 5h16l-6 7.5V19l-4 1.5v-8z\0"
    "pin\0M12 21s6.5-5.6 6.5-11a6.5 6.5 0 1 0-13 0c0 5.4 6.5 11 6.5 11zM9.8 10a2.2 2.2 0 1 0 4.4 0a2.2 2.2 0 1 0-4.4 0\0"
    "info\0M3 12a9 9 0 1 0 18 0a9 9 0 1 0-18 0M12 11v5.5M12 7.8h.01\0"
    "warning\0M10.3 4.2a2 2 0 0 1 3.4 0l7.4 12.9a2 2 0 0 1-1.7 3H4.6a2 2 0 0 1-1.7-3zM12 9.5v4M12 17h.01\0"
    "error\0M3 12a9 9 0 1 0 18 0a9 9 0 1 0-18 0M9 9l6 6M15 9l-6 6\0"
    "check\0M5 12.5l4.5 4.5L19 7.5\0"
    "zoom-in\0M3.5 10.5a7 7 0 1 0 14 0a7 7 0 1 0-14 0M15.5 15.5l5 5M10.5 7.5v6M7.5 10.5h6\0"
    "zoom-out\0M3.5 10.5a7 7 0 1 0 14 0a7 7 0 1 0-14 0M15.5 15.5l5 5M7.5 10.5h6\0"
    "rotate-left\0M4 12a8 8 0 1 0 2.4-5.7L4 8.6M4 4v4.6h4.6\0"
    "rotate-right\0M20 12a8 8 0 1 1-2.4-5.7L20 8.6M20 4v4.6h-4.6\0"
    "fullscreen\0M4 9V4h5M20 9V4h-5M4 15v5h5M20 15v5h-5\0"
    "image\0M4 6a2 2 0 0 1 2-2h12a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2zM8 10a1.5 1.5 0 1 0 3 0a1.5 1.5 0 1 0-3 0"
    "M20 15l-4.5-4.5L6 20\0"
    "video\0M3 7a2 2 0 0 1 2-2h9a2 2 0 0 1 2 2v10a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2zM16 10l5-3v10l-5-3\0"
    "audio\0M4 9.5h3.5L12 5.5v13l-4.5-4H4zM15.5 9a4 4 0 0 1 0 6M18.5 6.5a7.5 7.5 0 0 1 0 11\0"
    "folder-open\0M4 19l2.6-7.2a2 2 0 0 1 1.9-1.3H20a1 1 0 0 1 .95 1.3L19 18a1.5 1.5 0 0 1-1.4 1H4zM4 19V6.5a2 2 0 0 1 2-2"
    "h3.5l2 2.5H17a2 2 0 0 1 2 2v1.5\0"
    "copy\0M9 9h10a1 1 0 0 1 1 1v10a1 1 0 0 1-1 1H9a1 1 0 0 1-1-1V10a1 1 0 0 1 1-1zM5 15h-.5A1.5 1.5 0 0 1 3 13.5v-9"
    "A1.5 1.5 0 0 1 4.5 3h9A1.5 1.5 0 0 1 15 4.5V5\0"
    "trash\0M4 7h16M10 3.5h4M6 7l1 12.5A1.5 1.5 0 0 0 8.5 21h7a1.5 1.5 0 0 0 1.5-1.5L18 7M10 11v6M14 11v6\0"
    "download\0M12 4v11M7 10.5l5 5 5-5M4 20h16\0"
    "upload\0M12 16V5M7 9.5l5-5 5 5M4 20h16\0"
    "plus\0M12 5v14M5 12h14\0"
    "minus\0M5 12h14\0"
    "eye\0M2.5 12C4.6 8 8 5.5 12 5.5s7.4 2.5 9.5 6.5c-2.1 4-5.5 6.5-9.5 6.5S4.6 16 2.5 12zM9 12a3 3 0 1 0 6 0a3 3 0 1 0-6 0\0";

static uint16_t icon_off[AUI_ICON_COUNT]; /* offsets of the names, found once */

static const char *icon_entry(int icon) {
    if (icon < 0 || icon >= AUI_ICON_COUNT) return NULL;
    if (!icon_off[AUI_ICON_COUNT - 1]) {
        size_t o = 0;
        int i;
        for (i = 0; i < AUI_ICON_COUNT; i++) {
            icon_off[i] = (uint16_t)o;
            o += strlen(ICONS + o) + 1; /* the name */
            o += strlen(ICONS + o) + 1; /* the path */
        }
    }
    return ICONS + icon_off[icon];
}

const char *aui_icon_name(int icon) {
    const char *e = icon_entry(icon);
    return e ? e : "";
}

const char *aui_icon_svg(int icon) {
    const char *e = icon_entry(icon);
    return e ? e + strlen(e) + 1 : "";
}

void aui_icon_draw(aui_ctx *ctx, int icon, aui_rect r, aui_color c, float sw) {
    const char *d = aui_icon_svg(icon);
    float side = AUI_MIN(r.w, r.h);
    if (sw <= 0) sw = 0.9f + side * 0.0375f; /* 16 units: 1.5, 24 units: 1.8 */
    while (*d) {
        uint32_t flags = AUI_PATH_STROKE;
        if (*d == '#') flags = AUI_PATH_FILL | AUI_PATH_STROKE, d++;
        else if (*d == '*') flags = AUI_PATH_FILL, d++;
        aui_svg_path(ctx, d, 24.0f, r, c, sw, flags);
        while (*d && *d != '|') d++;
        if (*d == '|') d++;
    }
}
