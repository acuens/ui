/*
 * aui_plat_x11.c - the Linux shell: the X11 wire protocol spoken directly over a Unix
 * domain socket, in C99 and POSIX, linking libc.so.6 only (no libX11, no libxcb, no libm).
 *
 * Connection: DISPLAY ":N", "unix:N" or a socket path "/path:N"; /tmp/.X11-unix/XN, then the
 * abstract namespace; MIT-MAGIC-COOKIE-1 from $XAUTHORITY or ~/.Xauthority. Requests:
 * CreateWindow, MapWindow, CreateGC, PutImage cut to the server's maximum request length,
 * InternAtom, ChangeProperty (_NET_WM_NAME in UTF-8, WM_PROTOCOLS / WM_DELETE_WINDOW),
 * GetKeyboardMapping, GetProperty (Xft.dpi), RENDER cursors, CLIPBOARD both ways and XDND
 * drops. No _GNU_SOURCE: glibc 2.38+ would redirect symbols past GLIBC_2.34.
 *
 * Without decorations (the default) _MOTIF_WM_HINTS asks the window manager for no frame;
 * the UI draws it, and a left press on its title bar, edges or corners (aui_window_hit)
 * hands the move or resize to the window manager with _NET_WM_MOVERESIZE (EWMH), so that it
 * stays the window manager's own. Maximize and restore go through _NET_WM_STATE, minimize
 * through WM_CHANGE_STATE (ICCCM).
 *
 * Cursors: with the RENDER extension (0.5 or later, an ARGB32 picture format) the UI's
 * vector cursors are uploaded into depth-32 pixmaps and made ARGB cursors with
 * RenderCreateCursor: the ten static ones at once, the 48 frames of progress or wait when
 * first shown. The animated ones turn by ChangeWindowAttributes alone, 60 frames a second
 * locked to the clock, from the poll timeout. Without RENDER, or with
 * aui_app.system_cursors, the cursor font.
 */
#define _POSIX_C_SOURCE 200809L

#include "aui_internal.h"

#if defined(__unix__) && !defined(__APPLE__)

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

/* ------------------------------------------------------------------ files, time, memory */

int aui_plat_map(const char *path, aui_mapped *m) {
    struct stat st;
    void *p;
    int fd = open(path, O_RDONLY);
    memset(m, 0, sizeof *m);
    if (fd < 0) return -1;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size <= 12 || st.st_size > 0x40000000) {
        close(fd);
        return -1;
    }
    p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return -1;
    m->data = p;
    m->size = (size_t)st.st_size;
    m->h0 = p;
    return 0;
}

void aui_plat_unmap(aui_mapped *m) {
    if (m->h0) munmap(m->h0, m->size);
    memset(m, 0, sizeof *m);
}

static const char *const UI_FONTS[] = {
    "LXGWWenKaiGBScreen.ttf", "LXGWWenKaiScreen.ttf", "LXGWWenKai-Regular.ttf", "wqy-microhei.ttc", "wqy-zenhei.ttc",
    "DroidSansFallbackFull.ttf", "DejaVuSans.ttf", "LiberationSans-Regular.ttf", "NotoSans-Regular.ttf",
    "TwemojiMozilla.ttf", "NotoColorEmoji-Regular.ttf", NULL}; /* colour emoji (COLR) last; absent: skipped */
static const char *const MONO_FONTS[] = {
    "LXGWWenKaiMonoGBScreen.ttf", "LXGWWenKaiMonoScreen.ttf", "LXGWWenKaiMono-Regular.ttf", "DejaVuSansMono.ttf",
    "LiberationMono-Regular.ttf", "NotoSansMono-Regular.ttf", "wqy-microhei.ttc", "DroidSansFallbackFull.ttf",
    "TwemojiMozilla.ttf", "NotoColorEmoji-Regular.ttf", NULL};
#define FONT_NAMES 12

typedef struct font_walk {
    const char *const *names;
    char found[FONT_NAMES][AUI_PATH_MAX];
} font_walk;

static void walk(font_walk *fw, const char *dir, int depth) {
    DIR *d;
    struct dirent *e;
    if (depth > 5 || !(d = opendir(dir))) return;
    while ((e = readdir(d))) {
        char p[AUI_PATH_MAX];
        struct stat st;
        int i;
        if (e->d_name[0] == '.') continue;
        if (snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= (int)sizeof p || stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) {
            walk(fw, p, depth + 1);
            continue;
        }
        for (i = 0; fw->names[i]; i++)
            if (!fw->found[i][0] && !strcmp(e->d_name, fw->names[i])) memcpy(fw->found[i], p, strlen(p) + 1);
    }
    closedir(d);
}

int aui_plat_font_candidates(int style, char (*paths)[AUI_PATH_MAX], int max) {
    static font_walk fw;
    char dirs[6][AUI_PATH_MAX], exe[AUI_PATH_MAX];
    const char *home = getenv("HOME"), *xdg = getenv("XDG_DATA_HOME");
    int nd = 0, i, n = 0;
    ssize_t k;
    memset(&fw, 0, sizeof fw);
    fw.names = style == AUI_FONT_MONO ? MONO_FONTS : UI_FONTS;
    /* next to the program (portable fonts), the user's fonts, the system's fonts */
    k = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (k > 0) {
        char *sl;
        exe[k] = 0;
        sl = strrchr(exe, '/');
        if (sl) {
            *sl = 0;
            snprintf(dirs[nd++], AUI_PATH_MAX, "%s", exe);
        }
    }
    if (xdg && xdg[0]) snprintf(dirs[nd++], AUI_PATH_MAX, "%s/fonts", xdg);
    if (home && home[0]) {
        snprintf(dirs[nd++], AUI_PATH_MAX, "%s/.local/share/fonts", home);
        snprintf(dirs[nd++], AUI_PATH_MAX, "%s/.fonts", home);
    }
    snprintf(dirs[nd++], AUI_PATH_MAX, "/usr/local/share/fonts");
    snprintf(dirs[nd++], AUI_PATH_MAX, "/usr/share/fonts");
    for (i = 0; i < nd; i++) walk(&fw, dirs[i], i == 0 ? 5 : 0); /* the program's directory: no subdirectories */
    for (i = 0; fw.names[i] && n < max; i++)
        if (fw.found[i][0]) memcpy(paths[n++], fw.found[i], AUI_PATH_MAX);
    return n;
}

double aui_time(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

size_t aui_mem_rss(void) {
    char b[128];
    unsigned long size = 0, rss = 0;
    int fd = open("/proc/self/statm", O_RDONLY);
    ssize_t n;
    if (fd < 0) return 0;
    n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0) return 0;
    b[n] = 0;
    {
        const char *p = b;
        while (*p >= '0' && *p <= '9') size = size * 10 + (unsigned long)(*p++ - '0');
        while (*p == ' ') p++;
        while (*p >= '0' && *p <= '9') rss = rss * 10 + (unsigned long)(*p++ - '0');
    }
    (void)size;
    return (size_t)rss * (size_t)sysconf(_SC_PAGESIZE);
}

int aui_write_file(const char *path, const void *data, size_t n) {
    FILE *f = fopen(path, "wb");
    int ok;
    if (!f) return -1;
    ok = fwrite(data, 1, n, f) == n;
    ok &= fclose(f) == 0;
    return ok ? 0 : -1;
}

int aui_make_dir(const char *path) {
    char p[AUI_PATH_MAX];
    size_t i, n = strlen(path);
    struct stat st;
    if (n == 0 || n >= sizeof p) return -1;
    memcpy(p, path, n + 1);
    for (i = 1; i < n; i++)
        if (p[i] == '/') {
            p[i] = 0;
            mkdir(p, 0755);
            p[i] = '/';
        }
    mkdir(p, 0755);
    return !stat(p, &st) && S_ISDIR(st.st_mode) ? 0 : -1;
}

void aui_main_args(int *argc, char ***argv) {
    (void)argc;
    (void)argv;
}

const char *aui_platform_name(void) { return "linux"; }

/* ------------------------------------------------------------------ wire encoding */

static void w16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t r16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t r32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t pad4(uint32_t n) { return (n + 3) & ~3u; }

static int parse_uint(const char *s, int *v) {
    long x = 0;
    if (*s < '0' || *s > '9') return -1;
    while (*s >= '0' && *s <= '9') {
        x = x * 10 + (*s++ - '0');
        if (x > 65535) return -1;
    }
    *v = (int)x;
    return *s == 0 || *s == '.' ? 0 : -1;
}

int aui_x11_parse_display(const char *display, char *path, size_t cap, int *disp, int *screen) {
    const char *colon, *dot;
    *screen = 0;
    if (!display || !display[0] || cap < 32) return -1;
    colon = strrchr(display, ':');
    if (!colon || parse_uint(colon + 1, disp)) return -1;
    dot = strchr(colon + 1, '.');
    if (dot && parse_uint(dot + 1, screen)) return -1;
    if (display[0] == '/') { /* a socket path, as XQuartz and libxcb accept */
        size_t n = (size_t)(colon - display);
        if (n + 1 > cap) return -1;
        memcpy(path, display, n);
        path[n] = 0;
        return 0;
    }
    if (colon != display && !(colon - display == 4 && !strncmp(display, "unix", 4))) return -2; /* TCP: not supported */
    snprintf(path, cap, "/tmp/.X11-unix/X%d", *disp);
    return 0;
}

