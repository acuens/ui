/*
 * aui_plat_win.c - the Windows shell: plain Win32. Per-Monitor DPI v2, a top-down 32 bpp DIB
 * section presented with BitBlt per dirty rectangle, an event driven loop (no frame, no CPU
 * while nothing changes), UTF-16 text input with surrogate pairs, IME composition with the
 * candidate window at the caret, clipboard and dropped files. Imports only KERNEL32, USER32,
 * GDI32, IMM32, SHELL32, DWMAPI and the C runtime.
 *
 * The window keeps WS_OVERLAPPEDWINDOW, so that snapping, Win+arrows, the taskbar animations,
 * Alt+Space and the DWM shadow and rounded corners stay the system's; without decorations
 * (the default) WM_NCCALCSIZE gives the whole window to the client area, the UI draws the
 * border, the title bar and its buttons, and WM_NCHITTEST answers from aui_window_hit, so
 * that moving, resizing and double-click to maximize are the system's own.
 *
 * Cursors are the UI's vector cursors (aui_cursor_raster) made into 32-bit alpha cursors
 * with CreateIconIndirect at the window's scale and theme: the ten static ones at once, the
 * 48 frames of progress or wait when first shown. WM_SETCURSOR sets them over the client area
 * and over every border and corner; a high-resolution waitable timer, waited on with the
 * frame timer, turns the animated ones at 60 frames a second, locked to the clock, without
 * drawing a frame of the window. aui_app.system_cursors keeps the system's.
 */
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>
#include <dwmapi.h>
#include <imm.h>
#include <psapi.h>
#include <shellapi.h>

#include <stdio.h>

#include "aui_internal.h"

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#define WM_AUI_WINDOW_ACTION (WM_APP + 1) /* wp: AUI_WIN_*, carried out outside a frame */

/* ------------------------------------------------------------------ strings */

static wchar_t *to_wide(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w;
    if (n <= 0) return NULL;
    w = malloc(sizeof(wchar_t) * (size_t)n);
    if (w && MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

static char *to_utf8(const wchar_t *w, int wlen) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, wlen, NULL, 0, NULL, NULL);
    char *s;
    if (n < 0) return NULL;
    s = malloc((size_t)n + 1);
    if (!s) return NULL;
    if (n) WideCharToMultiByte(CP_UTF8, 0, w, wlen, s, n, NULL, NULL);
    s[n] = 0;
    if (wlen < 0 && n > 0) s[n - 1] = 0;
    return s;
}

/* ------------------------------------------------------------------ files, time, memory */

int aui_plat_map(const char *path, aui_mapped *m) {
    wchar_t *w = to_wide(path);
    HANDLE f, map;
    LARGE_INTEGER sz;
    void *p;
    memset(m, 0, sizeof *m);
    if (!w) return -1;
    f = CreateFileW(w, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (f == INVALID_HANDLE_VALUE) return -1;
    if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 12 || sz.QuadPart > 0x40000000) {
        CloseHandle(f);
        return -1;
    }
    map = CreateFileMappingW(f, NULL, PAGE_READONLY, 0, 0, NULL);
    CloseHandle(f);
    if (!map) return -1;
    p = MapViewOfFile(map, FILE_MAP_READ, 0, 0, 0);
    CloseHandle(map); /* the view keeps the mapping alive */
    if (!p) return -1;
    m->data = p;
    m->size = (size_t)sz.QuadPart;
    m->h0 = p;
    return 0;
}

void aui_plat_unmap(aui_mapped *m) {
    if (m->h0) UnmapViewOfFile(m->h0);
    memset(m, 0, sizeof *m);
}

static int file_exists(const wchar_t *p) {
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

int aui_plat_font_candidates(int style, char (*paths)[AUI_PATH_MAX], int max) {
    static const wchar_t *ui[] = {L"LXGWWenKaiGBScreen.ttf", L"LXGWWenKaiScreen.ttf", L"LXGWWenKai-Regular.ttf",
                                  L"segoeui.ttf", L"msyh.ttc", L"seguiemj.ttf", NULL};
    static const wchar_t *mono[] = {L"LXGWWenKaiMonoGBScreen.ttf", L"LXGWWenKaiMonoScreen.ttf",
                                    L"LXGWWenKaiMono-Regular.ttf", L"consola.ttf", L"msyh.ttc", L"seguiemj.ttf", NULL};
    const wchar_t *const *names = style == AUI_FONT_MONO ? mono : ui;
    wchar_t dirs[3][MAX_PATH], full[MAX_PATH * 2];
    int nd = 0, n = 0, i, j;
    DWORD k;
    /* next to the program (portable fonts), the user's fonts, the system's fonts */
    k = GetModuleFileNameW(NULL, dirs[nd], MAX_PATH);
    if (k > 0 && k < MAX_PATH) {
        wchar_t *sl = wcsrchr(dirs[nd], L'\\');
        if (sl) {
            *sl = 0;
            nd++;
        }
    }
    k = GetEnvironmentVariableW(L"LOCALAPPDATA", dirs[nd], MAX_PATH);
    if (k > 0 && k < MAX_PATH - 32) {
        wcscat(dirs[nd], L"\\Microsoft\\Windows\\Fonts");
        nd++;
    }
    k = GetWindowsDirectoryW(dirs[nd], MAX_PATH);
    if (k > 0 && k < MAX_PATH - 8) {
        wcscat(dirs[nd], L"\\Fonts");
        nd++;
    }
    for (i = 0; names[i] && n < max; i++)
        for (j = 0; j < nd && n < max; j++) {
            char *u;
            _snwprintf(full, sizeof full / sizeof full[0], L"%ls\\%ls", dirs[j], names[i]);
            full[sizeof full / sizeof full[0] - 1] = 0;
            if (!file_exists(full)) continue;
            u = to_utf8(full, -1);
            if (u && strlen(u) < AUI_PATH_MAX) {
                memcpy(paths[n++], u, strlen(u) + 1);
                free(u);
                break; /* this name found: next name */
            }
            free(u);
        }
    return n;
}

double aui_time(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)freq.QuadPart;
}

