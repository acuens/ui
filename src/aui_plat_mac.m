/*
 * aui_plat_mac.m - the macOS shell: a thin Cocoa and CoreGraphics layer. NSApplication,
 * NSWindow and one NSView that shows the BGRA frame buffer through a CGImage (no copy),
 * Retina through backingScaleFactor, keyboard, mouse, smooth scrolling, text input with
 * marked text (NSTextInputClient), the clipboard and dropped files. Popup menus are the UI's
 * own. Links system frameworks only. Built with -fobjc-arc and -mmacosx-version-min=12.0.
 *
 * Without decorations (the default) the window is titled but its title bar is transparent,
 * without a title and without the three buttons, and the view fills all of it: the native
 * rounded corners, shadow and edge resizing remain, the UI draws the title bar, and a press
 * on it (aui_window_hit) starts the system's window drag; a double click zooms.
 *
 * Cursors are the UI's vector cursors, rasterized at the backing scale into NSBitmapImageRep
 * images and made NSCursor objects: the ten static ones at once, the 48 frames of progress
 * or wait when first shown. An NSTimer in the common run loop modes (so that it runs during
 * a drag or a scroll too) turns them at 60 frames a second, locked to the clock, setting the
 * cursor only. aui_app.system_cursors keeps the system's cursors.
 */
#import <Cocoa/Cocoa.h>

#include <dirent.h>
#include <fcntl.h>
#include <mach/mach.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "aui_internal.h"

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

static const char *const UI_FONTS[] = {"LXGWWenKaiGBScreen.ttf", "LXGWWenKaiScreen.ttf", "LXGWWenKai-Regular.ttf",
                                       "SFNS.ttf", "Helvetica.ttc", "STHeiti Light.ttc", "Arial Unicode.ttf", NULL};
static const char *const MONO_FONTS[] = {"LXGWWenKaiMonoGBScreen.ttf", "LXGWWenKaiMonoScreen.ttf", "LXGWWenKaiMono-Regular.ttf",
                                         "SFNSMono.ttf", "Menlo.ttc", "STHeiti Light.ttc", "Arial Unicode.ttf", NULL};
#define FONT_NAMES 8

typedef struct font_walk {
    const char *const *names;
    char found[FONT_NAMES][AUI_PATH_MAX];
} font_walk;

static void walk(font_walk *fw, const char *dir, int depth) {
    DIR *d;
    struct dirent *e;
    if (depth > 4 || !(d = opendir(dir))) return;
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
    char dirs[5][AUI_PATH_MAX];
    const char *home = getenv("HOME");
    int nd = 0, i, n = 0;
    memset(&fw, 0, sizeof fw);
    fw.names = style == AUI_FONT_MONO ? MONO_FONTS : UI_FONTS;
    @autoreleasepool {
        NSString *exe = [[NSBundle mainBundle] executablePath];
        if (exe) snprintf(dirs[nd++], AUI_PATH_MAX, "%s", [[exe stringByDeletingLastPathComponent] fileSystemRepresentation]);
    }
    if (home && home[0]) snprintf(dirs[nd++], AUI_PATH_MAX, "%s/Library/Fonts", home);
    snprintf(dirs[nd++], AUI_PATH_MAX, "/Library/Fonts");
    snprintf(dirs[nd++], AUI_PATH_MAX, "/System/Library/Fonts");
    for (i = 0; i < nd; i++) walk(&fw, dirs[i], i == 0 ? 4 : 0); /* the program's directory: no subdirectories */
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
    mach_task_basic_info_data_t info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &count) != KERN_SUCCESS) return 0;
    return (size_t)info.resident_size;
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

const char *aui_platform_name(void) { return "macos"; }

/* ------------------------------------------------------------------ window */

@interface AuiView : NSView <NSTextInputClient>
- (void)frameNow;
@end

static aui_ctx *g_ctx;
static const aui_app *g_app;
static AuiView *g_view;
static NSWindow *g_window;
static uint8_t *g_fb;
static int g_w, g_h, g_frames, g_closing, g_dark = -1, g_cursor = -1;
static float g_scale = 1.0f;
static NSTimer *g_timer, *g_anim_timer;
/* the UI's vector cursors as NSCursors, for one scale and theme; the frames of PROGRESS and
 * WAIT made when first shown */
