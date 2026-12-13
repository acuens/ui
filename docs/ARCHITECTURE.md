# Acuens UI architecture

Acuens UI is a C99 immediate-mode UI whose widgets never touch a pixel. Every frame they
append to a flat display list of five frozen primitives; a backend turns the changed parts
of that list into pixels. Version 1.0 ships one backend, a CPU rasterizer with SIMD
kernels; a GPU backend can consume the same list without any change to the widgets.

```text
application  ──  aui_button, aui_vtable, aui_input, aui_sparkline, aui_imageview, aui_icon …   (aui_ui.c)
                       │  logical units × scale, theme, text layout, fonts (aui_ttf.c)
                       ▼
display list  ──  CLIP · RECT · PATH · GLYPH · IMAGE   (aui_cmd.c: plain values, no handles)
                       │  tile hashes against the previous frame → dirty rectangles
                       ▼
backend       ──  CPU rasterizer: scalar reference, SSE2, AVX2 (run time), NEON   (aui_rast.c)
                       │  BGRA8 or RGBA8 frame, only the dirty rectangles written
                       ▼
shell         ──  Win32 DIB + BitBlt · X11 PutImage over a socket · Cocoa CGImage
```

## 1. The display list

`aui_cmd_list` holds an array of `aui_cmd` (a type and a union) and a pool of points for the
paths. Commands are zeroed before they are filled, carry no pointer except an image's pixel
pointer, and are consumed in order. All coordinates are physical pixels, `float` unless
stated; pixel `(x, y)` covers `[x, x + 1) × [y, y + 1)` and is sampled at its centre
`(x + 0.5, y + 0.5)`. Colours are `0xRRGGBBAA` with straight alpha; the rasterizer
premultiplies them once per command. Blending is source-over with exact rounding
(`div255(v) = (v + 128 + ((v + 128) >> 8)) >> 8`).

| Primitive | Fields | Meaning |
| --- | --- | --- |
| `AUI_CMD_CLIP` | `x, y, w, h` (integers) | Every following command is clipped to this rectangle (intersected with the target) until the next `CLIP`. The list starts with the whole target. |
| `AUI_CMD_RECT` | `x, y, w, h`, `r[4]` (tl, tr, br, bl), `fill`, `stroke`, `stroke_w` | Rounded rectangle. Coverage from the signed distance `d` of the rounded box at each pixel centre: `outer = clamp(0.5 − d)`, `inner = clamp(0.5 − d − stroke_w)`; the fill takes `inner` (or `outer` without a stroke), the stroke `outer − inner`, both blended in one step. The stroke lies inside the rectangle. Radii are clamped to half the shorter side. |
| `AUI_CMD_PATH` | `pts_off, pts_len`, `width`, `color`, `flags` | A polyline from the point pool. A point whose `x` is `AUI_PATH_MOVE` starts a new subpath. `FILL`: every subpath closed, non-zero winding (clamped), analytic area coverage. `STROKE`: round-capped segments of the given width, coverage `clamp(width/2 + 0.5 − distance)` combined by maximum, so joins never darken. `CLOSED` adds the closing segment to the stroke. |
| `AUI_CMD_GLYPH` | `x, y` (integers), `u, v, w, h`, `color`, `gen` | Copies a `w × h` rectangle of the A8 atlas at `(u, v)` to `(x, y)` as coverage of `color`. `gen` is the content version of that atlas rectangle: it changes when the atlas reuses the place for another glyph. |
| `AUI_CMD_IMAGE` | `x, y, w, h`, `sx, sy, sw, sh`, `pixels, img_w, img_h, stride`, `gen`, `radius`, `tint`, `filter`, `flags` | Maps the source rectangle onto the destination: pixel centre `px` samples `u = sx + (px − x) · sw / w` (16.16 fixed point). `NEAREST` takes the source pixel under `u`; `BILINEAR` blends the four around `u − 0.5` with 7-bit weights, premultiplied, clamped to the edge. `REPEAT` wraps the coordinates. `radius` rounds the destination's corners (same SDF as `RECT`); `tint` multiplies every pixel; `gen` must change when the pixels do. |