BOOL WINAPI K32GetProcessMemoryInfo(HANDLE process, PPROCESS_MEMORY_COUNTERS counters, DWORD cb);

size_t aui_mem_rss(void) {
    PROCESS_MEMORY_COUNTERS pmc;
    memset(&pmc, 0, sizeof pmc);
    pmc.cb = sizeof pmc;
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc)) return 0;
    return (size_t)pmc.WorkingSetSize;
}

int aui_write_file(const char *path, const void *data, size_t n) {
    wchar_t *w = to_wide(path);
    HANDLE f;
    DWORD put = 0;
    BOOL ok;
    if (!w) return -1;
    f = CreateFileW(w, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(w);
    if (f == INVALID_HANDLE_VALUE || n > 0x7FFFFFFF) {
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        return -1;
    }
    ok = WriteFile(f, data, (DWORD)n, &put, NULL);
    CloseHandle(f);
    return ok && put == n ? 0 : -1;
}

int aui_make_dir(const char *path) {
    wchar_t *w = to_wide(path), *p;
    DWORD a;
    if (!w) return -1;
    for (p = w; *p; p++) { /* parents first */
        if ((*p == L'\\' || *p == L'/') && p > w && p[-1] != L':') {
            wchar_t c = *p;
            *p = 0;
            CreateDirectoryW(w, NULL);
            *p = c;
        }
    }
    CreateDirectoryW(w, NULL);
    a = GetFileAttributesW(w);
    free(w);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) ? 0 : -1;
}

const char *aui_platform_name(void) { return "windows"; }

void aui_main_args(int *argc, char ***argv) {
    int n = 0, i;
    LPWSTR *wa = CommandLineToArgvW(GetCommandLineW(), &n);
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    /* a GUI program started from a console has no standard handles: use the parent's console */
    if ((out == NULL || out == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        if (freopen("CONOUT$", "w", stdout)) setvbuf(stdout, NULL, _IONBF, 0);
        if (freopen("CONOUT$", "w", stderr)) setvbuf(stderr, NULL, _IONBF, 0);
        SetConsoleOutputCP(CP_UTF8);
    }
    if (wa && n > 0) {
        char **v = calloc((size_t)n + 1, sizeof(char *));
        if (v) {
            for (i = 0; i < n; i++) v[i] = to_utf8(wa[i], -1);
            *argc = n;
            *argv = v;
        }
        LocalFree(wa);
    }
}

/* ------------------------------------------------------------------ window */

typedef BOOL(WINAPI *dpi_ctx_fn)(HANDLE);
typedef UINT(WINAPI *dpi_win_fn)(HWND);
typedef UINT(WINAPI *dpi_sys_fn)(void);
typedef BOOL(WINAPI *adjust_dpi_fn)(LPRECT, DWORD, BOOL, DWORD, UINT);

typedef struct win {
    HWND hwnd;
    HDC mem;
    HBITMAP dib, old;
    uint8_t *bits;
    int w, h;
    float scale;
    aui_ctx *ctx;
    const aui_app *app;
    int need_frame, closing, rendered, frames, dark, ime_on, cursor;
    aui_irect ime_last;
    HANDLE timer;
    int timer_armed;
    int tracking;
    dpi_win_fn dpi_for_window;
    /* the UI's vector cursors as hardware cursors, for one size and theme; the frames of
     * PROGRESS and WAIT baked when first shown */
    HCURSOR cur[AUI_CURSOR_COUNT], anim[2][AUI_CURSOR_FRAMES];
    int cur_size, cur_dark, anim_idx, anim_built[2], anim_which, anim_armed;
    HANDLE anim_timer; /* the next frame of an animated cursor */
    double anim_t0;    /* when it began: frames follow the clock from there */
    /* AUI_CURSOR_DEBUG: what the cursors cost and what the animation timer did */
    int dbg, dbg_steps, dbg_set, dbg_frames, dbg_tick_frames, dbg_quiet, dbg_ngap;
    double dbg_first, dbg_last, dbg_input;
    float dbg_gap[256];
} win;

static win g_win;

static float window_scale(win *w) {
    UINT dpi = 96;
    if (w->dpi_for_window) dpi = w->dpi_for_window(w->hwnd);
    else {
        HDC dc = GetDC(NULL);
        dpi = (UINT)GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(NULL, dc);
    }
    return dpi ? (float)dpi / 96.0f : 1.0f;
}

static void set_dark_title(win *w, int dark) {
    BOOL on = dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(w->hwnd, 20, &on, sizeof on))) /* DWMWA_USE_IMMERSIVE_DARK_MODE */
        DwmSetWindowAttribute(w->hwnd, 19, &on, sizeof on);       /* Windows 10 before 20H1 */
    w->dark = dark;
}

static void make_dib(win *w, int cw, int ch) {
    BITMAPINFO bi;
    void *bits = NULL;
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;
    if (w->dib && cw == w->w && ch == w->h) return;
    if (w->dib) {
        SelectObject(w->mem, w->old);
        DeleteObject(w->dib);
        w->dib = NULL;
    }
    memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = cw;
    bi.bmiHeader.biHeight = -ch; /* top-down */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    w->dib = CreateDIBSection(w->mem, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!w->dib) {
        w->bits = NULL;
        return;
    }
    w->old = SelectObject(w->mem, w->dib);
    w->bits = bits;
    w->w = cw;
    w->h = ch;
    w->rendered = 0;
    aui_invalidate_all(w->ctx);
}

/* One vector cursor frame as a hardware cursor: the UI's rasterizer draws it premultiplied,
 * Windows composes cursors with straight alpha; a 32-bit top-down DIB with an alpha mask and
 * an empty monochrome mask make an alpha cursor. The bitmaps are copied by the system. */