static NSCursor *g_cur[AUI_CURSOR_COUNT], *g_anim[2][AUI_CURSOR_FRAMES];
static int g_cur_size, g_cur_dark = -1, g_anim_idx, g_anim_built[2];
static double g_anim_t0; /* when the animated cursor began: its frames follow the clock */

/* one frame: the UI's rasterizer draws premultiplied RGBA, what an NSBitmapImageRep holds by
 * default; the image's size in points makes it sharp on the window's backing scale */
static NSCursor *make_cursor(int c, int size, int dark, float phase) {
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                                    pixelsWide:size
                                                                    pixelsHigh:size
                                                                 bitsPerSample:8
                                                               samplesPerPixel:4
                                                                      hasAlpha:YES
                                                                      isPlanar:NO
                                                                colorSpaceName:NSDeviceRGBColorSpace
                                                                   bytesPerRow:size * 4
                                                                  bitsPerPixel:32];
    NSImage *img;
    int hx = 0, hy = 0;
    if (!rep || ![rep bitmapData]) return nil;
    aui_cursor_raster(c, size, dark, phase, AUI_PIX_RGBA8, [rep bitmapData], &hx, &hy);
    img = [[NSImage alloc] initWithSize:NSMakeSize(size / g_scale, size / g_scale)];
    [img addRepresentation:rep];
    return [[NSCursor alloc] initWithImage:img hotSpot:NSMakePoint(hx / g_scale, hy / g_scale)];
}

static int animated(int c) { return c == AUI_CURSOR_PROGRESS || c == AUI_CURSOR_WAIT; }

/* the ten static cursors again when the scale or the theme changed; the animated frames are
 * dropped, made again when next shown */
static void build_cursors(void) {
    int size = aui_cursor_size(g_scale), dark = aui_theme_get(g_ctx)->dark, c, f;
    if (g_app->system_cursors || (size == g_cur_size && dark == g_cur_dark)) return;
    for (c = 0; c < AUI_CURSOR_COUNT; c++) g_cur[c] = animated(c) ? nil : make_cursor(c, size, dark, 0);
    for (c = 0; c < 2; c++) {
        for (f = 0; f < AUI_CURSOR_FRAMES; f++) g_anim[c][f] = nil;
        g_anim_built[c] = 0;
    }
    g_cur_size = size;
    g_cur_dark = dark;
    g_cursor = -1; /* set again from the new set */
}

/* the 48 frames of PROGRESS (0) or WAIT (1), made the first time one is shown */
static void ensure_anim(int which) {
    int f;
    if (g_app->system_cursors || g_anim_built[which]) return;
    for (f = 0; f < AUI_CURSOR_FRAMES; f++)
        g_anim[which][f] = make_cursor(AUI_CURSOR_PROGRESS + which, g_cur_size, g_cur_dark, (float)f / AUI_CURSOR_FRAMES);
    g_anim_built[which] = 1;
}

static NSCursor *cursor_for(int c) {
    if (!g_app->system_cursors && c >= 0 && c < AUI_CURSOR_COUNT) {
        NSCursor *k = c == AUI_CURSOR_PROGRESS ? g_anim[0][g_anim_idx] : c == AUI_CURSOR_WAIT ? g_anim[1][g_anim_idx] : g_cur[c];
        if (k) return k;
    }
    switch (c) {
    case AUI_CURSOR_IBEAM: return [NSCursor IBeamCursor];
    case AUI_CURSOR_HRESIZE: return [NSCursor resizeLeftRightCursor];
    case AUI_CURSOR_HAND: return [NSCursor pointingHandCursor];
    case AUI_CURSOR_MOVE: return [NSCursor closedHandCursor];
    case AUI_CURSOR_VRESIZE: return [NSCursor resizeUpDownCursor];
    case AUI_CURSOR_CROSSHAIR: return [NSCursor crosshairCursor];
    case AUI_CURSOR_NOT_ALLOWED: return [NSCursor operationNotAllowedCursor];
    default: return [NSCursor arrowCursor];
    }
}

