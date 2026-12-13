# Acuens / ui

[中文](README_CN.md)

A vector micro UI in pure C99, written from scratch: its own TrueType rasterizer, its own
SIMD software renderer, its own window shells. It is the UI base of the Acuens desktop
tools (a process manager, an image viewer, a reader).

- **Five frozen primitives.** Widgets produce a flat display list of `CLIP`, `RECT`
  (SDF anti-aliased rounded rectangles with a 1 px stroke), `PATH` (anti-aliased polylines
  and polygons), `GLYPH` (from an A8 atlas) and `IMAGE` (RGBA8, scaled, rounded, tinted).
  The CPU backend draws them today; a GPU backend can draw the same list tomorrow
  ([architecture](docs/ARCHITECTURE.md)).
- **Its own fonts, none embedded.** `.ttf` and `.ttc` files of the system are memory-mapped
  and parsed here (cmap 4 and 12, simple and compound glyphs, collections by index or by
  family name), rasterized by analytic area coverage into a bounded atlas (1 to 4 MiB, LRU
  by bands). LXGW WenKai first; Segoe UI and Microsoft YaHei, DejaVu, SF and Menlo as
  fallbacks. Every read is bounds-checked; malformed fonts fail cleanly.
- **Colour emoji as vectors.** COLR (version 0, and the version 0 records every version 1
  font keeps) with CPAL: an emoji is drawn as its layers, ordinary outlines in palette
  colours or in the text's, through the same atlas and `GLYPH` commands (or `PATH` when
  large) — Segoe UI Emoji on Windows, Twemoji where installed. U+FE0F asks for colour,
  U+FE0E for plain text; variation selectors and joiners take no room. The last place of
  each font stack (five fonts) is kept for a colour font.
- **Multi-line rich text.** `aui_text_wrap` and `aui_text_measure` share one layout: lines
  break at `\n` and within a width between CJK characters, emoji and words (a Latin word
  stays whole unless it alone is too wide), closing punctuation never starts a line and
  opening punctuation never ends one. With `AUI_TEXT_RICH`, `**strong**` (an optical bold),
  `==highlight==` (a capsule behind, whole on every line it crosses) and `` `code` ``
  (monospace in a capsule), with `\*` `\=` `` \` `` `\\` escapes; an unclosed marker is text.
- **Fast and frugal.** Scalar reference, SSE2, AVX2 chosen at run time (never a global
  `-mavx2`) and NEON, bit-identical. Dirty rectangles from tile hashes: an unchanged frame
  costs no raster and no copy, a static window no CPU.
- **Widgets for tools.** Top bar and segmented tabs, buttons (primary, secondary, subtle,
  danger; hover, pressed, disabled, focus ring), badges, a virtual table for 100,000+ rows
  (sortable header, resizable columns, tree rows, smooth scrolling, draggable scroll bar,
  keyboard, context menu), a text field (UTF-8 by code point, selection, clipboard, IME
  composition with the candidate window at the caret), sparklines, an image viewport
  (10 %–1600 % around the pointer, mip levels, checkerboard), popup menus
  (danger and disabled items, right-aligned shortcut hints, keyboard), tooltips (a hover
  delay without polling: one wake-up, then no CPU while the pointer rests; quicker from one
  to the next; kept inside the window; shortcut hints), dropped files.
- **Its own icons and cursors, as vectors.** An SVG path engine in C99 (`M L H V C S Q T A Z`,
  absolute and relative, compact numbers and arc flags; curves and arcs flattened within
  0.1 pixel; malformed data ends the path where it breaks) draws 61 original icons on a
  24-unit grid (`aui_icon`, `aui_icon_name`) and any path of yours (`aui_svg_path`). The
  same engine draws 12 cursors — arrow, I-beam, hand, move, four resize directions,
  crosshair, not-allowed, progress and wait — as a dark body inside a thin light rim over a
  soft shadow (three box blurs, no `libm`), rasterized at the window's scale for the warm
  paper or ink-black theme and handed to the system as real hardware cursors (Win32 alpha
  cursors, X11 RENDER ARGB cursors, `NSCursor`). The ten static outlines are those of the
  mocu-xcursor theme (CC0 1.0, public domain).
  Progress and wait turn a fading clay comet through 48 frames, 60 a second locked to the
  clock, without drawing a frame of the window; their frames are made only when first
  shown. `aui_set_cursor` picks one; `aui_app.system_cursors = 1` keeps the system's.
- **The whole window is the UI's.** No system menu and, by default, no system frame: popup
  menus, tooltips, the 1-pixel window border, the title bar and its minimize, maximize and
  close buttons are drawn with the same five primitives on every platform. The application marks
  its title bar (`aui_window_drag_rect`) and the shells ask `aui_window_hit` what the
  pointer is on, so that moving, resizing from every edge and corner, double-click to
  maximize and snapping stay the system's own. `aui_app.decorated = 1` brings the system
  frame back.
- **Thin shells, system libraries only.** Win32 (Per-Monitor DPI v2, `WS_OVERLAPPEDWINDOW`
  with `WM_NCCALCSIZE` / `WM_NCHITTEST`, the DWM shadow and Windows 11 rounded corners, IME);
  X11 spoken over its socket in C99 (`_MOTIF_WM_HINTS`, `_NET_WM_MOVERESIZE`, `_NET_WM_STATE`;
  the Linux program links `libc.so.6` only, no libX11, no libm); Cocoa and CoreGraphics on
  macOS (Retina, a transparent title bar under a full-size view, the system's window drag).
- **The Acuens look.** Warm paper and ink-black themes, LXGW WenKai for text and numbers
  (tabular digits), the monospace face only for technical readouts.

## Build

```sh
./build.sh              # demo, tests, audit
./build.sh demo         # build/aui_demo (build/aui_demo.exe on Windows)
./build.sh test         # unit tests, malformed fonts, snapshots; on Linux ASan + UBSan and the X11 wire protocol
./build.sh demo-bench   # timings
./build.sh snapshot     # build/snapshots/*.png
./build.sh audit        # size, libraries, hardening, source rules, workflows, privacy
```

A C99 compiler: gcc or clang on Linux and macOS, MinGW-w64 gcc or clang (UCRT) on Windows from MSYS2
or Git Bash. Python 3.8+ (standard library only) for the tests and the audit. `build.sh`
runs under Bash 3.2 (macOS) to 5.x.

## The demo

`build/aui_demo` is one portable file under 256 KB:

- no arguments: the window, with four tabs — overview and table (live sparklines, a
  search field that filters 100,000 processes, the tree table, a context menu with a
  danger item and shortcut hints, dropped files), typography (sizes 11 to 32 px, tabular
  digits, a wrapped rich text paragraph with its measured size, a line of colour emoji, the
  fonts found and the atlas), the image viewport, and icons and cursors (the 61
  icons, each named in its tooltip; the 12 cursors on cards that put each one under the
  pointer); a theme switch and a switch that frames the redrawn regions in red; the top
  bar is the window's title bar, with the window's own minimize, maximize and close buttons;
- `--snapshot DIR`: eight PNG files rendered without a window (`demo-light.png`,
  `demo-dark.png`, `demo-type.png`, `demo-image.png`, `demo-menu.png`, the table's
  context menu, `demo-tooltip.png`, a title bar button's tooltip, and `demo-icons.png` and
  `demo-icons-dark.png`, the icons and cursors tab in both themes; 1280 × 800 at 1.5×);
- `--bench`: the 100,000-row table frame at 1920 × 1080, a dirty refresh, 1000 distinct
  Hanzi cold and from the atlas, SIMD against the scalar reference;
- `--selftest`: built-in checks; also `--font FILE`, `--mono FILE`, `--scale S`,
  `--tab N`, `--dark`, `--frames N`.

## Using it

```c
#include "acuens_ui.h"