static HCURSOR make_cursor(int c, int size, int dark, float phase) {
    BITMAPV5HEADER bi;
    HBITMAP color = NULL, mask = NULL;
    HCURSOR h = NULL;
    void *bits = NULL;
    uint8_t *px = malloc((size_t)size * (size_t)size * 4), *zero = calloc((size_t)((size + 15) / 16) * 2 * (size_t)size, 1);
    int i, hx = 0, hy = 0;
    if (px && zero) {
        aui_cursor_raster(c, size, dark, phase, AUI_PIX_BGRA8, px, &hx, &hy);
        for (i = 0; i < size * size; i++) {
            uint8_t *p = px + (size_t)i * 4;
            unsigned a = p[3], k;
            if (a && a < 255)
                for (k = 0; k < 3; k++) {
                    unsigned v = (p[k] * 255u + a / 2) / a;
                    p[k] = (uint8_t)(v > 255 ? 255 : v);
                }
        }
        memset(&bi, 0, sizeof bi);
        bi.bV5Size = sizeof bi;
        bi.bV5Width = size;
        bi.bV5Height = -size; /* top-down */
        bi.bV5Planes = 1;
        bi.bV5BitCount = 32;
        bi.bV5Compression = BI_BITFIELDS;
        bi.bV5RedMask = 0x00FF0000;
        bi.bV5GreenMask = 0x0000FF00;
        bi.bV5BlueMask = 0x000000FF;
        bi.bV5AlphaMask = 0xFF000000;
        color = CreateDIBSection(NULL, (BITMAPINFO *)&bi, DIB_RGB_COLORS, &bits, NULL, 0);
        mask = CreateBitmap(size, size, 1, 1, zero);
        if (color && bits && mask) {
            ICONINFO ii;
            memcpy(bits, px, (size_t)size * (size_t)size * 4);
            ii.fIcon = FALSE;
            ii.xHotspot = (DWORD)hx;
            ii.yHotspot = (DWORD)hy;
            ii.hbmMask = mask;
            ii.hbmColor = color;
            h = CreateIconIndirect(&ii);
        }
    }
    if (color) DeleteObject(color);
    if (mask) DeleteObject(mask);
    free(px);
    free(zero);
    return h;
}

static void free_cursors(HCURSOR *c, int n) {
    int i;
    for (i = 0; i < n; i++)
        if (c[i]) DestroyIcon(c[i]);
}

static int animated(int c) { return c == AUI_CURSOR_PROGRESS || c == AUI_CURSOR_WAIT; }
static const char *const ANIM_NAME[2] = {"PROGRESS", "WAIT"};

/* the 48 frames of PROGRESS (0) or WAIT (1), baked the first time one is shown */
static void ensure_anim(win *w, int which) {
    int f, failed = 0;
    double t0 = aui_time();
    if (w->anim_built[which] || w->app->system_cursors) return;
    for (f = 0; f < AUI_CURSOR_FRAMES; f++) {
        w->anim[which][f] = make_cursor(AUI_CURSOR_PROGRESS + which, w->cur_size, w->cur_dark, (float)f / AUI_CURSOR_FRAMES);
        failed += !w->anim[which][f];
    }
    w->anim_built[which] = 1;
    if (w->dbg)
        fprintf(stderr, "aui: %s: %d frames baked at %d px (%s) in %.2f ms, %d failed\n", ANIM_NAME[which], AUI_CURSOR_FRAMES,
                w->cur_size, w->cur_dark ? "dark" : "light", (aui_time() - t0) * 1000.0, failed);
}

/* the ten static cursors for the window's scale and theme; the animated frames are dropped
 * (baked again at once if one is on show); the old handles go once the new one is set */
static HCURSOR cursor_handle(win *w, int c);
static void build_cursors(win *w) {
    HCURSOR old[AUI_CURSOR_COUNT + 2 * AUI_CURSOR_FRAMES];
    int size = aui_cursor_size(w->scale), dark = aui_theme_get(w->ctx)->dark, c, failed = 0;
    double t0 = aui_time();
    if (w->app->system_cursors) return;
    memcpy(old, w->cur, sizeof w->cur);
    memcpy(old + AUI_CURSOR_COUNT, w->anim, sizeof w->anim);
    memset(w->anim, 0, sizeof w->anim);
    w->anim_built[0] = w->anim_built[1] = 0;
    for (c = 0; c < AUI_CURSOR_COUNT; c++) {
        w->cur[c] = animated(c) ? NULL : make_cursor(c, size, dark, 0);
        failed += !animated(c) && !w->cur[c];
    }
    w->cur_size = size;
    w->cur_dark = dark;
    if (w->dbg)
        fprintf(stderr, "aui: %d static vector cursors built at %d px (%s) in %.2f ms, %d failed\n", AUI_CURSOR_COUNT - 2, size,
                dark ? "dark" : "light", (aui_time() - t0) * 1000.0, failed);
    if (animated(w->cursor)) ensure_anim(w, w->cursor - AUI_CURSOR_PROGRESS);
    if (w->tracking) SetCursor(cursor_handle(w, w->cursor));
    free_cursors(old, AUI_CURSOR_COUNT + 2 * AUI_CURSOR_FRAMES);
}

static HCURSOR cursor_handle(win *w, int c) {
    LPCWSTR id = IDC_ARROW;
    if (!w->app->system_cursors && c >= 0 && c < AUI_CURSOR_COUNT) {
        HCURSOR h = c == AUI_CURSOR_PROGRESS ? w->anim[0][w->anim_idx] : c == AUI_CURSOR_WAIT ? w->anim[1][w->anim_idx] : w->cur[c];
        if (h) return h;
    }
    switch (c) {
    case AUI_CURSOR_IBEAM: id = IDC_IBEAM; break;
    case AUI_CURSOR_HRESIZE: id = IDC_SIZEWE; break;
    case AUI_CURSOR_HAND: id = IDC_HAND; break;
    case AUI_CURSOR_MOVE: id = IDC_SIZEALL; break;
    case AUI_CURSOR_VRESIZE: id = IDC_SIZENS; break;
    case AUI_CURSOR_NESW: id = IDC_SIZENESW; break;
    case AUI_CURSOR_NWSE: id = IDC_SIZENWSE; break;
    case AUI_CURSOR_CROSSHAIR: id = IDC_CROSS; break;
    case AUI_CURSOR_NOT_ALLOWED: id = IDC_NO; break;
    case AUI_CURSOR_PROGRESS: id = IDC_APPSTARTING; break;
    case AUI_CURSOR_WAIT: id = IDC_WAIT; break;
    default: break;
    }
    return LoadCursorW(NULL, id);
}