/* Xauthority entries: family, address, number, name, data; each string as u16 length + bytes */
int aui_x11_find_cookie(const uint8_t *x, size_t n, const char *host, int disp, aui_x11_cookie *out) {
    size_t p = 0;
    char num[16];
    snprintf(num, sizeof num, "%d", disp);
    while (p + 2 <= n) {
        uint32_t fam = (uint32_t)x[p] << 8 | x[p + 1], len[4];
        const uint8_t *str[4];
        int k;
        p += 2;
        for (k = 0; k < 4; k++) {
            if (p + 2 > n) return -1;
            len[k] = (uint32_t)x[p] << 8 | x[p + 1];
            p += 2;
            if (len[k] > n - p) return -1;
            str[k] = x + p;
            p += len[k];
        }
        if (len[2] == 18 && !memcmp(str[2], "MIT-MAGIC-COOKIE-1", 18) && len[3] <= sizeof out->data &&
            (len[1] == 0 || (len[1] == strlen(num) && !memcmp(str[1], num, len[1]))) &&
            (fam == 0xFFFF || (fam == 256 && len[0] == strlen(host) && !memcmp(str[0], host, len[0])))) {
            memcpy(out->data, str[3], len[3]);
            out->len = (int)len[3];
            return 0;
        }
    }
    return -1;
}

int aui_x11_encode_setup(uint8_t *o, size_t cap, const aui_x11_cookie *ck) {
    uint32_t nl = ck && ck->len ? 18 : 0, dl = ck && ck->len ? (uint32_t)ck->len : 0, n = 12 + pad4(nl) + pad4(dl);
    if (cap < n) return -1;
    memset(o, 0, n);
    o[0] = 'l'; /* little-endian */
    w16(o + 2, 11);
    w16(o + 4, 0);
    w16(o + 6, nl);
    w16(o + 8, dl);
    if (nl) {
        memcpy(o + 12, "MIT-MAGIC-COOKIE-1", 18);
        memcpy(o + 12 + pad4(nl), ck->data, dl);
    }
    return (int)n;
}

int aui_x11_encode_put_image(uint8_t *o, size_t cap, uint32_t drawable, uint32_t gc, int w, int h, int x, int y, int depth) {
    uint32_t len = (24 + (uint32_t)w * (uint32_t)h * 4) / 4;
    if (cap < 24 || len > 0xFFFF) return -1;
    o[0] = 72;
    o[1] = 2; /* ZPixmap */
    w16(o + 2, len);
    w32(o + 4, drawable);
    w32(o + 8, gc);
    w16(o + 12, (uint32_t)w);
    w16(o + 14, (uint32_t)h);
    w16(o + 16, (uint32_t)(uint16_t)x);
    w16(o + 18, (uint32_t)(uint16_t)y);
    o[20] = 0;
    o[21] = (uint8_t)depth;
    o[22] = o[23] = 0;
    return 24;
}

int aui_x11_rows_per_request(uint32_t max_units, int width) {
    uint32_t room = max_units * 4 - 24, row = (uint32_t)width * 4;
    if (max_units < 64 || row == 0 || row > room) return 0;
    return (int)(room / row);
}

int aui_x11_decode_event(const uint8_t *ev, aui_x11_event *e) {
    int t = ev[0] & 0x7F, k;
    memset(e, 0, sizeof *e);
    e->type = t;
    e->detail = ev[1];
    switch (t) {
    case 2: case 3: case 4: case 5: case 6: case 7: case 8: /* key, button, motion, crossing */
        e->time = r32(ev + 4);
        e->window = r32(ev + 12);
        e->root_x = (int16_t)r16(ev + 20);
        e->root_y = (int16_t)r16(ev + 22);
        e->x = (int16_t)r16(ev + 24);
        e->y = (int16_t)r16(ev + 26);
        e->state = r16(ev + 28);
        break;
    case 28: /* PropertyNotify */
        e->window = r32(ev + 4);
        e->atom = r32(ev + 8);
        e->time = r32(ev + 12);
        e->state = ev[16];
        break;
    case 9: case 10: e->window = r32(ev + 4); break;
    case 12:
        e->window = r32(ev + 4);
        e->x = (int)r16(ev + 8);
        e->y = (int)r16(ev + 10);
        e->width = (int)r16(ev + 12);
        e->height = (int)r16(ev + 14);
        e->count = (int)r16(ev + 16);
        break;
    case 22:
        e->window = r32(ev + 8);
        e->x = (int16_t)r16(ev + 16);
        e->y = (int16_t)r16(ev + 18);
        e->width = (int)r16(ev + 20);
        e->height = (int)r16(ev + 22);
        break;
    case 29: e->time = r32(ev + 4); e->window = r32(ev + 8); e->selection = r32(ev + 12); break;
    case 30:
        e->time = r32(ev + 4);
        e->window = r32(ev + 8);
        e->requestor = r32(ev + 12);
        e->selection = r32(ev + 16);
        e->target = r32(ev + 20);
        e->property = r32(ev + 24);
        break;
    case 31:
        e->time = r32(ev + 4);
        e->requestor = r32(ev + 8);
        e->selection = r32(ev + 12);
        e->target = r32(ev + 16);
        e->property = r32(ev + 20);
        break;
    case 33:
        e->format = ev[1];
        e->window = r32(ev + 4);
        e->atom = r32(ev + 8);
        for (k = 0; k < 5; k++) e->data[k] = r32(ev + 12 + 4 * k);
        break;
    case 34: e->x = ev[5]; e->width = ev[6]; e->detail = ev[4]; break;
    default: break;
    }
    return t;
}

uint32_t aui_x11_keysym_text(uint32_t ks, int mods) {
    (void)mods;
    if ((ks >= 0x20 && ks <= 0x7E) || (ks >= 0xA0 && ks <= 0xFF)) return ks;
    if (ks >= 0x01000100 && ks <= 0x0110FFFF) return ks - 0x01000000;
    if (ks >= 0xFFAA && ks <= 0xFFB9) { /* keypad digits and operators */
        static const char kp[] = "*+,-./0123456789";
        return (uint32_t)kp[ks - 0xFFAA];
    }
    return 0;
}

int aui_x11_keysym_key(uint32_t ks) {
    if (ks >= 'a' && ks <= 'z') return AUI_KEY_A + (int)(ks - 'a');
    if (ks >= 'A' && ks <= 'Z') return AUI_KEY_A + (int)(ks - 'A');
    if (ks >= '0' && ks <= '9') return AUI_KEY_0 + (int)(ks - '0');
    if (ks >= 0xFFB0 && ks <= 0xFFB9) return AUI_KEY_0 + (int)(ks - 0xFFB0);
    if (ks >= 0xFFBE && ks <= 0xFFC9) return AUI_KEY_F1 + (int)(ks - 0xFFBE);
    switch (ks) {
    case 0xFF51: case 0xFF96: return AUI_KEY_LEFT;
    case 0xFF52: case 0xFF97: return AUI_KEY_UP;
    case 0xFF53: case 0xFF98: return AUI_KEY_RIGHT;
    case 0xFF54: case 0xFF99: return AUI_KEY_DOWN;
    case 0xFF50: case 0xFF95: return AUI_KEY_HOME;
    case 0xFF57: case 0xFF9C: return AUI_KEY_END;
    case 0xFF55: case 0xFF9A: return AUI_KEY_PAGEUP;
    case 0xFF56: case 0xFF9B: return AUI_KEY_PAGEDOWN;
    case 0xFF08: return AUI_KEY_BACKSPACE;
    case 0xFFFF: case 0xFF9F: return AUI_KEY_DELETE;
    case 0xFF0D: case 0xFF8D: return AUI_KEY_ENTER;
    case 0xFF1B: return AUI_KEY_ESCAPE;
    case 0xFF09: case 0xFE20: return AUI_KEY_TAB;
    case 0x20: return AUI_KEY_SPACE;
    case '+': case '=': case 0xFFAB: return AUI_KEY_PLUS;
    case '-': case 0xFFAD: return AUI_KEY_MINUS;
    default: return 0;
    }
}

/* ------------------------------------------------------------------ connection */

enum { A_WM_PROTOCOLS, A_WM_DELETE_WINDOW, A_NET_WM_NAME, A_UTF8_STRING, A_CLIPBOARD, A_TARGETS, A_AUI_SEL,
       A_XDND_AWARE, A_XDND_ENTER, A_XDND_POSITION, A_XDND_STATUS, A_XDND_DROP, A_XDND_FINISHED, A_XDND_SELECTION,
       A_XDND_ACTION_COPY, A_URI_LIST, A_RESOURCE_MANAGER, A_WM_CLASS, A_INCR, A_MOTIF_WM_HINTS, A_NET_WM_MOVERESIZE,
       A_NET_WM_STATE, A_NET_WM_STATE_MAXIMIZED_HORZ, A_NET_WM_STATE_MAXIMIZED_VERT, A_WM_CHANGE_STATE, A_COUNT };