static void clip_set(void *p, const char *utf8) {
    (void)p;
    @autoreleasepool {
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        [pb clearContents];
        [pb setString:[NSString stringWithUTF8String:utf8] forType:NSPasteboardTypeString];
    }
}

static char *clip_get(void *p) {
    char *r = NULL;
    (void)p;
    @autoreleasepool {
        NSString *s = [[NSPasteboard generalPasteboard] stringForType:NSPasteboardTypeString];
        const char *u = s ? [s UTF8String] : NULL;
        if (u) {
            size_t n = strlen(u);
            r = malloc(n + 1);
            if (r) memcpy(r, u, n + 1);
        }
    }
    return r;
}

static int mods_of(NSEventModifierFlags f) {
    return ((f & NSEventModifierFlagShift) ? AUI_MOD_SHIFT : 0) | ((f & NSEventModifierFlagCommand) ? AUI_MOD_CTRL : 0) |
           ((f & NSEventModifierFlagOption) ? AUI_MOD_ALT : 0) | ((f & NSEventModifierFlagControl) ? AUI_MOD_SUPER : 0);
}

static int map_key(NSEvent *e) {
    NSString *s;
    unichar c;
    switch ([e keyCode]) {
    case 0x7B: return AUI_KEY_LEFT;
    case 0x7C: return AUI_KEY_RIGHT;
    case 0x7D: return AUI_KEY_DOWN;
    case 0x7E: return AUI_KEY_UP;
    case 0x73: return AUI_KEY_HOME;
    case 0x77: return AUI_KEY_END;
    case 0x74: return AUI_KEY_PAGEUP;
    case 0x79: return AUI_KEY_PAGEDOWN;
    case 0x33: return AUI_KEY_BACKSPACE;
    case 0x75: return AUI_KEY_DELETE;
    case 0x24: case 0x4C: return AUI_KEY_ENTER;
    case 0x35: return AUI_KEY_ESCAPE;
    case 0x30: return AUI_KEY_TAB;
    case 0x31: return AUI_KEY_SPACE;
    case 0x7A: return AUI_KEY_F1;
    case 0x78: return AUI_KEY_F2;
    case 0x63: return AUI_KEY_F3;
    case 0x76: return AUI_KEY_F4;
    case 0x60: return AUI_KEY_F5;
    default: break;
    }
    s = [e charactersIgnoringModifiers];
    if ([s length] == 0) return 0;
    c = [[s lowercaseString] characterAtIndex:0];
    if (c >= 'a' && c <= 'z') return AUI_KEY_A + (int)(c - 'a');
    if (c >= '0' && c <= '9') return AUI_KEY_0 + (int)(c - '0');
    if (c == '+' || c == '=') return AUI_KEY_PLUS;
    if (c == '-') return AUI_KEY_MINUS;
    return 0;
}

@implementation AuiView {
    NSTrackingArea *_track;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return YES; } /* every pixel is drawn, opaque */
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
/* every press comes to the view, which decides by aui_window_hit what moves the window */
- (BOOL)mouseDownCanMoveWindow { return NO; }

- (void)updateTrackingAreas {
    if (_track) [self removeTrackingArea:_track];
    _track = [[NSTrackingArea alloc] initWithRect:NSZeroRect
                                          options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited |
                                                  NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect
                                            owner:self
                                         userInfo:nil];
    [self addTrackingArea:_track];
    [super updateTrackingAreas];
}

- (void)ensureBuffer {
    NSRect b = [self bounds];
    float s = (float)[[self window] backingScaleFactor];
    int w = (int)(b.size.width * s + 0.5), h = (int)(b.size.height * s + 0.5);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (g_fb && w == g_w && h == g_h && s == g_scale) return;
    free(g_fb);
    g_fb = calloc((size_t)w * (size_t)h, 4);
    g_w = g_fb ? w : 0;
    g_h = g_fb ? h : 0;
    g_scale = s > 0 ? s : 1.0f;
    aui_invalidate_all(g_ctx);
}