/* The animated cursors follow the clock: the frame is aui_cursor_anim_frame(now - anim_t0),
 * 60 a second. The timer is set a little past the next sixtieth of a second from anim_t0; a
 * late wake-up waits for the boundary after it, so frames are skipped, never made up in a
 * burst. It only swaps the cursor: no frame of the window is drawn. */
static void anim_arm(win *w) {
    double now = aui_time(), k = (double)(long long)((now - w->anim_t0) * 60.0) + 1.0;
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)((w->anim_t0 + k / 60.0 + 0.0002 - now) * 1e7) - 1;
    w->anim_armed = w->anim_timer && SetWaitableTimer(w->anim_timer, &due, 0, NULL, NULL, FALSE);
}

static void anim_report(win *w) {
    float g[256], t;
    int n = w->dbg_ngap, i, j;
    if (!w->dbg || !w->dbg_steps) return;
    for (i = 0; i < n; i++) { /* sorted, for the median */
        for (t = w->dbg_gap[i], j = i; j > 0 && g[j - 1] > t; j--) g[j] = g[j - 1];
        g[j] = t;
    }
    fprintf(stderr,
            "aui: %s turned %.3f s: %d frames by its timer, %d set on screen, gap median %.2f ms (min %.2f, max %.2f); "
            "%d window frames drawn meanwhile, %d without input\n",
            ANIM_NAME[w->anim_which], w->dbg_last - w->dbg_first, w->dbg_steps, w->dbg_set, n ? (double)g[n / 2] : 0.0,
            n ? (double)g[0] : 0.0, n ? (double)g[n - 1] : 0.0, w->frames - w->dbg_frames, w->dbg_quiet);
}

/* the cursor changed: an animated one bakes its frames if need be and starts the timer, any
 * other stops it */
static void cursor_anim(win *w) {
    int on = !w->app->system_cursors && animated(w->cursor), which = w->cursor - AUI_CURSOR_PROGRESS;
    if (on && (!w->anim_armed || which != w->anim_which)) {
        if (w->anim_armed) anim_report(w);
        else {
            w->anim_t0 = aui_time();
            w->anim_idx = 0;
        }
        ensure_anim(w, which);
        w->anim_which = which;
        w->dbg_steps = w->dbg_set = w->dbg_ngap = w->dbg_quiet = 0;
        if (!w->anim_armed) anim_arm(w);
    } else if (!on && w->anim_armed) {
        CancelWaitableTimer(w->anim_timer);
        w->anim_armed = 0;
        anim_report(w);
    }
}

/* the animation timer: the frame for this moment, on screen if the pointer is on the window */
static void anim_tick(win *w) {
    int idx;
    double now = aui_time();
    w->anim_armed = 0;
    if (w->app->system_cursors || !animated(w->cursor)) return;
    idx = aui_cursor_anim_frame(now - w->anim_t0);
    if (idx != w->anim_idx) {
        w->anim_idx = idx;
        if (w->tracking) {
            SetCursor(cursor_handle(w, w->cursor));
            w->dbg_set++;
        }
        if (!w->dbg_steps++) {
            w->dbg_first = now;
            w->dbg_frames = w->dbg_tick_frames = w->frames;
        } else if (w->dbg_ngap < 256) {
            w->dbg_gap[w->dbg_ngap++] = (float)((now - w->dbg_last) * 1000.0);
        }
        /* frames drawn since the last step with no mouse or key input just before them: the
         * animation must cause none */
        if (w->frames != w->dbg_tick_frames && now - w->dbg_input > 0.1) w->dbg_quiet += w->frames - w->dbg_tick_frames;
        w->dbg_tick_frames = w->frames;
        w->dbg_last = now;
    }
    anim_arm(w);
}

static void clip_set(void *p, const char *utf8) {
    win *w = p;
    wchar_t *ws = to_wide(utf8);
    size_t n;
    HGLOBAL g;
    if (!ws) return;
    n = (wcslen(ws) + 1) * sizeof(wchar_t);
    if (OpenClipboard(w->hwnd)) {
        EmptyClipboard();
        g = GlobalAlloc(GMEM_MOVEABLE, n);
        if (g) {
            void *d = GlobalLock(g);
            if (d) {
                memcpy(d, ws, n);
                GlobalUnlock(g);
                if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g);
            } else {
                GlobalFree(g);
            }
        }
        CloseClipboard();
    }
    free(ws);
}

static char *clip_get(void *p) {
    win *w = p;
    char *s = NULL;
    if (!OpenClipboard(w->hwnd)) return NULL;
    {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (h) {
            const wchar_t *ws = GlobalLock(h);
            if (ws) {
                s = to_utf8(ws, -1);
                GlobalUnlock(h);
            }
        }
    }
    CloseClipboard();
    return s;
}

static int mods_now(void) {
    int m = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= AUI_MOD_SHIFT;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= AUI_MOD_CTRL;
    if (GetKeyState(VK_MENU) & 0x8000) m |= AUI_MOD_ALT;
    if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) m |= AUI_MOD_SUPER;
    return m;
}