static const char *const ATOM_NAMES[A_COUNT] = {
    "WM_PROTOCOLS", "WM_DELETE_WINDOW", "_NET_WM_NAME", "UTF8_STRING", "CLIPBOARD", "TARGETS", "AUI_SELECTION",
    "XdndAware", "XdndEnter", "XdndPosition", "XdndStatus", "XdndDrop", "XdndFinished", "XdndSelection",
    "XdndActionCopy", "text/uri-list", "RESOURCE_MANAGER", "WM_CLASS", "INCR", "_MOTIF_WM_HINTS", "_NET_WM_MOVERESIZE",
    "_NET_WM_STATE", "_NET_WM_STATE_MAXIMIZED_HORZ", "_NET_WM_STATE_MAXIMIZED_VERT", "WM_CHANGE_STATE"};

/* the AUI_CURSOR_* shapes, then the corners the window edges need; the cursor font's glyphs
 * for them, used when the server has no RENDER extension (or with system cursors) */
enum { CUR_BOTTOM_LEFT = AUI_CURSOR_COUNT, CUR_BOTTOM_RIGHT, CUR_COUNT };
static const uint16_t CURSOR_GLYPHS[CUR_COUNT] = {
    68,  /* left_ptr */
    152, /* xterm */
    108, /* sb_h_double_arrow */
    60,  /* hand2 */
    52,  /* fleur */
    116, /* sb_v_double_arrow */
    136, /* top_right_corner (NESW) */
    134, /* top_left_corner (NWSE) */
    34,  /* crosshair */
    0,   /* X_cursor (not allowed) */
    150, /* watch (progress) */
    150, /* watch (wait) */
    12,  /* bottom_left_corner */
    14   /* bottom_right_corner */
};

#define EVQ 512
typedef struct x11 {
    int fd;
    uint16_t seq;                    /* sequence number of the last request */
    uint8_t *in;                     /* receive buffer */
    size_t in_len, in_cap;
    uint8_t evq[EVQ][32];
    int evq_head, evq_n;
    uint32_t id_base, id_mask, id_next;
    uint32_t max_req;                /* 4-byte units */
    uint32_t root, visual, colormap, win, gc, font;
    int depth, min_kc, max_kc, ks_per_kc;
    uint32_t *keymap;
    uint32_t atom[A_COUNT];
    uint32_t cursors[CUR_COUNT];     /* cursor font cursors, made when first needed */
    int cursor;
    int edge_cursor;                 /* the pointer is on a window edge: its shape, else -1 */
    /* RENDER: the UI's vector cursors as 32-bit ARGB cursors, for one size and theme */
    int render, render_op, depth32;  /* RENDER usable, its major opcode; depth-32 pixmaps */
    uint32_t argb32, gc32;           /* the ARGB32 picture format; a GC for depth-32 pixmaps */
    uint32_t acur[AUI_CURSOR_COUNT], aanim[2][AUI_CURSOR_FRAMES];
    int cur_size, cur_dark, anim_idx, anim_built[2]; /* frames of PROGRESS and WAIT: uploaded when first shown */
    double anim_t0, anim_next;       /* when the animation began; its next frame, 0: none */
    int caption_armed;               /* the last press was on the title bar, at: */
    uint32_t caption_time;           /* its server time */
    int caption_x, caption_y;
    int w, h;
    uint8_t *fb;
    float scale;
    char *clip;                      /* our CLIPBOARD contents */
    uint32_t last_time;
    uint32_t dnd_source;
    aui_ctx *ctx;
    const aui_app *app;
    int quit, need_frame, need_present, frames, mapped;
    uint8_t *out;
    size_t out_cap;
} x11;

static x11 X;