Bounds are known from the fields alone (paths: their points plus half the width), so a
backend can cull, bin or batch without executing anything.

## 2. The CPU rasterizer

Every pixel written is a pure function of its coordinates and of the command (and, for
filled paths, of the left edge of the command's accumulation, which the command and its
clip fix). No value is carried incrementally across a span. Hence:

* drawing the frame as any set of disjoint rectangles writes exactly the bytes a full
  draw would (`test_core` checks random partitions at every SIMD level);
* pixels outside a dirty rectangle are never written.

Kernels (`aui_kernels`): opaque fill, constant blend, blend through an A8 mask, the
rectangle's fill + stroke blend, premultiplied source blend, the rounded-box SDF of a row,
and a bilinear row. Each exists as the scalar C99 reference and as SSE2 (x86-64 baseline),
AVX2 (compiled per function with `__attribute__((target("avx2")))`, chosen at run time with
CPUID and XGETBV; there is no global `-mavx2`) and NEON (AArch64). The SIMD versions run
the same integer operations and the same float operations in the same order (no FMA
contraction: `-ffp-contract=off`), so they agree with the reference to the bit; the tests
allow 1 LSB. `AUI_SIMD=scalar|sse2|avx2|neon` caps the level.

Interior spans of rectangles are plain fills or constant blends; only the edge and corner
pixels go through the SDF row kernel. Square roots use `sqrtss` / `fsqrt` (or Newton steps
in the pure C99 build): the Linux program needs no `libm`.

### SVG paths, icons and cursors

`aui_svg.c` turns SVG path data into `PATH` commands; nothing new reaches the backend.
The parser takes every command of the path grammar (`M L H V C S Q T A Z`, absolute and
relative, implicit repeats, `S` and `T` reflecting the previous control point), numbers
written compactly (`10-5`, `.5.5`, `1e-3`) and arc flags written as single digits
(`a2 2 0 014 0`), without `strtod` (so without the locale). A cubic becomes
`ceil(sqrt(0.75 · M / tol))` segments, a quadratic `ceil(sqrt(0.25 · M / tol))` (`M` the
largest second difference of the control points, at most 32 segments), an arc is
converted to its centre form (SVG F.6.5, radii scaled up when they cannot reach the end
point) and split into steps of `2 · sqrt(2 · tol / r)` radians: with `tol = 0.1` pixel the
polyline stays within 0.1 pixel of the curve. `Z` is emitted as an explicit closing point,
so a stroke closes exactly the subpaths that asked for it. Data that breaks the grammar,
numbers past ±10⁶, a path not starting with a moveto, or a 4097th point end the path
where it is; the points kept are drawn. `aui_atan2f` (a polynomial, |error| < 10⁻⁶) keeps
the Linux program free of `libm`.

The 61 icons are one table of names and paths (one string, no pointer to relocate) on a
24-unit grid inside a 2-unit margin, stroked with round caps and joins; a part prefixed by
`#` is filled and stroked, by `*` filled. The stroke grows with the icon (1.5 logical
pixels on a 16-pixel icon, 1.8 on a 24-pixel one). Minimize, maximize and restore are not in the table: they stay on whole pixels.

`aui_cursor.c` draws 12 cursors on a 32-unit canvas, and `aui_cursor_raster` renders one at
`size = clamp(round(32 · scale), 32, 96)` pixels (32, 48, 64, 96 at 1×, 1.5×, 2×, 3×) for
the warm paper or the ink-black theme into a premultiplied BGRA8 or RGBA8 buffer, with its
hotspot (the pixel holding the tip, the fingertip or the centre). The ten static outlines
are the SVG paths of mocu-xcursor (CC0 1.0), on its 24-unit grid, placed and scaled on the
canvas. Each is drawn in two passes: the rim colour filled and stroked at twice the rim's
width (1.05 units on paper, 1.15 on ink), so that exactly the rim shows outside the shape,
then the body colour filled over it — the stroke never eats into the shape. Then a soft
shadow: the alpha, moved by (1, 1.8) units, blurred by three sliding box averages each way
(radius 1.25 units, close to a Gaussian, integers only), black at 36 % on paper and 56 % on
ink, put under the cursor (only alpha grows, so the colours stay clean).