- (void)schedule {
    double wait = aui_next_frame(g_ctx);
    [g_timer invalidate];
    g_timer = nil;
    if (wait >= 0 && !g_closing)
        g_timer = [NSTimer scheduledTimerWithTimeInterval:wait
                                                  target:self
                                                selector:@selector(timerFired:)
                                                userInfo:nil
                                                 repeats:NO];
}

- (void)timerFired:(NSTimer *)t {
    (void)t;
    g_timer = nil;
    [self frameNow];
}

/* an animated cursor: its frames made if need be, the frame for this moment, and a timer 60
 * times a second in the common modes, which only sets the cursor (no frame is drawn); any
 * other cursor stops it */
- (void)animate {
    int on = !g_app->system_cursors && animated(g_cursor);
    if (on) {
        ensure_anim(g_cursor - AUI_CURSOR_PROGRESS);
        if (!g_anim_timer) {
            g_anim_t0 = aui_time();
            g_anim_timer = [NSTimer timerWithTimeInterval:1.0 / 60.0
                                                   target:self
                                                 selector:@selector(animTick:)
                                                 userInfo:nil
                                                  repeats:YES];
            [[NSRunLoop currentRunLoop] addTimer:g_anim_timer forMode:NSRunLoopCommonModes];
        }
        g_anim_idx = aui_cursor_anim_frame(aui_time() - g_anim_t0);
    } else if (g_anim_timer) {
        [g_anim_timer invalidate];
        g_anim_timer = nil;
    }
}

- (void)animTick:(NSTimer *)t {
    int idx = aui_cursor_anim_frame(aui_time() - g_anim_t0);
    (void)t;
    if (idx == g_anim_idx) return;
    g_anim_idx = idx;
    if (g_ctx->mouse_inside) [cursor_for(g_cursor) set];
}

- (void)frameNow {
    aui_target t;
    aui_irect rects[AUI_MAX_DIRTY];
    int n, i;
    if (g_closing || ![self window]) return;
    [self ensureBuffer];
    if (!g_fb) return;
    g_ctx->maximized = [g_window isZoomed] ? 1 : 0;
    aui_begin(g_ctx, g_w, g_h, g_scale, aui_time());
    if (g_app->frame) g_app->frame(g_ctx, g_app->user);
    aui_end(g_ctx);
    t.pixels = g_fb;
    t.w = g_w;
    t.h = g_h;
    t.stride = g_w * 4;
    t.format = AUI_PIX_BGRA8;
    n = aui_render(g_ctx, &t, rects, AUI_MAX_DIRTY);
    for (i = 0; i < n; i++)
        [self setNeedsDisplayInRect:NSMakeRect(rects[i].x / g_scale, rects[i].y / g_scale, rects[i].w / g_scale, rects[i].h / g_scale)];
    g_frames++;
    if (aui_theme_get(g_ctx)->dark != g_dark) {
        g_dark = aui_theme_get(g_ctx)->dark;
        [g_window setAppearance:[NSAppearance appearanceNamed:g_dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua]];
    }
    build_cursors(); /* nothing to do unless the scale or the theme changed */
    if (aui_cursor(g_ctx) != g_cursor) {
        g_cursor = aui_cursor(g_ctx);
        [self animate]; /* the frames of an animated cursor, before it is set */
        [cursor_for(g_cursor) set]; /* the window's own edges keep the system's resize cursors */
    }
    if (aui_ime_rect(g_ctx, NULL)) [[self inputContext] invalidateCharacterCoordinates];
    switch (aui_ctx_take_window_action(g_ctx)) { /* the UI's own title bar buttons */
    case AUI_WIN_MINIMIZE: [g_window miniaturize:nil]; break;
    case AUI_WIN_MAXIMIZE:
    case AUI_WIN_RESTORE: [g_window zoom:nil]; break;
    case AUI_WIN_CLOSE: [g_window performSelector:@selector(close) withObject:nil afterDelay:0]; return;
    default: break;
    }
    if (aui_quit_requested(g_ctx) || (g_app->exit_after_frames > 0 && g_frames >= g_app->exit_after_frames)) {
        [g_window performSelector:@selector(close) withObject:nil afterDelay:0];
        return;
    }
    [self schedule];
}