static int map_vk(WPARAM vk) {
    if (vk >= 'A' && vk <= 'Z') return AUI_KEY_A + (int)(vk - 'A');
    if (vk >= '0' && vk <= '9') return AUI_KEY_0 + (int)(vk - '0');
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return AUI_KEY_0 + (int)(vk - VK_NUMPAD0);
    if (vk >= VK_F1 && vk <= VK_F12) return AUI_KEY_F1 + (int)(vk - VK_F1);
    switch (vk) {
    case VK_LEFT: return AUI_KEY_LEFT;
    case VK_RIGHT: return AUI_KEY_RIGHT;
    case VK_UP: return AUI_KEY_UP;
    case VK_DOWN: return AUI_KEY_DOWN;
    case VK_HOME: return AUI_KEY_HOME;
    case VK_END: return AUI_KEY_END;
    case VK_PRIOR: return AUI_KEY_PAGEUP;
    case VK_NEXT: return AUI_KEY_PAGEDOWN;
    case VK_BACK: return AUI_KEY_BACKSPACE;
    case VK_DELETE: return AUI_KEY_DELETE;
    case VK_RETURN: return AUI_KEY_ENTER;
    case VK_ESCAPE: return AUI_KEY_ESCAPE;
    case VK_TAB: return AUI_KEY_TAB;
    case VK_SPACE: return AUI_KEY_SPACE;
    case VK_OEM_PLUS: case VK_ADD: return AUI_KEY_PLUS;
    case VK_OEM_MINUS: case VK_SUBTRACT: return AUI_KEY_MINUS;
    default: return 0;
    }
}

static void present(win *w, const aui_irect *r, int n) {
    HDC dc = GetDC(w->hwnd);
    int i;
    for (i = 0; i < n; i++) BitBlt(dc, r[i].x, r[i].y, r[i].w, r[i].h, w->mem, r[i].x, r[i].y, SRCCOPY);
    ReleaseDC(w->hwnd, dc);
}

static void update_ime(win *w) {
    aui_irect c;
    int want = aui_ime_rect(w->ctx, &c);
    if (want != w->ime_on) { /* the IME only where text can be typed */
        ImmAssociateContextEx(w->hwnd, NULL, want ? IACE_DEFAULT : 0);
        w->ime_on = want;
        memset(&w->ime_last, 0xFF, sizeof w->ime_last);
    }
    if (want && memcmp(&c, &w->ime_last, sizeof c)) {
        HIMC imc = ImmGetContext(w->hwnd);
        if (imc) {
            COMPOSITIONFORM cf;
            CANDIDATEFORM cand;
            cf.dwStyle = CFS_POINT;
            cf.ptCurrentPos.x = c.x;
            cf.ptCurrentPos.y = c.y;
            memset(&cf.rcArea, 0, sizeof cf.rcArea);
            ImmSetCompositionWindow(imc, &cf);
            cand.dwIndex = 0;
            cand.dwStyle = CFS_EXCLUDE;
            cand.ptCurrentPos.x = c.x;
            cand.ptCurrentPos.y = c.y + c.h;
            cand.rcArea.left = c.x;
            cand.rcArea.top = c.y;
            cand.rcArea.right = c.x + c.w;
            cand.rcArea.bottom = c.y + c.h;
            ImmSetCandidateWindow(imc, &cand);
            ImmReleaseContext(w->hwnd, imc);
        }
        w->ime_last = c;
    }
}

static void do_frame(win *w) {
    aui_target t;
    aui_irect rects[AUI_MAX_DIRTY];
    int n, action;
    if (!w->bits) return;
    aui_begin(w->ctx, w->w, w->h, w->scale, aui_time());
    if (w->app->frame) w->app->frame(w->ctx, w->app->user);
    aui_end(w->ctx);
    t.pixels = w->bits;
    t.w = w->w;
    t.h = w->h;
    t.stride = w->w * 4;
    t.format = AUI_PIX_BGRA8;
    n = aui_render(w->ctx, &t, rects, AUI_MAX_DIRTY);
    if (n) present(w, rects, n);
    w->rendered = 1;
    w->frames++;
    /* the system's title bar, if there is one, follows the theme */
    if (w->app->decorated && aui_theme_get(w->ctx)->dark != w->dark) set_dark_title(w, aui_theme_get(w->ctx)->dark);
    /* the cursors follow the theme */
    if (!w->app->system_cursors && aui_theme_get(w->ctx)->dark != w->cur_dark) build_cursors(w);
    if (aui_cursor(w->ctx) != w->cursor) {
        POINT p;
        RECT cr;
        w->cursor = aui_cursor(w->ctx);
        GetCursorPos(&p);
        ScreenToClient(w->hwnd, &p);
        GetClientRect(w->hwnd, &cr);
        cursor_anim(w); /* the frames of an animated cursor, before it is set */
        if (PtInRect(&cr, p) && GetForegroundWindow() == w->hwnd) SetCursor(cursor_handle(w, w->cursor));
    }
    update_ime(w);
    if (aui_quit_requested(w->ctx) || (w->app->exit_after_frames > 0 && w->frames >= w->app->exit_after_frames))
        PostMessageW(w->hwnd, WM_CLOSE, 0, 0);
    /* minimize, maximize, restore or close from the UI's own title bar buttons: posted, so
     * that the resulting WM_SIZE does not draw a frame inside this one */
    action = aui_ctx_take_window_action(w->ctx);
    if (action) PostMessageW(w->hwnd, WM_AUI_WINDOW_ACTION, (WPARAM)action, 0);
}

/* the work area of the window's monitor, for a maximized window without system frame */
static void fit_maximized(HWND h, RECT *r) {
    MONITORINFO mi;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi)) return;
    *r = mi.rcWork;
    /* an auto-hidden taskbar leaves the work area the whole monitor: keep its bottom pixel
     * free, or it could not be called up by the pointer any more */
    if (EqualRect(&mi.rcWork, &mi.rcMonitor)) r->bottom -= 1;
}