static int send_all(x11 *x, const void *buf, size_t n) {
    const uint8_t *p = buf;
    while (n) {
        ssize_t k = send(x->fd, p, n, MSG_NOSIGNAL);
        if (k < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += k;
        n -= (size_t)k;
    }
    return 0;
}

static int request(x11 *x, const uint8_t *req, size_t n) {
    x->seq++;
    return send_all(x, req, n);
}

/* reads at least one more chunk into the receive buffer; timeout in ms, -1: block */
static int fill(x11 *x, int timeout) {
    struct pollfd p;
    ssize_t k;
    p.fd = x->fd;
    p.events = POLLIN;
    p.revents = 0;
    if (poll(&p, 1, timeout) <= 0) return 0;
    if (x->in_len + 65536 > x->in_cap) {
        size_t cap = x->in_cap ? x->in_cap * 2 : 262144;
        uint8_t *n;
        while (cap < x->in_len + 65536) cap *= 2;
        n = realloc(x->in, cap);
        if (!n) return -1;
        x->in = n;
        x->in_cap = cap;
    }
    k = recv(x->fd, x->in + x->in_len, x->in_cap - x->in_len, 0);
    if (k <= 0) return -1; /* the server closed the connection */
    x->in_len += (size_t)k;
    return 1;
}

static size_t message_len(const uint8_t *m) { return m[0] == 1 ? 32 + (size_t)r32(m + 4) * 4 : 32; }

static void consume(x11 *x, size_t n) {
    memmove(x->in, x->in + n, x->in_len - n);
    x->in_len -= n;
}

/* waits for the reply to the last request; events met on the way are queued. The reply
 * stays at the head of the receive buffer: the caller reads it and calls consume(). */
static const uint8_t *wait_reply(x11 *x, size_t *len) {
    for (;;) {
        while (x->in_len >= 32) {
            const uint8_t *m = x->in;
            size_t n = message_len(m);
            if (x->in_len < n) break;
            if (m[0] == 1 && r16(m + 2) == x->seq) {
                *len = n;
                return m;
            }
            if (m[0] == 0) { /* an error */
                if (getenv("AUI_X11_DEBUG")) fprintf(stderr, "aui x11: error %d for request %u (opcode %d)\n", m[1], r16(m + 2), m[10]);
                if (r16(m + 2) == x->seq) {
                    consume(x, n);
                    return NULL;
                }
            } else if (m[0] != 1 && x->evq_n < EVQ) {
                memcpy(x->evq[(x->evq_head + x->evq_n++) % EVQ], m, 32);
            }
            consume(x, n);
        }
        if (fill(x, 5000) <= 0) return NULL;
    }
}

static uint32_t new_id(x11 *x) { return x->id_base | (x->id_next++ & x->id_mask); }

static uint32_t intern(x11 *x, const char *name) {
    uint8_t req[64];
    uint32_t n = (uint32_t)strlen(name), a = 0;
    const uint8_t *rep;
    size_t len;
    memset(req, 0, sizeof req);
    req[0] = 16;
    w16(req + 2, 2 + pad4(n) / 4);
    w16(req + 4, n);
    memcpy(req + 8, name, n);
    if (request(x, req, 8 + pad4(n))) return 0;
    rep = wait_reply(x, &len);
    if (rep) {
        a = r32(rep + 8);
        consume(x, len);
    }
    return a;
}

/* -1 without sending anything when the request would not fit: its 16-bit length would wrap
 * (or pass the server's maximum) and every request after it would be read out of step */
static int change_property(x11 *x, uint32_t win, uint32_t prop, uint32_t type, int format, const void *data, uint32_t n) {
    uint32_t bytes, total;
    uint8_t *req;
    int r;
    if (format != 8 && format != 16 && format != 32) return -1;
    if (n > (0xFFFFu * 4u) / (uint32_t)(format / 8)) return -1;
    bytes = n * (uint32_t)format / 8;
    total = 24 + pad4(bytes);
    if (total / 4 > 0xFFFF || (x->max_req != 0 && total / 4 > x->max_req)) return -1;
    req = calloc(1, total);
    if (!req) return -1;
    req[0] = 18;
    req[1] = 0; /* Replace */
    w16(req + 2, total / 4);
    w32(req + 4, win);
    w32(req + 8, prop);
    w32(req + 12, type);
    req[16] = (uint8_t)format;
    w32(req + 20, n);
    if (format == 32) {
        uint32_t i;
        for (i = 0; i < n; i++) w32(req + 24 + 4 * i, ((const uint32_t *)data)[i]);
    } else {
        memcpy(req + 24, data, bytes);
    }
    r = request(x, req, total);
    free(req);
    return r;
}

/* GetProperty with delete; returns a malloc'd, zero-terminated value or NULL */
static char *get_property(x11 *x, uint32_t win, uint32_t prop, int del, uint32_t *type, size_t *out_n) {
    uint8_t req[24];
    const uint8_t *rep;
    size_t len, n;
    char *v = NULL;
    memset(req, 0, sizeof req);
    req[0] = 20;
    req[1] = (uint8_t)del;
    w16(req + 2, 6);
    w32(req + 4, win);
    w32(req + 8, prop);
    w32(req + 12, 0);          /* AnyPropertyType */
    w32(req + 16, 0);          /* offset */
    w32(req + 20, 0x400000);   /* up to 16 MiB */
    if (request(x, req, 24)) return NULL;
    rep = wait_reply(x, &len);
    if (!rep) return NULL;
    if (type) *type = r32(rep + 8);
    n = (size_t)r32(rep + 16) * (rep[1] / 8 ? rep[1] / 8 : 1);
    if (rep[1] && n <= len - 32) {
        v = malloc(n + 1);
        if (v) {
            memcpy(v, rep + 32, n);
            v[n] = 0;
            if (out_n) *out_n = n;
        }
    }
    consume(x, len);
    return v;
}

static int load_keymap(x11 *x) {
    uint8_t req[8];
    const uint8_t *rep;
    size_t len, n;
    int count = x->max_kc - x->min_kc + 1, i;
    memset(req, 0, sizeof req);
    req[0] = 101;
    w16(req + 2, 2);
    req[4] = (uint8_t)x->min_kc;
    req[5] = (uint8_t)count;
    if (request(x, req, 8)) return -1;
    rep = wait_reply(x, &len);
    if (!rep) return -1;
    x->ks_per_kc = rep[1];
    n = (size_t)count * (size_t)x->ks_per_kc;
    free(x->keymap);
    x->keymap = calloc(n ? n : 1, sizeof(uint32_t));
    if (x->keymap && 32 + n * 4 <= len)
        for (i = 0; i < (int)n; i++) x->keymap[i] = r32(rep + 32 + 4 * (size_t)i);
    consume(x, len);
    return 0;
}

static uint32_t keysym_of(x11 *x, int keycode, uint32_t state) {
    uint32_t a, b;
    int i = keycode - x->min_kc;
    if (!x->keymap || i < 0 || keycode > x->max_kc || x->ks_per_kc < 1) return 0;
    a = x->keymap[(size_t)i * (size_t)x->ks_per_kc];
    b = x->ks_per_kc > 1 ? x->keymap[(size_t)i * (size_t)x->ks_per_kc + 1] : 0;
    if (!b) b = a;
    if (b >= 0xFF80 && b <= 0xFFBD) return (state & 0x10) ? b : a; /* keypad: Num Lock */
    if ((a >= 'a' && a <= 'z') || (a >= 0xE0 && a <= 0xFE)) return ((state & 1) ^ ((state >> 1) & 1)) ? b : a;
    return (state & 1) ? b : a;
}

static int mods_of(uint32_t state) {
    return ((state & 1) ? AUI_MOD_SHIFT : 0) | ((state & 4) ? AUI_MOD_CTRL : 0) | ((state & 8) ? AUI_MOD_ALT : 0) |
           ((state & 0x40) ? AUI_MOD_SUPER : 0);
}

static int connect_display(x11 *x, const char *display) {
    char path[AUI_PATH_MAX], host[256];
    struct sockaddr_un a;
    struct utsname un;
    aui_x11_cookie ck;
    uint8_t setup[128], hdr[8];
    const uint8_t *s;
    size_t len;
    int disp, screen, r, i, k, attempt;
    r = aui_x11_parse_display(display, path, sizeof path, &disp, &screen);
    if (r == -2) {
        fprintf(stderr, "aui: DISPLAY %s is a TCP display; only local Unix sockets are supported\n", display);
        return -1;
    }
    if (r) {
        fprintf(stderr, "aui: cannot parse DISPLAY %s\n", display ? display : "(unset)");
        return -1;
    }
    for (attempt = 0; attempt < 2; attempt++) { /* the file, then the abstract namespace */
        x->fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (x->fd < 0) return -1;
        memset(&a, 0, sizeof a);
        a.sun_family = AF_UNIX;
        if (strlen(path) + 2 > sizeof a.sun_path) return -1;
        memcpy(a.sun_path + attempt, path, strlen(path));
        if (!connect(x->fd, (const struct sockaddr *)&a, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + attempt + strlen(path))))
            break;
        close(x->fd);
        x->fd = -1;
        if (display[0] == '/') break; /* a path is a path */
    }
    if (x->fd < 0) {
        fprintf(stderr, "aui: cannot connect to the X server at %s\n", path);
        return -1;
    }
    /* the cookie */
    memset(&ck, 0, sizeof ck);
    host[0] = 0;
    if (!uname(&un)) snprintf(host, sizeof host, "%s", un.nodename);
    {
        const char *xa = getenv("XAUTHORITY"), *home = getenv("HOME");
        char ap[AUI_PATH_MAX];
        aui_mapped m;
        if (xa && xa[0]) snprintf(ap, sizeof ap, "%s", xa);
        else snprintf(ap, sizeof ap, "%s/.Xauthority", home ? home : "");
        if (!aui_plat_map(ap, &m)) {
            if (aui_x11_find_cookie(m.data, m.size, host, disp, &ck)) memset(&ck, 0, sizeof ck);
            aui_plat_unmap(&m);
        } else {
            int fd = open(ap, O_RDONLY); /* small files: mmap refuses 12 bytes or less, read them */
            if (fd >= 0) {
                uint8_t b[4096];
                ssize_t nr = read(fd, b, sizeof b);
                close(fd);
                if (nr > 0 && aui_x11_find_cookie(b, (size_t)nr, host, disp, &ck)) memset(&ck, 0, sizeof ck);
            }
        }
    }
    r = aui_x11_encode_setup(setup, sizeof setup, &ck);
    if (r < 0 || send_all(x, setup, (size_t)r)) return -1;
    while (x->in_len < 8)
        if (fill(x, 10000) <= 0) {
            fprintf(stderr, "aui: no answer from the X server\n");
            return -1;
        }
    memcpy(hdr, x->in, 8);
    len = 8 + (size_t)r16(hdr + 6) * 4;
    while (x->in_len < len)
        if (fill(x, 10000) <= 0) return -1;
    s = x->in;
    if (s[0] != 1) {
        int rl = s[1];
        fprintf(stderr, "aui: the X server refused the connection: %.*s\n", (int)AUI_MIN((size_t)rl, len - 8), (const char *)s + 8);
        return -1;
    }
    {
        uint32_t vlen = r16(s + 24), nscreens = s[28], nformats = s[29], off, d;
        int bpp24 = 0;
        x->id_base = r32(s + 12);
        x->id_mask = r32(s + 16);
        x->max_req = r16(s + 26);
        x->min_kc = s[34];
        x->max_kc = s[35];
        if (x->max_req < 64) { /* the core protocol guarantees 4096; less would underflow the image slicing */
            fprintf(stderr, "aui: the X server's maximum request length %u is too small\n", (unsigned)x->max_req);
            return -1;
        }
        if (s[30] != 0) {
            fprintf(stderr, "aui: the X server wants MSB-first images; not supported\n");
            return -1;
        }
        off = 40 + pad4(vlen);
        for (i = 0; i < (int)nformats; i++, off += 8) {
            if (off + 8 > len) return -1;
            if (s[off] == 24) bpp24 = s[off + 1];
            if (s[off] == 32 && s[off + 1] == 32) x->depth32 = 1; /* for ARGB cursors */
        }
        if (bpp24 != 32) {
            fprintf(stderr, "aui: no 32 bits per pixel format for depth 24\n");
            return -1;
        }
        if ((uint32_t)screen >= nscreens) screen = 0;
        for (k = 0; k <= screen; k++) { /* walk to the screen */
            uint32_t ndepths, scr = off;
            if (off + 40 > len) return -1;
            x->root = r32(s + off);
            x->colormap = r32(s + off + 4);
            ndepths = s[off + 39];
            x->visual = 0;
            off += 40;
            for (d = 0; d < ndepths; d++) {
                uint32_t depth, nv, v;
                if (off + 8 > len) return -1;
                depth = s[off];
                nv = r16(s + off + 2);
                off += 8;
                for (v = 0; v < nv; v++, off += 24) {
                    if (off + 24 > len) return -1;
                    if (k == screen && !x->visual && depth == 24 && s[off + 4] == 4 && r32(s + off + 8) == 0xFF0000 &&
                        r32(s + off + 12) == 0xFF00 && r32(s + off + 16) == 0xFF) {
                        x->visual = r32(s + off);
                        x->depth = 24;
                    }
                }
            }
            if (k == screen && r32(s + scr + 32) == x->visual) x->colormap = r32(s + scr + 4);
        }
        if (!x->visual) {
            fprintf(stderr, "aui: no 24-bit TrueColor visual\n");
            return -1;
        }
    }
    consume(x, len);
    return 0;
}

/* ------------------------------------------------------------------ window */

static void window_cursor(x11 *x, uint32_t cursor) {
    uint8_t req[16];
    memset(req, 0, sizeof req);
    req[0] = 2; /* ChangeWindowAttributes */
    w16(req + 2, 4);
    w32(req + 4, x->win);
    w32(req + 8, 0x4000); /* CWCursor */
    w32(req + 12, cursor);
    request(x, req, 16);
}

/* a cursor of the core cursor font, made when first needed */
static uint32_t font_cursor(x11 *x, int shape) {
    uint8_t req[32];
    if (!x->font) {
        x->font = new_id(x);
        memset(req, 0, sizeof req);
        req[0] = 45; /* OpenFont */
        w16(req + 2, 3 + 2);
        w32(req + 4, x->font);
        w16(req + 8, 6);
        memcpy(req + 12, "cursor", 6);
        request(x, req, 20);
    }
    if (!x->cursors[shape]) {
        x->cursors[shape] = new_id(x);
        memset(req, 0, sizeof req);
        req[0] = 94; /* CreateGlyphCursor */
        w16(req + 2, 8);
        w32(req + 4, x->cursors[shape]);
        w32(req + 8, x->font);
        w32(req + 12, x->font);
        w16(req + 16, CURSOR_GLYPHS[shape]);
        w16(req + 18, CURSOR_GLYPHS[shape] + 1u);
        w16(req + 26, 0xFFFF); /* background white */
        w16(req + 28, 0xFFFF);
        w16(req + 30, 0xFFFF);
        request(x, req, 32);
    }
    return x->cursors[shape];
}