- (void)drawRect:(NSRect)dirty {
    CGContextRef cg = [[NSGraphicsContext currentContext] CGContext];
    CGColorSpaceRef cs;
    CGDataProviderRef dp;
    CGImageRef img;
    NSRect b = [self bounds];
    (void)dirty;
    if (!g_fb || !cg) return;
    cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    dp = CGDataProviderCreateWithData(NULL, g_fb, (size_t)g_w * (size_t)g_h * 4, NULL);
    img = CGImageCreate((size_t)g_w, (size_t)g_h, 8, 32, (size_t)g_w * 4, cs,
                        (CGBitmapInfo)kCGBitmapByteOrder32Little | (CGBitmapInfo)kCGImageAlphaNoneSkipFirst, dp, NULL, false,
                        kCGRenderingIntentDefault);
    if (img) {
        CGContextSaveGState(cg);
        CGContextSetInterpolationQuality(cg, kCGInterpolationNone);
        CGContextTranslateCTM(cg, 0, b.size.height); /* the view is flipped, the image is not */
        CGContextScaleCTM(cg, 1, -1);
        CGContextDrawImage(cg, CGRectMake(0, 0, b.size.width, b.size.height), img);
        CGContextRestoreGState(cg);
        CGImageRelease(img);
    }
    CGDataProviderRelease(dp);
    CGColorSpaceRelease(cs);
}

- (void)setFrameSize:(NSSize)size {
    [super setFrameSize:size];
    [self ensureBuffer];
    [self frameNow];
    [self setNeedsDisplay:YES];
}

- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    [self ensureBuffer];
    [self frameNow];
    [self setNeedsDisplay:YES];
}

/* ---- mouse */

- (void)pointer:(NSEvent *)e {
    NSPoint p = [self convertPoint:[e locationInWindow] fromView:nil];
    aui_in_mouse_move(g_ctx, (float)p.x * g_scale, (float)p.y * g_scale);
    g_ctx->mods = mods_of([e modifierFlags]);
}

- (void)button:(NSEvent *)e which:(int)b down:(int)down {
    [self pointer:e];
    aui_in_mouse_button(g_ctx, b, down);
    [self frameNow];
}

- (void)mouseMoved:(NSEvent *)e { [self pointer:e]; [self frameNow]; }
- (void)mouseDragged:(NSEvent *)e { [self pointer:e]; [self frameNow]; }
- (void)rightMouseDragged:(NSEvent *)e { [self pointer:e]; [self frameNow]; }
- (void)mouseExited:(NSEvent *)e { (void)e; aui_in_mouse_leave(g_ctx); [self frameNow]; }
- (void)mouseDown:(NSEvent *)e {
    NSPoint p = [self convertPoint:[e locationInWindow] fromView:nil];
    /* the UI's title bar: the system's own window drag, and zoom on a double click */
    if (aui_window_hit(g_ctx, (float)p.x * g_scale, (float)p.y * g_scale) == AUI_HIT_CAPTION) {
        if ([e clickCount] >= 2) [g_window zoom:nil];
        else [g_window performWindowDragWithEvent:e];
        return;
    }
    [self button:e which:AUI_MOUSE_LEFT down:1];
}
- (void)mouseUp:(NSEvent *)e { [self button:e which:AUI_MOUSE_LEFT down:0]; }
- (void)rightMouseDown:(NSEvent *)e { [self button:e which:AUI_MOUSE_RIGHT down:1]; }
- (void)rightMouseUp:(NSEvent *)e { [self button:e which:AUI_MOUSE_RIGHT down:0]; }
- (void)otherMouseDown:(NSEvent *)e { [self button:e which:AUI_MOUSE_MIDDLE down:1]; }
- (void)otherMouseUp:(NSEvent *)e { [self button:e which:AUI_MOUSE_MIDDLE down:0]; }

- (void)scrollWheel:(NSEvent *)e {
    float dx = (float)[e scrollingDeltaX], dy = (float)[e scrollingDeltaY];
    if ([e hasPreciseScrollingDeltas]) { /* trackpads: points, about 24 to a notch */
        dx /= 24.0f;
        dy /= 24.0f;
    }
    [self pointer:e];
    aui_in_wheel(g_ctx, dx, dy);
    [self frameNow];
}