Progress and wait take a phase in `[0, 1)`: a dark badge with a light rim, and on it a clay
comet computed per pixel — coverage from the distance to the ring (one pixel of
anti-aliasing), a tail fading as the square of the angle behind the head over 300°, a round
head, source-over. 48 phases make a turn of 0.8 s with no jump from the last to the first;
`aui_cursor_anim_frame(seconds)` gives the frame for a time since the animation began, so
the cursor turns at 60 frames a second locked to the clock, whatever the timer's jitter.

The shells make hardware cursors of these pixels: the ten static ones at once (and again
when the scale or the theme changes), the 48 frames of progress or wait the first time it
is shown; `aui_cursor` (or `aui_set_cursor` from a widget or the application) says which
one the frame wants. A turning cursor costs a timer every sixtieth of a second and a cursor
change, never a frame of the window. `aui_app.system_cursors = 1` keeps the system's cursors.

## 3. Fonts

`aui_ttf.c` reads `.ttf` and `.ttc` files from the system (memory-mapped, never copied):
the table directory, `head`, `maxp`, `hhea`, `hmtx`, `loca` (16 and 32 bit), `glyf`, `cmap`
formats 4 and 12, `name` (family names in UTF-16BE or Mac Roman) and `OS/2` (typographic
metrics when the font asks for them). CFF outlines (`OTTO`) are refused and skipped.

Outlines: quadratic B-splines with implied on-curve points between two off-curve points;
compound glyphs with offsets, uniform scale, x/y scale and 2 × 2 matrices, at most 8 levels
deep and 256 components in all (cyclic references end at the limit). Curves are flattened
into `ceil(sqrt(|p0 − 2p1 + p2| / 0.4))` segments, which keeps the error under 0.1 px.

Rasterization is analytic area coverage (the accumulation method of font-rs): each line
adds, to every cell it crosses, the exact signed area to its right within that row; a
prefix sum along the row gives the coverage, `min(1, |sum|)` (non-zero winding). Glyphs
larger than 512 × 512 or than an atlas band are drawn as filled `PATH` commands instead.

Every read is checked against its table and the file: counts, offsets, lengths, point
indices, flag repeats, coordinate deltas (int16 overflow), compound depth and the bitmap
size. `test_core` feeds hundreds of truncated, bit-flipped and hostile variants of a
synthetic font, of a collection, of a synthetic colour font (COLR versions 0 and 1 with
CPAL; every count, offset, layer glyph and palette index made hostile, the tables cut
short) and of the system's fonts, under ASan and UBSan on Linux.

The glyph atlas is A8, 1024 × 1024 (1 MiB), growing once to 2048 × 2048 (4 MiB). It is cut
into bands of 128 rows with shelf packing inside. When it is full, the band least recently
used is cleared — never a band a glyph of the current frame came from, so the frame's
`GLYPH` commands stay valid; if every band is in use, the glyph is drawn as a `PATH`. The
glyph table has 8192 slots. Glyphs are cached per font, glyph, size (¼ px) and horizontal
phase (¼ px).