static int animated(int shape) { return shape == AUI_CURSOR_PROGRESS || shape == AUI_CURSOR_WAIT; }

static uint32_t shape_cursor(x11 *x, int shape) {
    uint32_t id = 0;
    if (x->render) {
        int s = shape == CUR_BOTTOM_LEFT ? AUI_CURSOR_NESW : shape == CUR_BOTTOM_RIGHT ? AUI_CURSOR_NWSE : shape;
        id = animated(s) ? x->aanim[s - AUI_CURSOR_PROGRESS][x->anim_idx] : x->acur[s];
    }
    return id ? id : font_cursor(x, shape);
}

static void ensure_anim(x11 *x, int which);

/* the next frame boundary, a sixtieth of a second apart from anim_t0 (a little past it, so
 * that the clock reads the new frame): a late wake-up skips frames, never bursts */
static void anim_schedule(x11 *x) {
    double now = aui_time(), k = (double)(long long)((now - x->anim_t0) * 60.0) + 1.0;
    x->anim_next = x->anim_t0 + k / 60.0 + 0.0002;
}

static void set_cursor(x11 *x, int shape) {
    int turning = x->render && animated(shape);
    if (shape < 0 || shape >= CUR_COUNT || shape == x->cursor) return;
    if (turning) { /* its frames uploaded if need be; the clock starts unless one was turning */
        ensure_anim(x, shape - AUI_CURSOR_PROGRESS);
        if (!x->anim_next) x->anim_t0 = aui_time();
        x->anim_idx = aui_cursor_anim_frame(aui_time() - x->anim_t0);
    }
    window_cursor(x, shape_cursor(x, shape));
    x->cursor = shape;
    /* an animated cursor turns: one ChangeWindowAttributes a frame, nothing else */
    if (turning) anim_schedule(x);
    else x->anim_next = 0;
}

/* RENDER 0.5 or later with an ARGB32 picture format (A 24, R 16, G 8, B 0, 8 bits each) and
 * depth-32 pixmaps: then the cursors are the UI's own, 32-bit with smooth edges */
static int render_init(x11 *x) {
    uint8_t req[16];
    const uint8_t *rep;
    size_t len, i;
    int op;
    uint32_t n, fmt = 0;
    if (!x->depth32) return 0;
    memset(req, 0, sizeof req);
    req[0] = 98; /* QueryExtension */
    w16(req + 2, 4);
    w16(req + 4, 6);
    memcpy(req + 8, "RENDER", 6);
    if (request(x, req, 16) || !(rep = wait_reply(x, &len))) return 0;
    op = rep[8] ? rep[9] : 0;
    consume(x, len);
    if (!op) return 0;
    memset(req, 0, sizeof req);
    req[0] = (uint8_t)op;
    req[1] = 0; /* RenderQueryVersion 0.11 */
    w16(req + 2, 3);
    w32(req + 8, 11);
    if (request(x, req, 12) || !(rep = wait_reply(x, &len))) return 0;
    n = r32(rep + 8) > 0 || r32(rep + 12) >= 5; /* CreateCursor came with 0.5 */
    consume(x, len);
    if (!n) return 0;
    memset(req, 0, sizeof req);
    req[0] = (uint8_t)op;
    req[1] = 1; /* RenderQueryPictFormats */
    w16(req + 2, 1);
    if (request(x, req, 4) || !(rep = wait_reply(x, &len))) return 0;
    n = r32(rep + 8);
    for (i = 0; i < n && 32 + (i + 1) * 28 <= len && !fmt; i++) {
        const uint8_t *f = rep + 32 + i * 28;
        if (f[4] == 1 && f[5] == 32 && r16(f + 8) == 16 && r16(f + 10) == 0xFF && r16(f + 12) == 8 && r16(f + 14) == 0xFF &&
            r16(f + 16) == 0 && r16(f + 18) == 0xFF && r16(f + 20) == 24 && r16(f + 22) == 0xFF)
            fmt = r32(f);
    }
    consume(x, len);
    if (!fmt) return 0;
    x->render_op = op;
    x->argb32 = fmt;
    return 1;
}

/* one cursor frame: a depth-32 pixmap filled by PutImage with the premultiplied BGRA pixels
 * (ARGB32 little-endian), a picture of it, RenderCreateCursor; the pixmap and picture go */
static uint32_t argb_cursor(x11 *x, int shape, int size, int dark, float phase) {
    uint8_t req[24], *px = malloc((size_t)size * (size_t)size * 4);
    uint32_t pix = new_id(x), pic, cur, rows = (uint32_t)aui_x11_rows_per_request(x->max_req, size), y;
    int hx, hy;
    if (!px || !rows) {
        free(px);
        return 0;
    }
    aui_cursor_raster(shape, size, dark, phase, AUI_PIX_BGRA8, px, &hx, &hy);
    memset(req, 0, sizeof req);
    req[0] = 53; /* CreatePixmap */
    req[1] = 32;
    w16(req + 2, 4);
    w32(req + 4, pix);
    w32(req + 8, x->root);
    w16(req + 12, (uint32_t)size);
    w16(req + 14, (uint32_t)size);
    request(x, req, 16);
    if (!x->gc32) {
        x->gc32 = new_id(x);
        memset(req, 0, sizeof req);
        req[0] = 55; /* CreateGC, for every depth-32 pixmap of this root */
        w16(req + 2, 4);
        w32(req + 4, x->gc32);
        w32(req + 8, pix);
        request(x, req, 16);
    }
    for (y = 0; y < (uint32_t)size; y += rows) {
        uint32_t hh = AUI_MIN(rows, (uint32_t)size - y);
        size_t need = 24 + (size_t)size * hh * 4;
        if (need > x->out_cap) {
            uint8_t *o = realloc(x->out, need);
            if (!o) break;
            x->out = o;
            x->out_cap = need;
        }
        aui_x11_encode_put_image(x->out, x->out_cap, pix, x->gc32, size, (int)hh, 0, (int)y, 32);
        memcpy(x->out + 24, px + (size_t)y * (size_t)size * 4, (size_t)size * hh * 4);
        request(x, x->out, need);
    }
    free(px);
    pic = new_id(x);
    cur = new_id(x);
    memset(req, 0, sizeof req);
    req[0] = (uint8_t)x->render_op;
    req[1] = 4; /* RenderCreatePicture */
    w16(req + 2, 5);
    w32(req + 4, pic);
    w32(req + 8, pix);
    w32(req + 12, x->argb32);
    request(x, req, 20);
    memset(req, 0, sizeof req);
    req[0] = (uint8_t)x->render_op;
    req[1] = 27; /* RenderCreateCursor */
    w16(req + 2, 4);
    w32(req + 4, cur);
    w32(req + 8, pic);
    w16(req + 12, (uint32_t)hx);
    w16(req + 14, (uint32_t)hy);
    request(x, req, 16);
    memset(req, 0, sizeof req);
    req[0] = (uint8_t)x->render_op;
    req[1] = 7; /* RenderFreePicture */
    w16(req + 2, 2);
    w32(req + 4, pic);
    request(x, req, 8);
    req[0] = 54; /* FreePixmap */
    req[1] = 0;
    w32(req + 4, pix);
    request(x, req, 8);
    return cur;
}

static void free_cursor_ids(x11 *x, uint32_t *ids, int n) {
    uint8_t req[8];
    int i;
    for (i = 0; i < n; i++)
        if (ids[i]) {
            memset(req, 0, sizeof req);
            req[0] = 95; /* FreeCursor: a window still showing it keeps it alive */
            w16(req + 2, 2);
            w32(req + 4, ids[i]);
            request(x, req, 8);
            ids[i] = 0;
        }
}

/* the 48 frames of PROGRESS (0) or WAIT (1), uploaded the first time one is shown */
static void ensure_anim(x11 *x, int which) {
    int f, failed = 0;
    if (!x->render || x->anim_built[which]) return;
    for (f = 0; f < AUI_CURSOR_FRAMES; f++) {
        x->aanim[which][f] = argb_cursor(x, AUI_CURSOR_PROGRESS + which, x->cur_size, x->cur_dark, (float)f / AUI_CURSOR_FRAMES);
        failed += !x->aanim[which][f];
    }
    x->anim_built[which] = 1;
    if (getenv("AUI_CURSOR_DEBUG"))
        fprintf(stderr, "aui: %s: %d frames uploaded through RENDER at %d px (%s), %d failed\n", which ? "WAIT" : "PROGRESS",
                AUI_CURSOR_FRAMES, x->cur_size, x->cur_dark ? "dark" : "light", failed);
}

/* the ten static shapes for the scale and theme, uploaded at once; the animated frames are
 * dropped (uploaded again at once if one is on show); the window's cursor switched to the
 * new set before the old one is freed */