/* ---- keyboard and text */

- (void)keyDown:(NSEvent *)e {
    int k = map_key(e), mods = mods_of([e modifierFlags]);
    if (k) aui_in_key(g_ctx, k, 1, mods);
    if (!(mods & (AUI_MOD_CTRL | AUI_MOD_SUPER))) [self interpretKeyEvents:@[ e ]];
    [self frameNow];
}

- (void)keyUp:(NSEvent *)e {
    int k = map_key(e);
    if (k) aui_in_key(g_ctx, k, 0, mods_of([e modifierFlags]));
}

static NSString *plain(id s) { return [s isKindOfClass:[NSAttributedString class]] ? [(NSAttributedString *)s string] : (NSString *)s; }

- (void)insertText:(id)s replacementRange:(NSRange)r {
    const char *u = [plain(s) UTF8String];
    (void)r;
    aui_in_ime(g_ctx, "", 0);
    if (u && u[0]) aui_in_text(g_ctx, u);
}

- (void)setMarkedText:(id)s selectedRange:(NSRange)sel replacementRange:(NSRange)r {
    NSString *t = plain(s);
    NSUInteger at = sel.location <= [t length] ? sel.location : [t length];
    const char *u = [t UTF8String], *pre = [[t substringToIndex:at] UTF8String];
    (void)r;
    aui_in_ime(g_ctx, u ? u : "", pre ? (int)strlen(pre) : 0);
    [self frameNow];
}

- (void)unmarkText { aui_in_ime(g_ctx, "", 0); }
- (NSRange)selectedRange { return NSMakeRange(0, 0); }
- (NSRange)markedRange { return g_ctx->ime[0] ? NSMakeRange(0, strlen(g_ctx->ime)) : NSMakeRange(NSNotFound, 0); }
- (BOOL)hasMarkedText { return g_ctx->ime[0] != 0; }
- (NSArray<NSAttributedStringKey> *)validAttributesForMarkedText { return @[]; }
- (void)doCommandBySelector:(SEL)sel { (void)sel; /* keys are handled by keyDown: */ }

- (NSAttributedString *)attributedSubstringForProposedRange:(NSRange)r actualRange:(NSRangePointer)actual {
    (void)r;
    (void)actual;
    return nil;
}

- (NSUInteger)characterIndexForPoint:(NSPoint)p {
    (void)p;
    return NSNotFound;
}

/* the caret of the focused field, so that the input method puts its candidates there */
- (NSRect)firstRectForCharacterRange:(NSRange)r actualRange:(NSRangePointer)actual {
    aui_irect c;
    NSRect v;
    (void)r;
    (void)actual;
    if (!aui_ime_rect(g_ctx, &c)) return NSZeroRect;
    v = NSMakeRect(c.x / g_scale, c.y / g_scale, c.w / g_scale, c.h / g_scale);
    return [[self window] convertRectToScreen:[self convertRect:v toView:nil]];
}

/* ---- dropped files */

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info {
    (void)info;
    return NSDragOperationCopy;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)info {
    NSArray *urls = [[info draggingPasteboard] readObjectsForClasses:@[ [NSURL class] ]
                                                             options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}];
    const char *paths[AUI_DROP_MAX];
    int n = 0;
    for (NSURL *u in urls) {
        if (n >= AUI_DROP_MAX) break;
        paths[n++] = [u fileSystemRepresentation];
    }
    if (n) {
        aui_in_drop(g_ctx, paths, n);
        if (g_app->on_drop_files) g_app->on_drop_files(g_ctx, g_app->user, paths, n);
        [self frameNow];
    }
    return n > 0;
}

@end

@interface AuiDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate>
@end