static LRESULT hit_test(win *w, HWND h, LPARAM lp) {
    POINT p;
    p.x = (short)LOWORD(lp);
    p.y = (short)HIWORD(lp);
    ScreenToClient(h, &p);
    switch (aui_window_hit(w->ctx, (float)p.x, (float)p.y)) {
    case AUI_HIT_CAPTION: return HTCAPTION;
    case AUI_HIT_LEFT: return HTLEFT;
    case AUI_HIT_RIGHT: return HTRIGHT;
    case AUI_HIT_TOP: return HTTOP;
    case AUI_HIT_BOTTOM: return HTBOTTOM;
    case AUI_HIT_TOPLEFT: return HTTOPLEFT;
    case AUI_HIT_TOPRIGHT: return HTTOPRIGHT;
    case AUI_HIT_BOTTOMLEFT: return HTBOTTOMLEFT;
    case AUI_HIT_BOTTOMRIGHT: return HTBOTTOMRIGHT;
    default: return HTCLIENT;
    }
}

static void ime_string(HWND h, DWORD kind, aui_ctx *ctx, int result) {
    HIMC imc = ImmGetContext(h);
    LONG bytes;
    if (!imc) return;
    bytes = ImmGetCompositionStringW(imc, kind, NULL, 0);
    if (bytes >= 0) {
        wchar_t *ws = malloc((size_t)bytes + sizeof(wchar_t));
        if (ws) {
            char *u;
            ImmGetCompositionStringW(imc, kind, ws, (DWORD)bytes);
            ws[bytes / (LONG)sizeof(wchar_t)] = 0;
            u = to_utf8(ws, -1);
            if (u) {
                if (result) {
                    aui_in_ime(ctx, "", 0);
                    if (u[0]) aui_in_text(ctx, u);
                } else {
                    /* caret inside the composition: UTF-16 units to UTF-8 bytes */
                    LONG cur = ImmGetCompositionStringW(imc, GCS_CURSORPOS, NULL, 0);
                    char *pre;
                    int cb = (int)strlen(u);
                    if (cur >= 0 && cur <= bytes / (LONG)sizeof(wchar_t)) {
                        pre = to_utf8(ws, (int)cur);
                        if (pre) {
                            cb = (int)strlen(pre);
                            free(pre);
                        }
                    }
                    aui_in_ime(ctx, u, cb);
                }
                free(u);
            }
            free(ws);
        }
    }
    ImmReleaseContext(h, imc);
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    win *w = &g_win;
    aui_ctx *ctx = w->ctx;
    if (w->dbg && ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) || msg == WM_MOUSELEAVE))
        w->dbg_input = aui_time(); /* AUI_CURSOR_DEBUG: frames right after input are the input's */
    switch (msg) {
    case WM_CLOSE:
        w->closing = 1;
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_NCCALCSIZE:
        if (w->app && !w->app->decorated) {
            /* the whole window is client area; maximized, exactly the monitor's work area,
             * not the system's frame-sized overhang past every screen edge */
            if (IsZoomed(h)) fit_maximized(h, (RECT *)lp); /* rgrc[0] is the first member */
            return 0;
        }
        break;
    case WM_NCACTIVATE:
        /* no system frame to repaint for the active or inactive state */
        if (w->app && !w->app->decorated && !IsIconic(h)) return TRUE;
        break;
    case WM_NCPAINT:
        if (w->app && !w->app->decorated) return 0;
        break;
    case WM_NCHITTEST:
        if (w->app && !w->app->decorated) return hit_test(w, h, lp);
        break;
    case WM_AUI_WINDOW_ACTION:
        switch ((int)wp) {
        case AUI_WIN_MINIMIZE: ShowWindow(h, SW_MINIMIZE); break;
        case AUI_WIN_MAXIMIZE: ShowWindow(h, SW_MAXIMIZE); break;
        case AUI_WIN_RESTORE: ShowWindow(h, SW_RESTORE); break;
        case AUI_WIN_CLOSE: PostMessageW(h, WM_CLOSE, 0, 0); break;
        default: break;
        }
        return 0;
    case WM_SIZE:
        if (wp == SIZE_MAXIMIZED || wp == SIZE_RESTORED) ctx->maximized = wp == SIZE_MAXIMIZED;
        if (wp != SIZE_MINIMIZED) {
            make_dib(w, LOWORD(lp), HIWORD(lp));
            w->need_frame = 1;
            if (w->bits) do_frame(w); /* live resize: draw now */
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        if (w->bits && !w->rendered) do_frame(w);
        if (w->bits)
            BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left, ps.rcPaint.bottom - ps.rcPaint.top,
                   w->mem, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)lp;
        w->scale = (float)LOWORD(wp) / 96.0f;
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        if (aui_cursor_size(w->scale) != w->cur_size) build_cursors(w); /* cursors at the new scale */
        aui_invalidate_all(ctx);
        w->need_frame = 1;
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        mm->ptMinTrackSize.x = (LONG)(640 * (w->scale > 0 ? w->scale : 1));
        mm->ptMinTrackSize.y = (LONG)(420 * (w->scale > 0 ? w->scale : 1));
        return 0;
    }
    case WM_SETCURSOR: { /* the whole window, edges and title bar included, shows the UI's cursors */
        int c = -1;
        switch (LOWORD(lp)) {
        case HTCLIENT: c = w->cursor; break;
        case HTCAPTION: c = AUI_CURSOR_ARROW; break;
        case HTLEFT: case HTRIGHT: c = AUI_CURSOR_HRESIZE; break;
        case HTTOP: case HTBOTTOM: c = AUI_CURSOR_VRESIZE; break;
        case HTTOPLEFT: case HTBOTTOMRIGHT: c = AUI_CURSOR_NWSE; break;
        case HTTOPRIGHT: case HTBOTTOMLEFT: c = AUI_CURSOR_NESW; break;
        default: break;
        }
        if (c >= 0 && (LOWORD(lp) == HTCLIENT || !w->app->system_cursors)) {
            /* an animated cursor turns on while the pointer moves: the frame for this moment */
            if (animated(c) && w->anim_armed) w->anim_idx = aui_cursor_anim_frame(aui_time() - w->anim_t0);
            SetCursor(cursor_handle(w, c));
            return TRUE;
        }
        break;
    }
    case WM_MOUSEMOVE:
        if (!w->tracking) {
            TRACKMOUSEEVENT tme;
            tme.cbSize = sizeof tme;
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = h;
            tme.dwHoverTime = 0;
            TrackMouseEvent(&tme);
            w->tracking = 1;
        }
        aui_in_mouse_move(ctx, (float)(short)LOWORD(lp), (float)(short)HIWORD(lp));
        w->need_frame = 1;
        return 0;
    case WM_MOUSELEAVE:
        w->tracking = 0;
        aui_in_mouse_leave(ctx);
        w->need_frame = 1;
        return 0;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: {
        int b = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) ? AUI_MOUSE_LEFT
                : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) ? AUI_MOUSE_RIGHT : AUI_MOUSE_MIDDLE;
        int down = msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN;
        aui_in_mouse_move(ctx, (float)(short)LOWORD(lp), (float)(short)HIWORD(lp));
        ctx->mods = mods_now();
        aui_in_mouse_button(ctx, b, down);
        if (down) SetCapture(h);
        else if (!(wp & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON))) ReleaseCapture();
        w->need_frame = 1;
        return 0;
    }
    case WM_MOUSEWHEEL:
        aui_in_wheel(ctx, 0, (float)(short)HIWORD(wp) / (float)WHEEL_DELTA);
        w->need_frame = 1;
        return 0;
    case WM_MOUSEHWHEEL:
        aui_in_wheel(ctx, (float)(short)HIWORD(wp) / (float)WHEEL_DELTA, 0);
        w->need_frame = 1;
        return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        int k = map_vk(wp), down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
        if (k) {
            aui_in_key(ctx, k, down, mods_now());
            w->need_frame = 1;
        }
        if (msg == WM_SYSKEYDOWN && wp == VK_F4) break; /* Alt+F4 */
        if (msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) break;
        return 0;
    }
    case WM_CHAR: {
        static wchar_t hi;
        wchar_t c = (wchar_t)wp, pair[3];
        char *u;
        if (c >= 0xD800 && c < 0xDC00) { /* first half of a surrogate pair */
            hi = c;
            return 0;
        }
        if (c < 0x20 || c == 0x7F) return 0;
        if (c >= 0xDC00 && c < 0xE000) {
            if (!hi) return 0;
            pair[0] = hi;
            pair[1] = c;
            pair[2] = 0;
        } else {
            pair[0] = c;
            pair[1] = 0;
        }
        hi = 0;
        u = to_utf8(pair, -1);
        if (u) {
            aui_in_text(ctx, u);
            free(u);
        }
        w->need_frame = 1;
        return 0;
    }
    case WM_IME_SETCONTEXT:
        lp &= ~(LPARAM)ISC_SHOWUICOMPOSITIONWINDOW; /* the composition is drawn by the text field */
        break;
    case WM_IME_STARTCOMPOSITION:
        w->need_frame = 1;
        return 0;
    case WM_IME_COMPOSITION:
        if (lp & GCS_RESULTSTR) ime_string(h, GCS_RESULTSTR, ctx, 1);
        if (lp & GCS_COMPSTR) ime_string(h, GCS_COMPSTR, ctx, 0);
        w->need_frame = 1;
        return 0;
    case WM_IME_ENDCOMPOSITION:
        aui_in_ime(ctx, "", 0);
        w->need_frame = 1;
        return 0;
    case WM_SETFOCUS: case WM_KILLFOCUS:
        aui_in_focus(ctx, msg == WM_SETFOCUS);
        w->need_frame = 1;
        return 0;
    case WM_DROPFILES: {
        HDROP d = (HDROP)wp;
        UINT n = DragQueryFileW(d, 0xFFFFFFFF, NULL, 0), i;
        char *paths[AUI_DROP_MAX];
        int k = 0;
        for (i = 0; i < n && k < AUI_DROP_MAX; i++) {
            UINT len = DragQueryFileW(d, i, NULL, 0);
            wchar_t *ws = malloc(sizeof(wchar_t) * (len + 1));
            if (!ws) continue;
            DragQueryFileW(d, i, ws, len + 1);
            paths[k] = to_utf8(ws, -1);
            free(ws);
            if (paths[k]) k++;
        }
        DragFinish(d);
        if (k) {
            aui_in_drop(ctx, (const char *const *)paths, k);
            if (w->app->on_drop_files) w->app->on_drop_files(ctx, w->app->user, (const char *const *)paths, k);
        }
        while (k > 0) free(paths[--k]);
        w->need_frame = 1;
        return 0;
    }
    default: break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* the window size for the app's logical size at a DPI: the client area, plus the system
 * frame when there is one */