static void build_cursors(x11 *x) {
    uint32_t old[AUI_CURSOR_COUNT + 2 * AUI_CURSOR_FRAMES];
    int size = aui_cursor_size(x->scale), dark = aui_theme_get(x->ctx)->dark, c, shape = x->cursor, failed = 0;
    if (!x->render) {
        if (getenv("AUI_CURSOR_DEBUG")) fprintf(stderr, "aui: no RENDER ARGB cursors: the cursor font\n");
        return;
    }
    memcpy(old, x->acur, sizeof x->acur);
    memcpy(old + AUI_CURSOR_COUNT, x->aanim, sizeof x->aanim);
    memset(x->aanim, 0, sizeof x->aanim);
    x->anim_built[0] = x->anim_built[1] = 0;
    for (c = 0; c < AUI_CURSOR_COUNT; c++) {
        x->acur[c] = animated(c) ? 0 : argb_cursor(x, c, size, dark, 0);
        failed += !animated(c) && !x->acur[c];
    }
    x->cur_size = size;
    x->cur_dark = dark;
    if (getenv("AUI_CURSOR_DEBUG"))
        fprintf(stderr, "aui: %d static vector cursors built at %d px (%s) through RENDER, %d failed\n", AUI_CURSOR_COUNT - 2,
                size, dark ? "dark" : "light", failed);
    if (shape >= 0) {
        x->cursor = -1;
        set_cursor(x, shape);
    }
    free_cursor_ids(x, old, AUI_CURSOR_COUNT + 2 * AUI_CURSOR_FRAMES);
}

/* the frame of an animated cursor for this moment, when the next boundary has come; the
 * cursor is changed only when the frame did */
static void anim_step(x11 *x) {
    double now = aui_time();
    int idx;
    if (!x->anim_next || now < x->anim_next) return;
    idx = aui_cursor_anim_frame(now - x->anim_t0);
    if (idx != x->anim_idx) {
        x->anim_idx = idx;
        window_cursor(x, shape_cursor(x, x->cursor));
    }
    anim_schedule(x);
}

static int create_window(x11 *x, const char *title, int w, int h, int decorated) {
    uint8_t req[64];
    uint32_t protocols[1], aware = 5;
    static const uint32_t no_frame[5] = {2, 0, 0, 0, 0}; /* MWM_HINTS_DECORATIONS, decorations none */
    static const char wm_class[] = "aui_demo\0AcuensUI";
    x->win = new_id(x);
    memset(req, 0, sizeof req);
    req[0] = 1;
    req[1] = (uint8_t)x->depth;
    w16(req + 2, 8 + 4);
    w32(req + 4, x->win);
    w32(req + 8, x->root);
    w16(req + 16, (uint32_t)w);
    w16(req + 18, (uint32_t)h);
    w16(req + 22, 1); /* InputOutput */
    w32(req + 24, x->visual);
    w32(req + 28, 0x0001 | 0x0010 | 0x0800 | 0x2000); /* BackPixmap, BitGravity, EventMask, Colormap */
    w32(req + 32, 0);                                 /* no background: no flicker */
    w32(req + 36, 1);                                 /* NorthWest gravity */
    w32(req + 40, 0x1 | 0x2 | 0x4 | 0x8 | 0x10 | 0x20 | 0x40 | 0x8000 | 0x20000 | 0x200000 | 0x400000);
    w32(req + 44, x->colormap);
    if (request(x, req, 48)) return -1;
    x->gc = new_id(x);
    memset(req, 0, sizeof req);
    req[0] = 55;
    w16(req + 2, 5);
    w32(req + 4, x->gc);
    w32(req + 8, x->win);
    w32(req + 12, 0x10000); /* GraphicsExposures */
    w32(req + 16, 0);       /* off */
    if (request(x, req, 20)) return -1;
    change_property(x, x->win, 39 /* WM_NAME */, 31 /* STRING */, 8, "Acuens UI", 9);
    change_property(x, x->win, x->atom[A_NET_WM_NAME], x->atom[A_UTF8_STRING], 8, title, (uint32_t)strlen(title));
    change_property(x, x->win, x->atom[A_WM_CLASS], 31, 8, wm_class, sizeof wm_class);
    protocols[0] = x->atom[A_WM_DELETE_WINDOW];
    change_property(x, x->win, x->atom[A_WM_PROTOCOLS], 4 /* ATOM */, 32, protocols, 1);
    change_property(x, x->win, x->atom[A_XDND_AWARE], 4, 32, &aware, 1);
    if (!decorated) change_property(x, x->win, x->atom[A_MOTIF_WM_HINTS], x->atom[A_MOTIF_WM_HINTS], 32, no_frame, 5);
    memset(req, 0, sizeof req);
    req[0] = 8; /* MapWindow */
    w16(req + 2, 2);
    w32(req + 4, x->win);
    return request(x, req, 8);
}

static void present(x11 *x, const aui_irect *r, int n) {
    int i;
    for (i = 0; i < n; i++) {
        int x0 = r[i].x, y = r[i].y, w = r[i].w, h = r[i].h, cw, cx, rows;
        cw = (int)AUI_MIN((uint32_t)w, (x->max_req * 4 - 24) / 4);
        for (cx = x0; cx < x0 + w; cx += cw) { /* columns, for rows longer than a request */
            int ww = AUI_MIN(cw, x0 + w - cx), yy;
            rows = aui_x11_rows_per_request(x->max_req, ww);
            if (rows < 1) return;
            for (yy = y; yy < y + h; yy += rows) {
                int hh = AUI_MIN(rows, y + h - yy), k;
                size_t need = 24 + (size_t)ww * (size_t)hh * 4;
                if (need > x->out_cap) {
                    uint8_t *o = realloc(x->out, need);
                    if (!o) return;
                    x->out = o;
                    x->out_cap = need;
                }
                aui_x11_encode_put_image(x->out, x->out_cap, x->win, x->gc, ww, hh, cx, yy, x->depth);
                for (k = 0; k < hh; k++)
                    memcpy(x->out + 24 + (size_t)k * (size_t)ww * 4, x->fb + ((size_t)(yy + k) * (size_t)x->w + (size_t)cx) * 4, (size_t)ww * 4);
                if (request(x, x->out, need)) {
                    x->quit = 1;
                    return;
                }
            }
        }
    }
}

static int resize(x11 *x, int w, int h) {
    uint8_t *fb;
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (x->fb && w == x->w && h == x->h) return 0;
    fb = calloc((size_t)w * (size_t)h, 4);
    if (!fb) return -1;
    free(x->fb);
    x->fb = fb;
    x->w = w;
    x->h = h;
    aui_invalidate_all(x->ctx);
    x->need_frame = 1;
    return 0;
}

static void window_action(x11 *x, int action);

static void frame(x11 *x) {
    aui_target t;
    aui_irect rects[AUI_MAX_DIRTY], all;
    int n;
    aui_begin(x->ctx, x->w, x->h, x->scale, aui_time());
    if (x->app->frame) x->app->frame(x->ctx, x->app->user);
    aui_end(x->ctx);
    t.pixels = x->fb;
    t.w = x->w;
    t.h = x->h;
    t.stride = x->w * 4;
    t.format = AUI_PIX_BGRA8;
    n = aui_render(x->ctx, &t, rects, AUI_MAX_DIRTY);
    if (x->need_present) { /* exposed: the whole window from the frame buffer */
        all.x = all.y = 0;
        all.w = x->w;
        all.h = x->h;
        present(x, &all, 1);
        x->need_present = 0;
    } else if (n) {
        present(x, rects, n);
    }
    if (x->render && aui_theme_get(x->ctx)->dark != x->cur_dark) build_cursors(x); /* cursors follow the theme */
    set_cursor(x, x->edge_cursor >= 0 ? x->edge_cursor : aui_cursor(x->ctx));
    x->frames++;
    window_action(x, aui_ctx_take_window_action(x->ctx));
    if (aui_quit_requested(x->ctx) || (x->app->exit_after_frames > 0 && x->frames >= x->app->exit_after_frames)) x->quit = 1;
}

/* ------------------------------------------------------------------ clipboard and drops */

static void send_event(x11 *x, uint32_t dest, uint32_t mask, const uint8_t ev[32]) {
    uint8_t req[44];
    memset(req, 0, sizeof req);
    req[0] = 25;
    w16(req + 2, 11);
    w32(req + 4, dest);
    w32(req + 8, mask);
    memcpy(req + 12, ev, 32);
    request(x, req, 44);
}

/* a 32-bit ClientMessage about our window to the root, where the window manager listens
 * (SubstructureRedirect | SubstructureNotify), as EWMH and ICCCM ask */
static void wm_message(x11 *x, uint32_t type, uint32_t d0, uint32_t d1, uint32_t d2, uint32_t d3, uint32_t d4) {
    uint8_t ev[32];
    memset(ev, 0, sizeof ev);
    ev[0] = 33;
    ev[1] = 32;
    w32(ev + 4, x->win);
    w32(ev + 8, type);
    w32(ev + 12, d0);
    w32(ev + 16, d1);
    w32(ev + 20, d2);
    w32(ev + 24, d3);
    w32(ev + 28, d4);
    send_event(x, x->root, 0x180000, ev);
}

static void set_maximized(x11 *x, int on) {
    wm_message(x, x->atom[A_NET_WM_STATE], on ? 1 : 0 /* _NET_WM_STATE_ADD / REMOVE */, x->atom[A_NET_WM_STATE_MAXIMIZED_HORZ],
               x->atom[A_NET_WM_STATE_MAXIMIZED_VERT], 1 /* a normal application */, 0);
    x->ctx->maximized = on;
}