static void frame(aui_ctx *ctx, void *user) {
    aui_vec2 size = aui_size(ctx);
    aui_rect all = {0, 0, size.x, size.y}, bar = aui_cut_top(&all, 52);
    aui_draw_rect(ctx, all, 0, aui_theme_get(ctx)->page, 0, 0);
    aui_text_box(ctx, aui_inset(bar, 16, 0), "你好，Acuens", 17, aui_theme_get(ctx)->ink, 0);
    if (aui_button(ctx, (aui_rect){16, 70, 120, 32}, "深色", AUI_BTN_PRIMARY, 0))
        aui_theme_set_dark(ctx, !aui_theme_get(ctx)->dark);
    (void)user;
}

int main(int argc, char **argv) {
    aui_ctx *ctx = aui_create();
    aui_app app = {"Hello", 640, 400, NULL, frame, NULL, 0};
    aui_main_args(&argc, &argv);
    aui_font_autodetect(ctx);
    return aui_run(ctx, &app);
}
```

Headless: `aui_begin`, your widgets, `aui_end`, then `aui_render` into any `aui_target`
(BGRA8 or RGBA8); `aui_cmds` gives the display list itself.

## Limits

- TrueType outlines only (CFF `.otf` fonts are skipped), no hinting, no kerning or OpenType
  shaping (an emoji ZWJ sequence shows its parts side by side); left-to-right text. Colour
  emoji from COLR outlines only: bitmap emoji (`sbix`, `CBDT`, such as Apple Color Emoji
  and the bitmap Noto Color Emoji) and the paint graphs of COLR version 1 are not drawn.
- Linux: local X11 sockets only (no TCP displays), no X input method (XIM), no `INCR`
  clipboard transfers; moving and resizing the frameless window need a window manager
  that speaks EWMH `_NET_WM_MOVERESIZE` (all the common ones do).
- macOS: Apple silicon builds are tested by CI; the binary is ad-hoc signed, not notarized.

## License

MIT, see [LICENSE](LICENSE). The ten static cursor outlines in `src/aui_cursor.c` are the
paths of the mocu-xcursor cursor theme, dedicated to
the public domain under CC0 1.0 Universal.