static void outer_size(const aui_app *app, DWORD style, DWORD exstyle, UINT dpi, adjust_dpi_fn adjust, int *cx, int *cy) {
    RECT r;
    float s = dpi ? (float)dpi / 96.0f : 1.0f;
    r.left = r.top = 0;
    r.right = (LONG)((float)(app->width > 0 ? app->width : 1100) * s);
    r.bottom = (LONG)((float)(app->height > 0 ? app->height : 720) * s);
    if (app->decorated) {
        if (adjust) adjust(&r, style, FALSE, exstyle, dpi);
        else AdjustWindowRectEx(&r, style, FALSE, exstyle);
    }
    *cx = r.right - r.left;
    *cy = r.bottom - r.top;
}

int aui_run(aui_ctx *ctx, const aui_app *app) {
    win *w = &g_win;
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    WNDCLASSEXW wc;
    RECT r;
    DWORD style = WS_OVERLAPPEDWINDOW, exstyle = 0;
    UINT dpi = 96;
    wchar_t *title;
    dpi_ctx_fn set_ctx = NULL;
    dpi_sys_fn dpi_sys = NULL;
    adjust_dpi_fn adjust = NULL;
    MSG msg;
    int cx, cy;
    if (!ctx || !app) return 1;
    memset(w, 0, sizeof *w);
    w->ctx = ctx;
    w->app = app;
    w->ime_on = -1;
    ctx->decorated = app->decorated != 0;
    ctx->maximized = 0;
    ctx->plat = w;
    ctx->clip_set = clip_set;
    ctx->clip_get = clip_get;
    w->dbg = getenv("AUI_CURSOR_DEBUG") != NULL;
    /* Per-Monitor DPI v2 where it exists (Windows 10 1703+), system DPI before that */
    if (user32) {
        set_ctx = (dpi_ctx_fn)(void (*)(void))GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        w->dpi_for_window = (dpi_win_fn)(void (*)(void))GetProcAddress(user32, "GetDpiForWindow");
        dpi_sys = (dpi_sys_fn)(void (*)(void))GetProcAddress(user32, "GetDpiForSystem");
        adjust = (adjust_dpi_fn)(void (*)(void))GetProcAddress(user32, "AdjustWindowRectExForDpi");
    }
    if (!set_ctx || !set_ctx((HANDLE)(intptr_t)-4)) SetProcessDPIAware();
    if (dpi_sys) dpi = dpi_sys();
    else {
        HDC dc = GetDC(NULL);
        dpi = (UINT)GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(NULL, dc);
    }
    w->scale = dpi ? (float)dpi / 96.0f : 1.0f;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wc.lpszClassName = L"AcuensUI";
    /* a second aui_run in the same process finds the class still registered: fine */
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 1;
    outer_size(app, style, exstyle, dpi, adjust, &cx, &cy);
    title = to_wide(app->title ? app->title : "Acuens UI");
    w->mem = CreateCompatibleDC(NULL);
    w->hwnd = CreateWindowExW(exstyle, wc.lpszClassName, title ? title : L"Acuens UI", style, CW_USEDEFAULT, CW_USEDEFAULT,
                              cx, cy, NULL, NULL, wc.hInstance, NULL);
    free(title);
    if (!w->hwnd) {
        DeleteDC(w->mem);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }
    w->scale = window_scale(w);
    if (w->scale != (float)dpi / 96.0f) { /* opened on a monitor whose DPI is not the system's */
        int ncx, ncy;
        outer_size(app, style, exstyle, (UINT)(w->scale * 96.0f + 0.5f), adjust, &ncx, &ncy);
        SetWindowPos(w->hwnd, NULL, 0, 0, ncx, ncy, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (app->decorated) {
        set_dark_title(w, aui_theme_get(ctx)->dark);
    } else {
        /* the DWM shadow without a white strip, Windows 11's rounded corners (ignored by
         * Windows 10), and WM_NCCALCSIZE once more now that it answers for the frame */
        MARGINS m = {0, 0, 0, 1};
        int pref = 2; /* DWMWCP_ROUND */
        DwmExtendFrameIntoClientArea(w->hwnd, &m);
        DwmSetWindowAttribute(w->hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &pref, sizeof pref);
        SetWindowPos(w->hwnd, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    build_cursors(w); /* the static vector cursors, at the window's scale */
    DragAcceptFiles(w->hwnd, TRUE);
    w->timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!w->timer) w->timer = CreateWaitableTimerW(NULL, TRUE, NULL);
    w->anim_timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!w->anim_timer) w->anim_timer = CreateWaitableTimerW(NULL, FALSE, NULL);
    ShowWindow(w->hwnd, SW_SHOWDEFAULT);
    GetClientRect(w->hwnd, &r);
    make_dib(w, r.right - r.left, r.bottom - r.top);
    w->need_frame = 1;
    for (;;) {
        double wait;
        DWORD res;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) goto done;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (w->closing) break;
        if (w->need_frame) {
            w->need_frame = 0;
            do_frame(w);
            wait = aui_next_frame(ctx);
            if (wait >= 0 && w->timer) {
                LARGE_INTEGER due;
                due.QuadPart = -(LONGLONG)(wait * 1e7) - 1;
                w->timer_armed = SetWaitableTimer(w->timer, &due, 0, NULL, NULL, FALSE) != 0;
            } else if (w->timer_armed) {
                CancelWaitableTimer(w->timer);
                w->timer_armed = 0;
            }
            continue; /* input that arrived during the frame */
        }
        /* nothing to draw: sleep until a message, the frame timer or the cursor's next frame */
        {
            HANDLE hs[2];
            DWORD nh = 0, ft = 9, at = 9;
            if (w->timer_armed) hs[ft = nh++] = w->timer;
            if (w->anim_armed) hs[at = nh++] = w->anim_timer;
            res = MsgWaitForMultipleObjectsEx(nh, hs, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            if (res == WAIT_OBJECT_0 + ft) {
                w->timer_armed = 0;
                w->need_frame = 1;
            } else if (res == WAIT_OBJECT_0 + at) {
                anim_tick(w);
            }
        }
    }
done:
    if (w->timer) CloseHandle(w->timer);
    if (w->anim_armed) {
        CancelWaitableTimer(w->anim_timer);
        w->anim_armed = 0;
        anim_report(w);
    }
    if (w->anim_timer) CloseHandle(w->anim_timer);
    free_cursors(w->cur, AUI_CURSOR_COUNT); /* the window is gone: no cursor of ours is in use */
    free_cursors(&w->anim[0][0], 2 * AUI_CURSOR_FRAMES);
    if (w->dib) {
        SelectObject(w->mem, w->old);
        DeleteObject(w->dib);
    }
    DeleteDC(w->mem);
    while (PeekMessageW(&msg, NULL, WM_QUIT, WM_QUIT, PM_REMOVE)) {
    } /* nothing left over for a later aui_run */
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    ctx->plat = NULL;
    ctx->clip_set = NULL;
    ctx->clip_get = NULL;
    return 0;
}

#endif /* _WIN32 */