/* the window manager moves (direction 8) or resizes the window from where the button went
 * down; the implicit grab of the press must be released first */
static void wm_move_resize(x11 *x, int root_x, int root_y, int direction) {
    uint8_t req[8];
    memset(req, 0, sizeof req);
    req[0] = 27; /* UngrabPointer */
    w16(req + 2, 2);
    w32(req + 4, 0); /* CurrentTime */
    request(x, req, 8);
    wm_message(x, x->atom[A_NET_WM_MOVERESIZE], (uint32_t)root_x, (uint32_t)root_y, (uint32_t)direction, 1 /* left button */,
               1 /* a normal application */);
}

/* the EWMH direction of a window edge or corner (8: move) and the cursor that shows it */
static int edge_direction(int hit) {
    switch (hit) {
    case AUI_HIT_TOPLEFT: return 0;
    case AUI_HIT_TOP: return 1;
    case AUI_HIT_TOPRIGHT: return 2;
    case AUI_HIT_RIGHT: return 3;
    case AUI_HIT_BOTTOMRIGHT: return 4;
    case AUI_HIT_BOTTOM: return 5;
    case AUI_HIT_BOTTOMLEFT: return 6;
    case AUI_HIT_LEFT: return 7;
    case AUI_HIT_CAPTION: return 8;
    default: return -1;
    }
}

/* the UI's own title bar buttons */
static void window_action(x11 *x, int action) {
    switch (action) {
    case AUI_WIN_MINIMIZE: wm_message(x, x->atom[A_WM_CHANGE_STATE], 3 /* IconicState */, 0, 0, 0, 0); break;
    case AUI_WIN_MAXIMIZE: set_maximized(x, 1); break;
    case AUI_WIN_RESTORE: set_maximized(x, 0); break;
    case AUI_WIN_CLOSE: x->quit = 1; break;
    default: break;
    }
}

/* the window manager's word on maximization: _NET_WM_STATE holds both maximized atoms */
static void read_wm_state(x11 *x) {
    size_t n = 0, i;
    int horz = 0, vert = 0;
    char *v = get_property(x, x->win, x->atom[A_NET_WM_STATE], 0, NULL, &n);
    if (!v) {
        x->ctx->maximized = 0;
        return;
    }
    for (i = 0; i + 4 <= n; i += 4) {
        uint32_t a = r32((const uint8_t *)v + i);
        horz |= a == x->atom[A_NET_WM_STATE_MAXIMIZED_HORZ];
        vert |= a == x->atom[A_NET_WM_STATE_MAXIMIZED_VERT];
    }
    free(v);
    if (x->ctx->maximized != (horz && vert)) {
        x->ctx->maximized = horz && vert;
        x->need_frame = 1;
    }
}

static int edge_cursor(int hit) {
    switch (hit) {
    case AUI_HIT_LEFT: case AUI_HIT_RIGHT: return AUI_CURSOR_HRESIZE;
    case AUI_HIT_TOP: case AUI_HIT_BOTTOM: return AUI_CURSOR_VRESIZE;
    case AUI_HIT_TOPLEFT: return AUI_CURSOR_NWSE;
    case AUI_HIT_TOPRIGHT: return AUI_CURSOR_NESW;
    case AUI_HIT_BOTTOMLEFT: return CUR_BOTTOM_LEFT;
    case AUI_HIT_BOTTOMRIGHT: return CUR_BOTTOM_RIGHT;
    default: return -1;
    }
}

static void clip_set(void *p, const char *utf8) {
    x11 *x = p;
    uint8_t req[16];
    size_t n = strlen(utf8);
    char *c = malloc(n + 1);
    if (!c) return;
    memcpy(c, utf8, n + 1);
    free(x->clip);
    x->clip = c;
    memset(req, 0, sizeof req);
    req[0] = 22;
    w16(req + 2, 4);
    w32(req + 4, x->win);
    w32(req + 8, x->atom[A_CLIPBOARD]);
    w32(req + 12, x->last_time);
    request(x, req, 16);
}

/* converts a selection into our property and waits (up to 0.5 s) for the SelectionNotify */
static char *convert_selection(x11 *x, uint32_t selection, uint32_t target, uint32_t time, size_t *n) {
    uint8_t req[24];
    double t0 = aui_time();
    memset(req, 0, sizeof req);
    req[0] = 24;
    w16(req + 2, 6);
    w32(req + 4, x->win);
    w32(req + 8, selection);
    w32(req + 12, target);
    w32(req + 16, x->atom[A_AUI_SEL]);
    w32(req + 20, time);
    if (request(x, req, 24)) return NULL;
    while (aui_time() - t0 < 0.5) {
        while (x->in_len >= 32 && x->in_len >= message_len(x->in)) {
            size_t len = message_len(x->in);
            if ((x->in[0] & 0x7F) == 31 && r32(x->in + 12) == selection) {
                uint32_t prop = r32(x->in + 20), type = 0;
                consume(x, len);
                if (!prop) return NULL;
                {
                    char *v = get_property(x, x->win, x->atom[A_AUI_SEL], 1, &type, n);
                    if (type == x->atom[A_INCR]) { /* incremental transfers: not supported */
                        free(v);
                        return NULL;
                    }
                    return v;
                }
            }
            if (x->in[0] > 1 && x->evq_n < EVQ) memcpy(x->evq[(x->evq_head + x->evq_n++) % EVQ], x->in, 32);
            consume(x, len);
        }
        if (fill(x, 50) < 0) return NULL;
    }
    return NULL;
}

static char *clip_get(void *p) {
    x11 *x = p;
    size_t n = 0;
    if (x->clip) {
        size_t l = strlen(x->clip);
        char *c = malloc(l + 1);
        if (c) memcpy(c, x->clip, l + 1);
        return c;
    }
    return convert_selection(x, x->atom[A_CLIPBOARD], x->atom[A_UTF8_STRING], x->last_time, &n);
}