@implementation AuiDelegate
- (void)windowWillClose:(NSNotification *)n {
    (void)n;
    g_closing = 1;
    [g_timer invalidate];
    g_timer = nil;
    [g_anim_timer invalidate];
    g_anim_timer = nil;
    [NSApp stop:nil];
    /* stop: takes effect after the next event */
    [NSApp postEvent:[NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                        location:NSZeroPoint
                                   modifierFlags:0
                                       timestamp:0
                                    windowNumber:0
                                         context:nil
                                         subtype:0
                                           data1:0
                                           data2:0]
             atStart:YES];
}
- (void)windowDidBecomeKey:(NSNotification *)n { (void)n; aui_in_focus(g_ctx, 1); [g_view frameNow]; }
- (void)windowDidResignKey:(NSNotification *)n { (void)n; aui_in_focus(g_ctx, 0); [g_view frameNow]; }
@end

int aui_run(aui_ctx *ctx, const aui_app *app) {
    if (!ctx || !app) return 1;
    @autoreleasepool {
        AuiDelegate *del;
        NSMenu *bar, *appmenu;
        NSMenuItem *item;
        NSRect r;
        NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable |
                                  NSWindowStyleMaskResizable;
        g_ctx = ctx;
        g_app = app;
        g_frames = 0;
        g_closing = 0;
        ctx->decorated = app->decorated != 0;
        ctx->maximized = 0;
        if (!app->decorated) style |= NSWindowStyleMaskFullSizeContentView;
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        del = [[AuiDelegate alloc] init];
        [NSApp setDelegate:del];
        bar = [[NSMenu alloc] init]; /* Quit with Command-Q */
        item = [[NSMenuItem alloc] init];
        [bar addItem:item];
        appmenu = [[NSMenu alloc] init];
        [appmenu addItemWithTitle:@"Quit" action:@selector(terminate:) keyEquivalent:@"q"];
        [item setSubmenu:appmenu];
        [NSApp setMainMenu:bar];
        r = NSMakeRect(0, 0, app->width > 0 ? app->width : 1100, app->height > 0 ? app->height : 720);
        g_window = [[NSWindow alloc] initWithContentRect:r styleMask:style backing:NSBackingStoreBuffered defer:NO];
        [g_window setReleasedWhenClosed:NO];
        [g_window setTitle:[NSString stringWithUTF8String:app->title ? app->title : "Acuens UI"]];
        if (!app->decorated) { /* the view fills the window; the title bar is the UI's */
            [g_window setTitleVisibility:NSWindowTitleHidden];
            [g_window setTitlebarAppearsTransparent:YES];
            [[g_window standardWindowButton:NSWindowCloseButton] setHidden:YES];
            [[g_window standardWindowButton:NSWindowMiniaturizeButton] setHidden:YES];
            [[g_window standardWindowButton:NSWindowZoomButton] setHidden:YES];
            /* the frame is the app's size: no title bar height on top of it any more */
            [g_window setFrame:NSMakeRect([g_window frame].origin.x, [g_window frame].origin.y, r.size.width, r.size.height)
                       display:NO];
        }
        [g_window setContentMinSize:NSMakeSize(640, 420)];
        [g_window setDelegate:del];
        g_view = [[AuiView alloc] initWithFrame:r];
        [g_view registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
        [g_window setContentView:g_view];
        [g_window makeFirstResponder:g_view];
        [g_window center];
        [g_window makeKeyAndOrderFront:nil];
        ctx->plat = (__bridge void *)g_view;
        ctx->clip_set = clip_set;
        ctx->clip_get = clip_get;
        [NSApp activateIgnoringOtherApps:YES];
        [g_view frameNow];
        [NSApp run];
        [g_timer invalidate];
        g_timer = nil;
        [g_anim_timer invalidate];
        g_anim_timer = nil;
        {
            int c, f;
            for (c = 0; c < AUI_CURSOR_COUNT; c++) g_cur[c] = nil;
            for (c = 0; c < 2; c++) {
                for (f = 0; f < AUI_CURSOR_FRAMES; f++) g_anim[c][f] = nil;
                g_anim_built[c] = 0;
            }
            g_cur_size = 0;
            g_cur_dark = -1;
            g_cursor = -1;
        }
        ctx->plat = NULL;
        ctx->clip_set = NULL;
        ctx->clip_get = NULL;
        g_view = nil;
        g_window = nil;
        free(g_fb);
        g_fb = NULL;
        g_w = g_h = 0;
    }
    return 0;
}