Text: two style stacks (`AUI_FONT_UI`, `AUI_FONT_MONO`) of up to five fonts each, the
first font containing a code point wins (the other style's stack is the last resort);
`aui_font_autodetect` keeps the fifth place for a font with colour tables. UTF-8 is
decoded per RFC 3629 with maximal-subpart replacement by U+FFFD. Tabular digits
(`AUI_TEXT_TNUM`) give every digit the widest digit's advance, centred. No kerning, no
OpenType shaping (GSUB / GPOS), no hinting: the glyphs are unhinted, anti-aliased outlines.

Colour glyphs: COLR version 0 (and the version 0 header and records that every version 1
table begins with, as in Segoe UI Emoji) with CPAL's palette 0. The base glyph records are
binary-searched by glyph id; a glyph's layers, bottom to top, are ordinary `glyf` outlines,
each emitted as its own `GLYPH` command (or `PATH` when large) in its palette colour, its
alpha multiplied by the text's, or in the text's colour for palette index 0xFFFF. At most
128 layers are drawn (Segoe UI Emoji uses up to 120). A record whose layers leave the
table, name a glyph past the font or a colour past the palette gives no layers: the plain
glyph is drawn. The five primitives do not change. A character shown as an emoji by
default (Unicode's Emoji_Presentation) comes from a font with colour layers for it before
any other; followed by U+FE0F any character does, followed by U+FE0E the first font with
the character does and its plain glyph is drawn. Variation selectors, zero-width joiners
and spaces, the word joiner, the byte order mark and tag characters have no glyph and no
advance.

Multi-line text (`aui_text_wrap`, `aui_text_measure`): one layout, which only the drawing
pass follows with commands, so the measured lines, width and height are the drawn ones.
The text becomes atoms (a character, its advance, its span and its break class); rich
markers are taken out first (`**`, `==`, a backtick; a marker opens a span only if its
closer follows, past escapes and, for `**` and `==`, past code spans; nothing is parsed
inside code). Lines are filled greedily: a break is allowed after spaces, and between two
characters unless both belong to a Latin word (letters, digits, `_ . '`), the second is
closing punctuation or the first opening punctuation. When nothing fits, the line ends at
the last allowed break; when there is none, the word is cut where it overflows, one
character earlier if that would put closing punctuation first. Spaces hang at a line's end;
a wrapped line drops its leading spaces, a line after `\n` keeps them. A highlight or code
span adds its capsule's padding (3 and 4 units) on each side of every line it crosses. A
line is drawn in three passes: highlight capsules, code capsules (the tag colour, a 1-unit
outline), then the text; strong text is drawn twice, 0.45 units apart.

## 4. Dirty rectangles

`aui_damage_compute` hashes every command together with the clip in force (FNV-style over
the command's bytes; paths include their points; glyphs and images their `gen`), mixes the
hashes in drawing order into the 32 × 32 tiles each command's bounds touch, and compares
the tiles with those of the previous frame. Changed tiles become rows of runs, runs merge
downwards, and neighbouring rectangles merge (least wasted area first) until at most 32
remain. An unchanged frame yields none: no raster, no copy to the screen. Hashing bytes
needs every byte defined: no command structure has a padding byte (checked at compile
time; `aui_cmd_image` ends in two reserved fields that `aui_cmd_add_image` zeroes).

`aui_invalidate` forces a region (content the list cannot see), `aui_invalidate_all` the
whole frame (size or scale changes do this automatically). With the debug switch the
redrawn rectangles get a red frame, itself redrawn by the next frame.

Frames are built only on input or when something asked for one (`aui_request_frame`:
animations, caret blinking, smooth scrolling, the end of a tooltip's hover delay). Widgets
that change state ask for one more frame, because widgets drawn earlier in the same frame
used the old state; that frame is free when nothing changed. A static window takes no CPU
at all.

## 5. Platform shells

| | Windows (`aui_plat_win.c`) | Linux (`aui_plat_x11.c`) | macOS (`aui_plat_mac.m`) |
| --- | --- | --- | --- |
| Frame | top-down 32 bpp DIB section, `BitBlt` per dirty rectangle | `PutImage` (ZPixmap, depth 24) cut to the server's maximum request length | BGRA buffer as a `CGImage`, `setNeedsDisplayInRect:` |
| Scale | Per-Monitor DPI v2 (`SetProcessDpiAwarenessContext` loaded at run time), `WM_DPICHANGED` | `Xft.dpi` from `RESOURCE_MANAGER`, `AUI_SCALE` | `backingScaleFactor` |
| Idle | `MsgWaitForMultipleObjectsEx` with a high-resolution waitable timer | `poll` on the socket | `NSTimer` only when a frame is wanted |
| Text | UTF-16 surrogate pairs, IME composition, candidate window at the caret (`ImmSetCompositionWindow`, `ImmSetCandidateWindow`) | keysyms (Latin-1, Unicode), no input method | `NSTextInputClient` marked text, `firstRectForCharacterRange:` at the caret |
| Clipboard | `CF_UNICODETEXT` | `CLIPBOARD` both ways (`UTF8_STRING`, `TARGETS`; no `INCR`) | `NSPasteboard` |
| Menus, drops | menu drawn by the UI, `WM_DROPFILES` | menu drawn by the UI, XDND (`text/uri-list`) | menu drawn by the UI, `NSDraggingDestination` |
| Frame without decorations | `WS_OVERLAPPEDWINDOW` kept; `WM_NCCALCSIZE` gives it all to the client (maximized: the monitor's work area), `WM_NCHITTEST` from `aui_window_hit`, `DwmExtendFrameIntoClientArea` and `DWMWCP_ROUND` | `_MOTIF_WM_HINTS` without decorations; title bar, edges and corners through `_NET_WM_MOVERESIZE`; `_NET_WM_STATE` maximize, `WM_CHANGE_STATE` minimize | titled, transparent title bar, `NSWindowStyleMaskFullSizeContentView`, the three buttons hidden; `performWindowDragWithEvent:`, `zoom:` |
| System title bar (`decorated`) | `DWMWA_USE_IMMERSIVE_DARK_MODE` follows the theme | `_NET_WM_NAME` (UTF-8) | `NSAppearance` follows the theme |
| Cursors | 32-bit alpha cursors from a `BITMAPV5HEADER` DIB through `CreateIconIndirect`; `WM_SETCURSOR` answers for the client and for every border and corner hit (the animated frame for that moment); a high-resolution waitable timer, waited on with the frame timer, turns the animated ones at each sixtieth of a second; rebuilt on `WM_DPICHANGED` and on a theme change; `DestroyIcon` at exit | RENDER: a depth-32 pixmap, `RenderCreatePicture` in ARGB32, `RenderCreateCursor`, set with `ChangeWindowAttributes`; the poll timeout turns the animated ones; without RENDER (or a 32-bit format), the cursor font | `NSCursor` from an `NSBitmapImageRep`; an `NSTimer` at 60 Hz in the common run loop modes for the animated ones |
| Links | KERNEL32, USER32, GDI32, IMM32, SHELL32, DWMAPI, C runtime | `libc.so.6` only, GLIBC ≤ 2.34 | Cocoa, CoreGraphics, libobjc, libSystem |

### The window, drawn by the UI

Nothing on screen is the system's: popup menus, tooltips and, unless `aui_app.decorated`
asks for the system frame, the window's border, title bar and buttons are display list
commands like everything else.

* **Popup menus.** `aui_popup_menu` opens a card at the pointer, flipped to its other side or
  pushed inwards to stay 6 units inside the window; three soft shadow layers, 30-unit
  items, a hint after a tab in the label shown right-aligned, danger items in red, disabled
  items skipped. Open, it is modal: at `aui_begin` it takes the frame's keys (Up, Down,
  Enter, Space, Escape) before any widget sees them, it blocks the widgets under it, sets
  the pointer's shape, and closes on a click outside or when the window loses the focus.
* **Tooltips.** `aui_tooltip(r, text)`, called after the widget it describes, keeps one
  target, the hash of its rectangle and text. Entering it notes the frame time and asks for
  a single frame when the delay is over (0.45 s; 0.10 s when a tooltip was on screen less
  than 0.30 s ago, so sliding along a row of icons answers at once); trembling inside it
  changes nothing; the frame past the delay shows the card and asks for nothing more, so a
  resting pointer costs no frame, no raster, no request. A frame with no target hit, a
  press (the pressed target then stays quiet until the pointer leaves it), an open or
  opening menu, a held button, an unfocused window or the pointer leaving the window hide
  it. The card goes under its target, centred, or above it when there is no room, and stays
  6 units inside the window; two shadow layers, 6-unit radius, 26 units high, the hint after
  a tab in a faint capsule. `aui_end` draws it over the widgets and the border, under a menu.
* **Hit regions.** During a frame the application declares its title bar
  (`aui_window_drag_rect`); buttons, icon buttons, tabs and text fields inside it exclude
  themselves, `aui_window_controls` excludes its buttons, `aui_window_exclude_rect` anything
  else. `aui_end` commits the regions, so the shell can ask `aui_window_hit` between frames,
  from its own message handling: 10-unit corners and 6-unit edges (only 4 at the top over an
  excluded widget, so a button touching the top keeps most of itself), then excluded
  widgets (client), then the title bar (caption). Maximized or decorated windows have no
  edges; an open menu makes everything client.
* **Frame.** `aui_end` draws the 1-pixel border as four 1-pixel strips, so that dirty regions
  inside the window never include it, focused or not in two colours, none when maximized;
  `aui_window_controls` draws minimize, maximize or restore (on whole pixels at any scale)
  and close, each with its tooltip, and asks the shell for the action
  (`aui_window_action`), which the shell carries out after the frame.

The X11 shell speaks the wire protocol itself: `DISPLAY` as `:N`, `unix:N` or a socket
path, `/tmp/.X11-unix/XN` then the abstract namespace, MIT-MAGIC-COOKIE-1 from
`$XAUTHORITY` or `~/.Xauthority` (local family with the host name from `uname`, or a
wildcard entry). No `_GNU_SOURCE`: newer glibc would redirect symbols past GLIBC_2.34.

## 6. A GPU backend

A GPU backend implements one function, the counterpart of `aui_raster`: walk the list,
keep the clip as a scissor rectangle, and turn each primitive into instanced quads.

* **Atlas**: upload `aui_atlas(ctx)` as an R8 texture. The atlas only grows (once) or
  clears bands; re-upload the bands whose glyphs have a `gen` the GPU has not seen.
* **RECT**: one quad per command, padded by one pixel; the fragment shader evaluates the
  same rounded-box SDF as `k_rrect_row_c`:

  ```glsl
  // per instance: rect (x, y, w, h), radii (tl, tr, br, bl), fill, stroke (premultiplied), stroke_w
  float rbox(vec2 p, vec2 c, vec2 h, vec4 r) {
      float rad = p.x < c.x ? (p.y < c.y ? r.x : r.w) : (p.y < c.y ? r.y : r.z);
      vec2 q = abs(p - c) - h + rad;
      return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - rad;
  }
  void main() {
      vec2 p = gl_FragCoord.xy;                 // pixel centre, y down
      float d = rbox(p, v_rect.xy + v_rect.zw * 0.5, v_rect.zw * 0.5, v_radii);
      float outer = clamp(0.5 - d, 0.0, 1.0);
      float inner = v_stroke_w > 0.0 ? clamp(0.5 - d - v_stroke_w, 0.0, 1.0) : outer;
      o_color = v_fill * inner + v_stroke * (outer - inner);   // premultiplied, blend ONE, ONE_MINUS_SRC_ALPHA
  }
  ```
* **GLYPH**: a quad sampling the atlas with `texelFetch` (no filtering), colour × coverage.
* **IMAGE**: a quad sampling the image texture (keyed by pixel pointer and `gen`) with
  nearest or linear filtering, `REPEAT` as the wrap mode, the corner radius through the
  same SDF, multiplied by `tint`.
* **PATH**: the CPU coverage of `aui_cover_fill` / the stroke kernel into a small A8
  texture drawn as a quad, or stencil-then-cover for fills and a capsule SDF per segment
  (max-blended) for strokes.

The widgets, the layout and the dirty tracking stay as they are: with a GPU the dirty
rectangles become scissored partial redraws or are simply ignored.

## 7. Memory

At 1920 × 1080 the frame buffer is 7.9 MiB (the shell's), the atlas 1 to 4 MiB, the glyph
table 192 KiB, the display list about 80 bytes a command (a few hundred KiB for a full
table), the tile hashes 32 KiB. Font files are mapped: only the pages of the glyphs used
are resident. The ten static cursors take 10 × size² × 4 bytes in the system (40 KiB at 1×,
90 KiB at 1.5×, 160 KiB at 2×); the 48 frames of an animated cursor, made only once it is
shown, 192, 432 and 768 KiB. The SVG engine needs 32 KiB of stack for its 4096 points, the
cursor shadow 18 KiB, a colour glyph 1.5 KiB for its layers. Multi-line text keeps 12 bytes
per byte of its longest string (the atoms, grown, kept by the context).