static void selection_request(x11 *x, const aui_x11_event *e) {
    uint8_t ev[32];
    uint32_t prop = e->property ? e->property : e->target;
    if (e->target == x->atom[A_TARGETS]) {
        uint32_t t[3];
        t[0] = x->atom[A_TARGETS];
        t[1] = x->atom[A_UTF8_STRING];
        t[2] = 31; /* STRING */
        if (change_property(x, e->requestor, prop, 4, 32, t, 3)) prop = 0;
    } else if (x->clip && (e->target == x->atom[A_UTF8_STRING] || e->target == 31)) {
        /* text longer than one request (INCR is not spoken): refused rather than cut */
        if (change_property(x, e->requestor, prop, e->target, 8, x->clip, (uint32_t)strlen(x->clip))) prop = 0;
    } else {
        prop = 0; /* refused */
    }
    memset(ev, 0, sizeof ev);
    ev[0] = 31;
    w32(ev + 4, e->time);
    w32(ev + 8, e->requestor);
    w32(ev + 12, e->selection);
    w32(ev + 16, e->target);
    w32(ev + 20, prop);
    send_event(x, e->requestor, 0, ev);
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* XdndDrop: text/uri-list to local paths, then XdndFinished */
static void xdnd_drop(x11 *x, uint32_t source, uint32_t time) {
    size_t n = 0;
    char *list = convert_selection(x, x->atom[A_XDND_SELECTION], x->atom[A_URI_LIST], time, &n), *line, *save = NULL;
    char *paths[AUI_DROP_MAX];
    int k = 0, i;
    uint8_t ev[32];
    if (list) {
        for (line = list; line && *line && k < AUI_DROP_MAX; line = save) {
            char *end = strpbrk(line, "\r\n"), *p, *o;
            save = end ? end + 1 : NULL;
            if (end) *end = 0;
            if (strncmp(line, "file://", 7)) continue;
            p = line + 7;
            if (*p != '/') p = strchr(p, '/'); /* file://host/path */
            if (!p) continue;
            paths[k] = malloc(strlen(p) + 1);
            if (!paths[k]) break;
            for (o = paths[k]; *p; p++) { /* percent-decoding */
                if (*p == '%' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0) {
                    *o++ = (char)(hexval(p[1]) * 16 + hexval(p[2]));
                    p += 2;
                } else {
                    *o++ = *p;
                }
            }
            *o = 0;
            k++;
        }
        free(list);
    }
    if (k) {
        aui_in_drop(x->ctx, (const char *const *)paths, k);
        if (x->app->on_drop_files) x->app->on_drop_files(x->ctx, x->app->user, (const char *const *)paths, k);
        x->need_frame = 1;
    }
    for (i = 0; i < k; i++) free(paths[i]);
    memset(ev, 0, sizeof ev);
    ev[0] = 33;
    ev[1] = 32;
    w32(ev + 4, source);
    w32(ev + 8, x->atom[A_XDND_FINISHED]);
    w32(ev + 12, x->win);
    w32(ev + 16, k ? 1 : 0);
    w32(ev + 20, k ? x->atom[A_XDND_ACTION_COPY] : 0);
    send_event(x, source, 0, ev);
}

/* ------------------------------------------------------------------ events */

static void handle(x11 *x, const uint8_t *m) {
    aui_x11_event e;
    aui_ctx *ctx = x->ctx;
    int t = aui_x11_decode_event(m, &e);
    switch (t) {
    case 2: case 3: { /* KeyPress, KeyRelease */
        uint32_t ks = keysym_of(x, e.detail, e.state), cp;
        int key = aui_x11_keysym_key(ks), mods = mods_of(e.state);
        x->last_time = e.time;
        if (key) aui_in_key(ctx, key, t == 2, mods);
        cp = aui_x11_keysym_text(ks, mods);
        if (t == 2 && cp && !(mods & (AUI_MOD_CTRL | AUI_MOD_ALT | AUI_MOD_SUPER))) {
            char u[5];
            int n = aui_utf8_encode(cp, u);
            u[n] = 0;
            aui_in_text(ctx, u);
        }
        x->need_frame = 1;
        break;
    }
    case 4: case 5: { /* ButtonPress, ButtonRelease */
        int hit = t == 4 && e.detail == 1 ? aui_window_hit(ctx, (float)e.x, (float)e.y) : AUI_HIT_CLIENT;
        x->last_time = e.time;
        ctx->mods = mods_of(e.state);
        if (hit != AUI_HIT_CLIENT) {
            /* the title bar, an edge or a corner: the window manager moves or resizes; a
             * second press on the title bar within 400 ms maximizes or restores */
            if (hit == AUI_HIT_CAPTION && x->caption_armed && e.time - x->caption_time < 400u &&
                abs(e.x - x->caption_x) < 5 && abs(e.y - x->caption_y) < 5) {
                x->caption_armed = 0;
                set_maximized(x, !ctx->maximized);
            } else {
                x->caption_armed = hit == AUI_HIT_CAPTION;
                x->caption_time = e.time;
                x->caption_x = e.x;
                x->caption_y = e.y;
                wm_move_resize(x, e.root_x, e.root_y, edge_direction(hit));
            }
            x->need_frame = 1;
            break;
        }
        aui_in_mouse_move(ctx, (float)e.x, (float)e.y);
        if (e.detail >= 1 && e.detail <= 3) {
            aui_in_mouse_button(ctx, e.detail == 1 ? AUI_MOUSE_LEFT : e.detail == 3 ? AUI_MOUSE_RIGHT : AUI_MOUSE_MIDDLE, t == 4);
        } else if (t == 4 && e.detail >= 4 && e.detail <= 7) {
            aui_in_wheel(ctx, e.detail == 6 ? 1.0f : e.detail == 7 ? -1.0f : 0.0f, e.detail == 4 ? 1.0f : e.detail == 5 ? -1.0f : 0.0f);
        }
        x->need_frame = 1;
        break;
    }
    case 6: { /* MotionNotify: on an edge or a corner its resize cursor, and no widget hovered */
        int held = ctx->down[0] | ctx->down[1] | ctx->down[2];
        x->edge_cursor = held ? -1 : edge_cursor(aui_window_hit(ctx, (float)e.x, (float)e.y));
        if (x->edge_cursor >= 0) aui_in_mouse_leave(ctx);
        else aui_in_mouse_move(ctx, (float)e.x, (float)e.y);
        x->need_frame = 1;
        break;
    }
    case 8: x->edge_cursor = -1; aui_in_mouse_leave(ctx); x->need_frame = 1; break;
    case 28: if (e.window == x->win && e.atom == x->atom[A_NET_WM_STATE]) read_wm_state(x); break;
    case 9: case 10: aui_in_focus(ctx, t == 9); x->need_frame = 1; break;
    case 12: x->need_present = 1; x->need_frame = 1; break;
    case 19: x->mapped = 1; x->need_present = 1; x->need_frame = 1; break;
    case 22: if (e.window == x->win) resize(x, e.width, e.height); break;
    case 29: if (e.selection == x->atom[A_CLIPBOARD]) { free(x->clip); x->clip = NULL; } break;
    case 30: selection_request(x, &e); break;
    case 33:
        if (e.atom == x->atom[A_WM_PROTOCOLS] && e.data[0] == x->atom[A_WM_DELETE_WINDOW]) {
            x->quit = 1;
        } else if (e.atom == x->atom[A_XDND_POSITION]) {
            uint8_t ev[32];
            memset(ev, 0, sizeof ev);
            ev[0] = 33;
            ev[1] = 32;
            w32(ev + 4, e.data[0]);
            w32(ev + 8, x->atom[A_XDND_STATUS]);
            w32(ev + 12, x->win);
            w32(ev + 16, 1); /* accept */
            w32(ev + 28, x->atom[A_XDND_ACTION_COPY]);
            send_event(x, e.data[0], 0, ev);
        } else if (e.atom == x->atom[A_XDND_DROP]) {
            xdnd_drop(x, e.data[0], e.data[2]);
        }
        break;
    case 34: load_keymap(x); break;
    default: break;
    }
}

/* handles every event received, in order: the queue holds the ones a reply was waited for
 * past (they came before what is still in the receive buffer), so it always goes first */
static void pump(x11 *x) {
    for (;;) {
        uint8_t m[32];
        if (x->evq_n > 0) {
            memcpy(m, x->evq[x->evq_head], 32);
            x->evq_head = (x->evq_head + 1) % EVQ;
            x->evq_n--;
            handle(x, m);
        } else if (x->in_len >= 32 && x->in_len >= message_len(x->in)) {
            size_t len = message_len(x->in);
            memcpy(m, x->in, 32);
            consume(x, len);
            if (m[0] == 0) {
                if (getenv("AUI_X11_DEBUG")) fprintf(stderr, "aui x11: error %d (opcode %d)\n", m[1], m[10]);
            } else if (m[0] != 1) {
                handle(x, m);
            }
        } else {
            break;
        }
    }
}

static float dpi_scale(x11 *x) {
    const char *env = getenv("AUI_SCALE");
    float s = 1.0f;
    char *rm;
    if (env && env[0]) {
        float v = (float)atof(env);
        if (v >= 1.0f && v <= 4.0f) return v;
    }
    rm = get_property(x, x->root, x->atom[A_RESOURCE_MANAGER], 0, NULL, NULL);
    if (rm) {
        const char *p = strstr(rm, "Xft.dpi:");
        if (p) {
            float dpi = (float)atof(p + 8);
            if (dpi >= 96.0f && dpi <= 384.0f) s = dpi / 96.0f;
        }
        free(rm);
    }
    return s;
}

int aui_run(aui_ctx *ctx, const aui_app *app) {
    x11 *x = &X;
    int w, h, i, rc = 0;
    if (!ctx || !app) return 1;
    memset(x, 0, sizeof *x);
    x->fd = -1;
    x->cursor = -1;
    x->edge_cursor = -1;
    x->ctx = ctx;
    x->app = app;
    ctx->decorated = app->decorated != 0;
    ctx->maximized = 0;
    if (connect_display(x, getenv("DISPLAY"))) {
        if (x->fd >= 0) close(x->fd);
        free(x->in);
        return 1;
    }
    if (load_keymap(x)) {
        fprintf(stderr, "aui: no keyboard mapping from the X server\n");
        rc = 1;
        goto done;
    }
    for (i = 0; i < A_COUNT; i++) x->atom[i] = intern(x, ATOM_NAMES[i]);
    x->scale = dpi_scale(x);
    w = (int)((float)(app->width > 0 ? app->width : 1100) * x->scale);
    h = (int)((float)(app->height > 0 ? app->height : 720) * x->scale);
    if (create_window(x, app->title ? app->title : "Acuens UI", w, h, app->decorated) || resize(x, w, h)) {
        rc = 1;
        goto done;
    }
    ctx->plat = x;
    ctx->clip_set = clip_set;
    ctx->clip_get = clip_get;
    /* the UI's vector cursors when the server speaks RENDER, else the cursor font */
    x->render = !app->system_cursors && render_init(x);
    build_cursors(x);
    x->need_frame = 1;
    while (!x->quit) {
        double wait = aui_next_frame(ctx);
        /* no sleeping on the socket while queued events wait; an animated cursor wakes the
         * loop at each sixtieth of a second for its next frame, a static window not at all */
        int timeout = x->need_frame || x->evq_n ? 0 : wait < 0 ? -1 : (int)(wait * 1000.0 + 0.999), r;
        if (x->anim_next) {
            int at = (int)((x->anim_next - aui_time()) * 1000.0 + 0.999);
            at = at < 0 ? 0 : at;
            if (timeout < 0 || at < timeout) timeout = at;
        }
        r = fill(x, timeout);
        if (r < 0) { /* the server went away */
            rc = 1;
            break;
        }
        pump(x);
        if (x->quit) break;
        wait = aui_next_frame(ctx);
        if (x->need_frame || (wait >= 0 && wait < 0.001)) {
            x->need_frame = 0;
            frame(x);
        }
        anim_step(x);
    }
done:
    ctx->clip_set = NULL;
    ctx->clip_get = NULL;
    ctx->plat = NULL;
    if (x->fd >= 0) close(x->fd);
    free(x->in);
    free(x->out);
    free(x->fb);
    free(x->keymap);
    free(x->clip);
    return rc;
}

#endif /* unix, not Apple */
