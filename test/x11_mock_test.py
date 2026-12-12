#!/usr/bin/env python3
"""Drives the Linux demo through a fake X11 server on a local Unix socket. Standard library only.

    x11_mock_test.py build/aui_demo [--xvfb]

The server speaks enough of the core protocol to run the real program end to end: it checks the
MIT-MAGIC-COOKIE-1 of the connection setup, answers InternAtom, GetKeyboardMapping, GetProperty,
keeps the window's properties, and composes every PutImage into its own frame buffer. Its
maximum request length is small (4096 units), so a frame only arrives cut into slices.

Scenario: abstract socket ":N" with the right cookie; _MOTIF_WM_HINTS asking for no frame; the
first frame (warm paper page colour and the UI's 1-pixel border checked in the composed pixels); a
click on the theme button (ink-black page colour); a tooltip (none on the button just clicked,
one on its neighbour after the hover delay, then not a single request while it rests); a click
on the search field and a key; the wheel; the table's context menu drawn by the UI (Escape,
then a click on an item); the window's edges (resize cursors, _NET_WM_MOVERESIZE), its title
bar (move, double click to maximize and restore through _NET_WM_STATE) and its minimize and
maximize buttons; a resize; WM_DELETE_WINDOW and a clean exit. Then a wrong cookie (refused,
non-zero exit), and DISPLAY given as a socket path, closed with the UI's own close button. With
--xvfb, also a run against a real Xvfb ($XVFB_BIN or Xvfb on PATH) when one is found.
"""
import argparse
import os
import random
import select
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import zlib

checks = 0
MAX_REQ = 4096           # 4-byte units: 16 KiB requests
ROOT, CMAP, VISUAL = 0x2B, 0x20, 0x21
WIN_X, WIN_Y = 150, 90   # where the window is on the root: events carry both positions
LIGHT_PAGE = bytes([0xE5, 0xED, 0xF1])  # #f1ede5 as B, G, R
DARK_PAGE = bytes([0x0E, 0x0D, 0x0B])   # #0b0d0e
DARK_CANVAS = bytes([0x15, 0x13, 0x11])  # #111315
LIGHT_BORDER = bytes([177, 188, 194])   # the UI's window border, focused, light theme
DARK_BORDER = bytes([73, 71, 69])
DARK_TIP = bytes([34, 32, 30])          # a tooltip card on ink black: mix(canvas, ink, 0.06)
# the demo's layout at 100 %: the title bar is 52 units high, the window controls are three
# 42-unit buttons at its right end, then a 9-unit separator, then (8 units in) the theme button
# and (6 units further) the dirty-region button; a tooltip card spans 48..74 under them
TITLE_Y = 26
THEME_DX, DIRTY_DX, MIN_DX, MAX_DX, CLOSE_DX = 159, 197, 105, 63, 21   # centres, from the right edge
TIP_Y = 51
CURSOR_SET = 10    # the UI's static ARGB cursors, uploaded at once (ARROW .. NOT_ALLOWED)
ANIM_FRAMES = 48   # PROGRESS and WAIT: 48 frames each, uploaded when first shown
HRESIZE, NWSE = 2, 7  # their places in a set


def cursor_card(i, W, H):
    """the centre of cursor card i on the demo's fourth tab, at 100 %"""
    rx, ry, rw, rh = 16, 66, W - 32, H - 52 - 28
    cols = int((rw - 32) / 76)
    top = 54 + ((61 + cols - 1) // cols) * 62
    ry, rh = ry + top + 12, rh - top - 12
    cx, cy, cw, ch = rx + 16, ry + 12 + 30, rw - 32, rh - 24 - 30
    w, h = (cw - 60) / 6, (ch - 12) / 2
    return int(cx + (i % 6) * (w + 12) + w / 2), int(cy + (i // 6) * (h + 12) + h / 2)
TABLE_ROW_Y = 66 + 128 + 12 + 34 + 10 + 32 + 2 * 28 + 14  # the table's third row, centre
CURSOR_GLYPHS = {"sb_h_double_arrow": 108, "bottom_right_corner": 14}


class Fail(Exception):
    pass


def check(cond, msg):
    global checks
    checks += 1
    if not cond:
        raise Fail(msg)


def pad4(n):
    return (n + 3) & ~3


def xauth_entry(family, addr, number, cookie):
    out = struct.pack(">H", family)
    for s in (addr, number, b"MIT-MAGIC-COOKIE-1", cookie):
        out += struct.pack(">H", len(s)) + s
    return out


# keycode -> (keysym, shifted keysym): letters on 10..35, a few named keys
KEYMAP = {kc: (0x61 + kc - 10, 0x41 + kc - 10) for kc in range(10, 36)}
KEYMAP.update({9: (0xFF1B, 0xFF1B), 22: (0xFF08, 0xFF08), 23: (0xFF09, 0xFE20), 36: (0xFF0D, 0xFF0D),
               65: (0x20, 0x20), 111: (0xFF52, 0xFF52), 113: (0xFF51, 0xFF51), 114: (0xFF53, 0xFF53),
               116: (0xFF54, 0xFF54)})


RENDER_OP, ARGB32, RGB24 = 139, 0x40, 0x41  # the RENDER extension's major opcode, two picture formats


class FakeX:
    def __init__(self, conn, cookie, render=True):
        self.c = conn
        self.cookie = cookie
        self.render = render      # offer RENDER, or the client must fall back to the cursor font
        self.render_requests = 0
        self.gcs = {}             # GC -> its drawable
        self.pixmaps = {}         # pixmap -> [depth, w, h, pixels]
        self.pictures = {}        # picture -> (pixmap, format)
        self.argb = []            # ARGB cursors in the order made: (id, size, hotspot x, y)
        self.freed = set()        # cursors freed
        self.win_cursor = 0       # the window's cursor
        self.cursor_log = []      # (time, cursor) for every ChangeWindowAttributes with CWCursor
        self.buf = b""
        self.seq = 0
        self.atoms = {"PRIMARY": 1, "ATOM": 4, "STRING": 31, "WM_NAME": 39}
        self.next_atom = 200
        self.win = None
        self.gc = None
        self.size = (0, 0)
        self.fb = bytearray()
        self.props = {}
        self.mapped = False
        self.put_images = 0
        self.put_bytes = 0
        self.max_put = 0
        self.painted = 0          # pixels written since the last mark
        self.unknown = set()
        self.requests = 0
        self.sent = []            # SendEvent: (destination, event mask, the 32-byte event)
        self.ungrabs = 0
        self.glyph_cursors = set()

    # ---- transport
    def recv(self, timeout):
        r, _, _ = select.select([self.c], [], [], timeout)
        if not r:
            return False
        d = self.c.recv(1 << 20)
        if not d:
            raise EOFError
        self.buf += d
        return True

    def need(self, n, timeout=20):
        end = time.time() + timeout
        while len(self.buf) < n:
            if time.time() > end:
                raise Fail("timeout waiting for the client")
            self.recv(0.2)
        d, self.buf = self.buf[:n], self.buf[n:]
        return d

    def send(self, data):
        self.c.sendall(data)

    # ---- connection setup
    def handshake(self):
        h = self.need(12)
        order, major, minor, nlen, dlen = h[0:1], *struct.unpack("<HHHH", h[2:10])
        name = self.need(pad4(nlen))[:nlen]
        data = self.need(pad4(dlen))[:dlen]
        check(order == b"l", f"byte order {order}")
        check(major == 11 and minor == 0, f"protocol {major}.{minor}")
        if name != b"MIT-MAGIC-COOKIE-1" or data != self.cookie:
            reason = b"Authorization required, but no authorization protocol specified"
            self.send(struct.pack("<BBHHH", 0, len(reason), 11, 0, pad4(len(reason)) // 4) +
                      reason + b"\0" * (pad4(len(reason)) - len(reason)))
            return False
        vendor = b"Acuens mock X server"
        body = struct.pack("<IIIIHHBBBBBBBB4x", 12345, 0x00400000, 0x001FFFFF, 256, len(vendor), MAX_REQ, 1, 3,
                           0, 0, 32, 32, 8, 255)
        body += vendor + b"\0" * (pad4(len(vendor)) - len(vendor))
        for depth, bpp in ((1, 1), (24, 32), (32, 32)):
            body += struct.pack("<BBB5x", depth, bpp, 32)
        body += struct.pack("<IIIIIHHHHHHIBBBB", ROOT, CMAP, 0xFFFFFF, 0, 0, 1920, 1080, 508, 286, 1, 1, VISUAL, 0, 0, 24, 1)
        body += struct.pack("<BxH4x", 24, 1)
        body += struct.pack("<IBBHIII4x", VISUAL, 4, 8, 256, 0xFF0000, 0xFF00, 0xFF)
        self.send(struct.pack("<BxHHH", 1, 11, 0, len(body) // 4) + body)
        return True

    # ---- events
    def ev_input(self, kind, detail, x, y, state=0):
        self.send(struct.pack("<BBHIIIIhhhhHBx", kind, detail, self.seq & 0xFFFF, int(time.time() * 1000) & 0xFFFFFFFF,
                              ROOT, self.win, 0, x + WIN_X, y + WIN_Y, x, y, state, 1))

    def motion(self, x, y):
        self.ev_input(6, 0, x, y)

    def click(self, x, y, button=1):
        self.motion(x, y)
        self.ev_input(4, button, x, y)
        self.ev_input(5, button, x, y, 0x100 << (button - 1))

    def press(self, x, y, button=1):
        self.motion(x, y)
        self.ev_input(4, button, x, y)

    def release(self, x, y, button=1):
        self.ev_input(5, button, x, y, 0x100 << (button - 1))

    def key(self, keycode, state=0):
        self.ev_input(2, keycode, 0, 0, state)
        self.ev_input(3, keycode, 0, 0, state)

    def wm_messages(self, type_name, since=0):
        """the 32-bit ClientMessages sent to the root, for the window manager, of a type"""
        out = []
        for dest, mask, ev in self.sent[since:]:
            if ev[0] & 0x7F == 33 and dest == ROOT:
                win, typ = struct.unpack("<II", ev[4:12])
                if typ == self.atom(type_name):
                    check(mask == 0x180000 and ev[1] == 32 and win == self.win,
                          f"{type_name} to the root with SubstructureRedirect | SubstructureNotify, about our window")
                    out.append(struct.unpack("<5I", ev[12:32]))
        return out

    def expose(self):
        w, h = self.size
        self.send(struct.pack("<BxHIHHHHH14x", 12, self.seq & 0xFFFF, self.win, 0, 0, w, h, 0))

    def configure(self, w, h):
        self.size = (w, h)
        self.fb = bytearray(w * h * 4)
        self.send(struct.pack("<BxHIIIhhHHHB5x", 22, self.seq & 0xFFFF, self.win, self.win, 0, 0, 0, w, h, 0, 0))

    def client_message(self, type_atom, *data):
        d = list(data) + [0] * (5 - len(data))
        self.send(struct.pack("<BBHII5I", 33, 32, self.seq & 0xFFFF, self.win, type_atom, *d))

    # ---- requests
    def atom(self, name):
        if name not in self.atoms:
            self.atoms[name] = self.next_atom
            self.next_atom += 1
        return self.atoms[name]

    def pump(self, timeout=0.05):
        """handles every complete request; returns when none is pending after timeout"""
        try:
            self.recv(timeout)
        except EOFError:
            raise
        while len(self.buf) >= 4:
            length = struct.unpack("<H", self.buf[2:4])[0] * 4
            check(length != 0, "BIG-REQUESTS were not offered")
            if len(self.buf) < length:
                self.recv(0.5)
                if len(self.buf) < length:
                    return
                continue
            req, self.buf = self.buf[:length], self.buf[length:]
            self.seq += 1
            self.requests += 1
            self.handle(req)

    def handle(self, r):
        op = r[0]
        seq = self.seq & 0xFFFF
        if op == 16:  # InternAtom
            n = struct.unpack("<H", r[4:6])[0]
            self.send(struct.pack("<BxHII20x", 1, seq, 0, self.atom(r[8:8 + n].decode())))
        elif op == 101:  # GetKeyboardMapping
            first, count = r[4], r[5]
            data = b"".join(struct.pack("<II", *KEYMAP.get(kc, (0, 0))) for kc in range(first, first + count))
            self.send(struct.pack("<BBHI24x", 1, 2, seq, count * 2) + data)
        elif op == 20:  # GetProperty: nothing set (no Xft.dpi)
            self.send(struct.pack("<BBHIIII12x", 1, 0, seq, 0, 0, 0, 0))
        elif op == 43:  # GetInputFocus
            self.send(struct.pack("<BBHII20x", 1, 0, seq, 0, self.win or ROOT))
        elif op == 1:  # CreateWindow
            depth = r[1]
            wid, parent = struct.unpack("<II", r[4:12])
            w, h = struct.unpack("<HH", r[16:20])
            cls, visual = struct.unpack("<HI", r[22:28])
            check(parent == ROOT and depth == 24 and visual == VISUAL and cls == 1, "CreateWindow on the root, 24-bit TrueColor")
            self.win = wid
            self.size = (w, h)
            self.fb = bytearray(w * h * 4)
        elif op == 18:  # ChangeProperty
            win, prop, typ = struct.unpack("<III", r[4:16])
            fmt, n = r[16], struct.unpack("<I", r[20:24])[0]
            self.props[prop] = (typ, fmt, r[24:24 + n * fmt // 8])
        elif op == 8:  # MapWindow: MapNotify, ConfigureNotify, Expose
            self.mapped = True
            self.send(struct.pack("<BxHIIB19x", 19, seq, self.win, self.win, 0))
            w, h = self.size
            self.send(struct.pack("<BxHIIIhhHHHB5x", 22, seq, self.win, self.win, 0, 0, 0, w, h, 0, 0))
            self.expose()
        elif op == 55:  # CreateGC
            gc, drawable = struct.unpack("<II", r[4:12])
            self.gcs[gc] = drawable
            if drawable == self.win and self.gc is None:
                self.gc = gc
        elif op == 53:  # CreatePixmap
            pid, drawable, w, h = struct.unpack("<IIHH", r[4:16])
            check(drawable == ROOT and r[1] in (1, 24, 32), f"CreatePixmap on the root, depth {r[1]}")
            self.pixmaps[pid] = [r[1], w, h, bytearray(w * h * 4)]
        elif op == 54:  # FreePixmap
            self.pixmaps.pop(struct.unpack("<I", r[4:8])[0], None)
        elif op == 98:  # QueryExtension
            n = struct.unpack("<H", r[4:6])[0]
            ok = self.render and r[8:8 + n] == b"RENDER"
            self.send(struct.pack("<BxHIBBBB20x", 1, seq, 0, 1 if ok else 0, RENDER_OP if ok else 0, 0, 0))
        elif op == RENDER_OP and self.render:
            self.render_request(r, seq)
        elif op == 2:  # ChangeWindowAttributes
            win, mask = struct.unpack("<II", r[4:12])
            if win == self.win and mask == 0x4000:
                self.win_cursor = struct.unpack("<I", r[12:16])[0]
                self.cursor_log.append((time.time(), self.win_cursor))
        elif op == 95:  # FreeCursor
            self.freed.add(struct.unpack("<I", r[4:8])[0])
        elif op == 72:  # PutImage
            fmt, depth = r[1], r[21]
            drawable, gc = struct.unpack("<II", r[4:12])
            w, h, x, y = struct.unpack("<HHhh", r[12:20])
            data = r[24:]
            check(len(r) <= MAX_REQ * 4, f"PutImage of {len(r)} bytes exceeds the maximum request length")
            check(len(data) == w * h * 4, f"PutImage data {len(data)} for {w}x{h}")
            if drawable in self.pixmaps:  # a cursor image: depth 32, into its pixmap
                pm = self.pixmaps[drawable]
                check(fmt == 2 and depth == 32 and pm[0] == 32 and gc in self.gcs and gc != self.gc,
                      "PutImage ZPixmap depth 32 on a depth-32 pixmap, with a GC of its own")
                for row in range(h):
                    if 0 <= y + row < pm[2] and x >= 0 and x + w <= pm[1]:
                        o = ((y + row) * pm[1] + x) * 4
                        pm[3][o:o + w * 4] = data[row * w * 4:(row + 1) * w * 4]
                return
            check(fmt == 2 and depth == 24 and r[20] == 0, "PutImage ZPixmap depth 24")
            check(drawable == self.win and gc == self.gc, "PutImage on our window with our GC")
            self.put_images += 1
            self.put_bytes += len(data)
            self.max_put = max(self.max_put, len(r))
            W, H = self.size
            for row in range(h):
                yy = y + row
                if 0 <= yy < H and x >= 0 and x + w <= W:
                    o = (yy * W + x) * 4
                    self.fb[o:o + w * 4] = data[row * w * 4:(row + 1) * w * 4]
            self.painted += w * h
        elif op == 25:  # SendEvent
            dest, mask = struct.unpack("<II", r[4:12])
            self.sent.append((dest, mask, bytes(r[12:44])))
        elif op == 27:  # UngrabPointer
            self.ungrabs += 1
        elif op == 94:  # CreateGlyphCursor: the source glyph
            self.glyph_cursors.add(struct.unpack("<H", r[16:18])[0])
        elif op in (22, 24, 45, 12, 60):
            pass  # selections, fonts, free GC: nothing to answer
        else:
            self.unknown.add(op)

    def render_request(self, r, seq):
        self.render_requests += 1
        minor = r[1]
        if minor == 0:  # QueryVersion: 0.11
            self.send(struct.pack("<BxHIII16x", 1, seq, 0, 0, 11))
        elif minor == 1:  # QueryPictFormats: ARGB32 and RGB24, no screens
            fmts = struct.pack("<IBBxxHHHHHHHHI", ARGB32, 1, 32, 16, 0xFF, 8, 0xFF, 0, 0xFF, 24, 0xFF, 0)
            fmts += struct.pack("<IBBxxHHHHHHHHI", RGB24, 1, 24, 16, 0xFF, 8, 0xFF, 0, 0xFF, 0, 0, 0)
            self.send(struct.pack("<BxHIIIIII4x", 1, seq, len(fmts) // 4, 2, 0, 0, 0, 0) + fmts)
        elif minor == 4:  # CreatePicture
            pid, drawable, fmt = struct.unpack("<III", r[4:16])
            check(drawable in self.pixmaps and fmt == ARGB32, "RenderCreatePicture of a pixmap in ARGB32")
            self.pictures[pid] = (drawable, fmt)
        elif minor == 27:  # CreateCursor: the picture's pixels, checked
            cid, pic, hx, hy = struct.unpack("<IIHH", r[4:16])
            check(pic in self.pictures, "RenderCreateCursor of a picture")
            depth, w, h, px = self.pixmaps[self.pictures[pic][0]]
            check(depth == 32 and w == h and 0 <= hx < w and 0 <= hy < h, f"ARGB cursor {w}x{h}, hotspot ({hx}, {hy}) inside")
            alpha = px[3::4]
            check(max(alpha) == 255 and min(alpha) == 0, "an ARGB cursor: opaque pixels and clear ones")
            check(all(px[i] <= px[i | 3] for i in range(0, len(px)) if i & 3 != 3), "ARGB cursor pixels premultiplied")
            self.argb.append((cid, w, hx, hy))
        elif minor == 7:  # FreePicture
            self.pictures.pop(struct.unpack("<I", r[4:8])[0], None)
        else:
            self.unknown.add((RENDER_OP, minor))

    def dump(self, path):
        """the composed frame as a PNG (AUI_MOCK_DUMP=path, for debugging)"""
        W, H = self.size
        raw = b"".join(b"\0" + bytes(self.fb[(y * W + x) * 4 + c] for x in range(W) for c in (2, 1, 0)) for y in range(H))
        def chunk(k, d):
            return struct.pack(">I", len(d)) + k + d + struct.pack(">I", zlib.crc32(k + d) & 0xFFFFFFFF)
        with open(path, "wb") as f:
            f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 0)) +
                    chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))

    def pixel(self, x, y):
        W, _ = self.size
        o = (y * W + x) * 4
        return bytes(self.fb[o:o + 3])

    def run_until(self, cond, timeout, what):
        end = time.time() + timeout
        while not cond():
            if time.time() > end:
                raise Fail(f"timeout: {what} ({self.requests} requests, {self.put_images} PutImage, "
                           f"{self.painted} pixels painted since the last mark)")
            self.pump(0.05)

    def settle(self, quiet=0.6, timeout=20):
        """waits until the client has sent nothing for `quiet` seconds"""
        end = time.time() + timeout
        last = (self.requests, len(self.buf))
        t = time.time()
        while time.time() < end:
            self.pump(0.05)
            cur = (self.requests, len(self.buf))
            if cur != last:
                last, t = cur, time.time()
            elif time.time() - t >= quiet:
                return
        raise Fail("the client never went quiet")


def start(demo, display, xauth, extra=(), debug=False):
    env = dict(os.environ, DISPLAY=display, XAUTHORITY=xauth)
    if debug:
        env["AUI_X11_DEBUG"] = "1"  # X11 errors reported on stderr
        env["AUI_CURSOR_DEBUG"] = "1"  # and the cursors made
    env.pop("AUI_SCALE", None)
    return subprocess.Popen([demo] + list(extra), env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def accept(listener, proc, timeout=20):
    listener.settimeout(0.2)
    end = time.time() + timeout
    while time.time() < end:
        try:
            conn, _ = listener.accept()
            conn.setblocking(True)
            return conn
        except socket.timeout:
            if proc.poll() is not None:
                raise Fail(f"the demo exited before connecting: {proc.returncode} {proc.stderr.read().decode(errors='replace')}")
    raise Fail("the demo did not connect")


def finish(proc, timeout=15):
    try:
        out, err = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        out, err = proc.communicate()
        raise Fail("the demo did not exit")
    return proc.returncode, err.decode(errors="replace")


def menu_and_window(x, W, H, report):
    """the context menu drawn by the UI, and the window frame the UI draws (dark theme by now)"""
    # a right click on the table's third row: the menu card at the pointer, then Escape
    mx, my = 300, TABLE_ROW_Y
    inside = (mx + 12, my + 2)  # the card's top padding
    x.click(mx, my, 3)
    x.run_until(lambda: x.pixel(*inside) == DARK_CANVAS, 20, "the context menu drawn by the UI")
    x.settle()
    x.key(9)  # Escape
    x.run_until(lambda: x.pixel(*inside) != DARK_CANVAS, 20, "the menu closed by Escape")
    x.settle()
    # again, and a click on its second item closes it too
    x.click(mx, my, 3)
    x.run_until(lambda: x.pixel(*inside) == DARK_CANVAS, 20, "the context menu again")
    x.settle()
    x.click(mx + 40, my + 5 + 30 + 15)
    x.run_until(lambda: x.pixel(*inside) != DARK_CANVAS, 20, "the menu closed by choosing an item")
    x.settle()
    # the border: the UI's, one pixel
    check(x.pixel(0, H // 2) == DARK_BORDER and x.pixel(W - 1, H // 2) == DARK_BORDER and x.pixel(1, H // 2) == DARK_PAGE,
          f"the UI's 1-pixel window border: {x.pixel(0, H // 2).hex()}")
    # an edge: its resize cursor, and a press hands the resize to the window manager
    cur = x.argb[-CURSOR_SET:]
    x.motion(W - 2, H // 2)
    x.settle()
    check(x.win_cursor == cur[HRESIZE][0], "the right edge: the UI's left-right resize cursor")
    x.motion(W - 3, H - 3)
    x.settle()
    check(x.win_cursor == cur[NWSE][0], "the bottom-right corner: the UI's diagonal resize cursor")
    n, u = len(x.sent), x.ungrabs
    x.press(W - 2, H // 2)
    x.settle()
    x.release(W - 2, H // 2)
    mr = x.wm_messages("_NET_WM_MOVERESIZE", n)
    check(x.ungrabs > u and mr and mr[0][:4] == (W - 2 + WIN_X, H // 2 + WIN_Y, 3, 1),
          f"the right edge: UngrabPointer, _NET_WM_MOVERESIZE at the root position, direction 3 (right): {mr}")
    x.motion(W // 2, H // 2)
    x.settle()
    # the title bar: a press moves the window (direction 8) ...
    n = len(x.sent)
    x.press(600, TITLE_Y)
    x.settle()
    x.release(600, TITLE_Y)
    x.settle()
    mr = x.wm_messages("_NET_WM_MOVERESIZE", n)
    check(mr and mr[0][2] == 8, f"the title bar moves the window: {mr}")
    # ... and a double click maximizes (no border any more), another restores
    for on in (1, 0):
        n = len(x.sent)
        for _ in range(2):
            x.press(620, TITLE_Y)
            x.release(620, TITLE_Y)
        x.settle()
        st = x.wm_messages("_NET_WM_STATE", n)
        check(st and st[-1][:3] == (on, x.atom("_NET_WM_STATE_MAXIMIZED_HORZ"), x.atom("_NET_WM_STATE_MAXIMIZED_VERT")),
              f"double click on the title bar: _NET_WM_STATE {'add' if on else 'remove'} maximized: {st}")
        border = x.pixel(0, H // 2)
        check(border == (DARK_PAGE if on else DARK_BORDER), f"{'maximized: no border' if on else 'restored: the border'} ({border.hex()})")
        time.sleep(0.45)  # the next press is not part of this double click
    # the UI's own buttons: minimize, maximize, restore
    n = len(x.sent)
    x.click(W - MIN_DX, TITLE_Y)
    x.settle()
    check(x.wm_messages("WM_CHANGE_STATE", n)[:1] == [(3, 0, 0, 0, 0)], "the minimize button: WM_CHANGE_STATE IconicState")
    for on in (1, 0):
        n = len(x.sent)
        x.click(W - MAX_DX, TITLE_Y)
        x.settle()
        st = x.wm_messages("_NET_WM_STATE", n)
        check(st and st[-1][0] == on, f"the {'maximize' if on else 'restore'} button: _NET_WM_STATE {st}")
    x.motion(W // 2, H - 260)
    x.settle()
    report["window"] = len(x.sent)


def animated_cursors(x, W, H, report):
    """the fourth tab's cursor cards: an animated cursor uploads its 48 frames when first
    shown, then turns by ChangeWindowAttributes alone, 60 frames a second"""
    cur = x.argb[-CURSOR_SET:]
    x.settle()  # the page drawn and quiet first: this mock is slow at copying frames
    for name, card in (("PROGRESS", 10), ("WAIT", 11)):
        made = len(x.argb)
        x.motion(*cursor_card(card, W, H))
        x.run_until(lambda: len(x.argb) >= made + ANIM_FRAMES, 20, f"{name}: its frames uploaded")
        t0 = time.time()
        while time.time() - t0 < 0.4:  # the card's hover is drawn
            x.pump(0.02)
        check(len(x.argb) == made + ANIM_FRAMES, f"{name}: {ANIM_FRAMES} ARGB frames uploaded when first shown ({len(x.argb) - made})")
        frames = [c[0] for c in x.argb[made:made + ANIM_FRAMES]]
        puts, all_log = x.put_images, []
        # the median gap, not the count: a busy machine may stall the stream, and a late frame
        # is skipped, never made up in a burst; up to three windows of 1.5 s, so that a busy
        # test machine is not taken for a slow timer (a slow timer fails all three)
        for attempt in range(3):
            n = len(x.cursor_log)
            t0 = time.time()
            while time.time() - t0 < 1.5:
                x.pump(0.005)
            stamps = [t for t, _ in x.cursor_log[n:]]
            log = [c for _, c in x.cursor_log[n:]]
            all_log += log
            gaps = sorted(b - a for a, b in zip(stamps, stamps[1:]))
            median = gaps[len(gaps) // 2] if gaps else 0
            if len(log) >= 40 and 0.012 <= median <= 0.028:
                break
        check(len(log) >= 40 and 0.012 <= median <= 0.028 and all(c in frames for c in all_log),
              f"{name}: a new frame every {median * 1000:.1f} ms, its own ({len(log)} in 1.5 s, window {attempt + 1})")
        log = all_log
        check(all(log[i] != log[i + 1] for i in range(len(log) - 1)), f"{name}: every change a new frame")
        check(x.put_images == puts, f"{name}: turning draws nothing ({x.put_images - puts} PutImage)")
        report[name] = (len(log), median, len(set(log)))
    made = len(x.argb)
    x.motion(*cursor_card(0, W, H))  # back to a static cursor: the timer stops
    t0 = time.time()
    while time.time() - t0 < 0.4:
        x.pump(0.02)
    before = x.requests
    t0 = time.time()
    while time.time() - t0 < 1.2:
        x.pump(0.1)
    check(x.win_cursor == cur[0][0] and x.requests == before and len(x.argb) == made,
          f"the arrow card: a static cursor, nothing sent ({x.requests - before})")


def full_session(demo, listener, display, xauth, cookie, scenario, render=True, extra=()):
    proc = start(demo, display, xauth, extra)
    conn = accept(listener, proc)
    x = FakeX(conn, cookie, render)
    try:
        check(x.handshake(), "handshake with the right cookie")
        x.run_until(lambda: x.mapped and x.win, 20, "window mapped")
        W, H = x.size
        x.run_until(lambda: x.painted >= W * H, 30, "first full frame")
        check(x.put_images > 1 and x.max_put <= MAX_REQ * 4, "the frame arrived in slices within the request limit")
        title = x.props.get(x.atom("_NET_WM_NAME"))
        check(title and title[0] == x.atom("UTF8_STRING") and title[2].decode() == "Acuens / ui — 演示", f"_NET_WM_NAME {title}")
        protos = x.props.get(x.atom("WM_PROTOCOLS"))
        check(protos and struct.unpack("<I", protos[2][:4])[0] == x.atom("WM_DELETE_WINDOW"), "WM_PROTOCOLS: WM_DELETE_WINDOW")
        check(x.props.get(x.atom("XdndAware")) is not None, "XdndAware set")
        motif = x.props.get(x.atom("_MOTIF_WM_HINTS"))
        check(motif and motif[0] == x.atom("_MOTIF_WM_HINTS") and motif[1] == 32 and struct.unpack("<5I", motif[2]) == (2, 0, 0, 0, 0),
              f"_MOTIF_WM_HINTS: decorations, none ({motif})")
        if render:  # the UI's static vector cursors, uploaded at once as 32-bit ARGB cursors
            check(len(x.argb) == CURSOR_SET and not x.glyph_cursors,
                  f"{CURSOR_SET} static ARGB cursors made through RENDER, no animation frames yet, none from the cursor font "
                  f"({len(x.argb)})")
            # the window's cursor is set after the first frame is sent: wait for it
            x.run_until(lambda: x.win_cursor == x.argb[0][0], 10, "the window shows the UI's arrow")
            check(x.argb[0][2] < x.argb[0][1] // 3 and x.argb[0][3] < x.argb[0][1] // 3, "the arrow's hotspot at its tip")
        else:  # no RENDER: the cursor font, and not a single RENDER request
            x.run_until(lambda: 68 in x.glyph_cursors, 10, "without RENDER, the cursor font's arrow")
            check(not x.argb and not x.render_requests, "without RENDER, no ARGB cursor and not one RENDER request")
        if scenario == "cursors":
            report = {}
            animated_cursors(x, W, H, report)
            x.client_message(x.atom("WM_PROTOCOLS"), x.atom("WM_DELETE_WINDOW"), 0)
        elif scenario:
            report = {"first frame": (x.put_images, x.put_bytes)}
            check(x.pixel(5, 60) == LIGHT_PAGE, f"warm paper page colour at (5,60): {x.pixel(5, 60).hex()}")
            check(x.pixel(0, 60) == LIGHT_BORDER, f"the UI's window border at (0,60): {x.pixel(0, 60).hex()}")
            # the sparklines animate at 60 fps: their pause button, in the status card's title row
            x.click(W - 74, 94)
            x.settle()
            # the theme button: in the title bar, left of the window controls
            x.painted = 0
            x.click(W - THEME_DX, TITLE_Y)
            x.run_until(lambda: x.painted > W * H // 2, 20, "repaint after the theme click")
            x.settle()
            check(x.pixel(5, 60) == DARK_PAGE, f"ink-black page colour after the theme button: {x.pixel(5, 60).hex()}")
            check(len(x.argb) == 2 * CURSOR_SET and all(c[0] in x.freed for c in x.argb[:CURSOR_SET]) and
                  x.win_cursor in [c[0] for c in x.argb[CURSOR_SET:]],
                  "the ten static cursors redrawn for the ink-black theme, the old ten freed, no animation frames")
            # tooltips: none on the button just clicked, though the pointer rests on it; on its
            # neighbour one shows after the hover delay, from one wake-up, and then the window
            # sends nothing at all while it rests
            check(x.pixel(W - THEME_DX, TIP_Y) != DARK_TIP, "no tooltip on the button just clicked")
            x.motion(W - DIRTY_DX, TITLE_Y)
            t0 = time.time()
            x.run_until(lambda: x.pixel(W - DIRTY_DX, TIP_Y) == DARK_TIP, 10, "the dirty-region button's tooltip")
            shown = time.time() - t0
            check(shown >= 0.35, f"the tooltip waited for its hover delay ({shown:.2f} s)")
            x.settle()
            before = x.requests
            t0 = time.time()
            while time.time() - t0 < 1.5:
                x.pump(0.1)
            check(x.requests == before, f"a resting tooltip costs nothing ({x.requests - before} requests in 1.5 s)")
            x.motion(24, 60)
            x.run_until(lambda: x.pixel(W - DIRTY_DX, TIP_Y) != DARK_TIP, 10, "the tooltip hidden off the button")
            x.settle()
            report["tooltip"] = shown
            # the search field (its caret blinks: no waiting for quiet), a key, then a click on the
            # empty page (not on the window's left edge) takes the focus away
            x.click(100, 223)
            t0 = time.time()
            while time.time() - t0 < 0.8:
                x.pump(0.05)
            before = x.put_bytes
            x.key(10)  # 'a'
            t0 = time.time()
            while time.time() - t0 < 1.0:
                x.pump(0.05)
            check(x.put_bytes > before, "typing into the search field repaints")
            x.click(24, 60)
            x.settle()
            # the wheel over the table
            before = x.put_bytes
            x.click(W // 2, H - 200, 5)
            x.settle()
            check(x.put_bytes > before, "the wheel scrolls the table")
            # hover only: a small dirty region, not the whole frame
            x.painted = 0
            x.motion(W // 2, H - 260)
            x.settle()
            check(0 < x.painted < W * H // 3, f"hover repaints a small region ({x.painted} of {W * H} pixels)")
            menu_and_window(x, W, H, report)
            # a resize
            x.painted = 0
            x.configure(1000, 700)
            x.run_until(lambda: x.painted >= 1000 * 700, 20, "repaint after the resize")
            x.settle()
            check(x.pixel(5, 60) == DARK_PAGE, "page colour after the resize")
            # static: nothing at all is sent while nothing changes
            before = x.requests
            t0 = time.time()
            while time.time() - t0 < 1.5:
                x.pump(0.1)
            idle = x.requests - before
            check(idle == 0, f"a static window sends nothing ({idle} requests in 1.5 s)")
            report.update(requests=x.requests, put_images=x.put_images, max_put=x.max_put, unknown=sorted(x.unknown))
            x.client_message(x.atom("WM_PROTOCOLS"), x.atom("WM_DELETE_WINDOW"), 0)
        else:
            x.click(W - CLOSE_DX, TITLE_Y)  # the UI's own close button
        end = time.time() + 15
        while proc.poll() is None and time.time() < end:
            try:
                x.pump(0.05)
            except EOFError:
                break
        rc, err = finish(proc)
        check(rc == 0, f"clean exit after {'WM_DELETE_WINDOW' if scenario else 'the close button'} (exit {rc}): {err}")
        if scenario:
            report["argb"] = len(x.argb)
            return report
        return {"requests": x.requests, "put_images": x.put_images, "glyphs": sorted(x.glyph_cursors)}
    except Fail as e:
        if os.environ.get("AUI_MOCK_DUMP"):
            x.dump(os.environ["AUI_MOCK_DUMP"])
        if proc.poll() is None:
            proc.kill()
        raise Fail(f"{e}; the demo said: {proc.stderr.read().decode(errors='replace').strip()[-600:]}")
    finally:
        conn.close()
        if proc.poll() is None:
            proc.kill()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("demo")
    ap.add_argument("--xvfb", action="store_true")
    a = ap.parse_args()
    if not sys.platform.startswith("linux"):
        print("x11_mock_test: Linux only, skipped")
        return
    demo = os.path.abspath(a.demo)
    host = socket.gethostname().encode()
    cookie = bytes(random.getrandbits(8) for _ in range(16))
    disp = random.randint(4000, 4999)
    tmp = tempfile.mkdtemp(prefix="aui-x11-")
    try:
        xauth = os.path.join(tmp, "Xauthority")
        with open(xauth, "wb") as f:  # another display's entry first, then ours (FamilyLocal, our host)
            f.write(xauth_entry(256, host, str(disp + 1).encode(), bytes(16)))
            f.write(xauth_entry(256, host, str(disp).encode(), cookie))

        # 1. abstract socket, full scenario
        lst = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        lst.bind("\0/tmp/.X11-unix/X%d" % disp)
        lst.listen(4)
        rep = full_session(demo, lst, ":%d" % disp, xauth, cookie, True)
        print(f"x11 mock: abstract socket :{disp}, MIT-MAGIC-COOKIE-1 accepted, _MOTIF_WM_HINTS no frame, RENDER: "
              f"{rep['argb']} ARGB vector cursors (a set, redrawn for the theme); first frame "
              f"{rep['first frame'][0]} PutImage slices ({rep['first frame'][1]} bytes, largest request {rep['max_put']} <= "
              f"{MAX_REQ * 4}); theme click, tooltip after {rep['tooltip']:.2f} s and 0 requests while it rests, typing, wheel, hover, the UI's context menu (Escape, click), its 1-pixel border, "
              f"edge resize and title bar move (_NET_WM_MOVERESIZE), double click and buttons (_NET_WM_STATE, WM_CHANGE_STATE), "
              f"resize, idle (0 requests), WM_DELETE_WINDOW: clean exit; {rep['requests']} requests, {rep['put_images']} PutImage; "
              f"ignored opcodes {rep['unknown']}")

        # 2. a wrong cookie is refused, and the program says so
        bad = os.path.join(tmp, "Xauthority.bad")
        with open(bad, "wb") as f:
            f.write(xauth_entry(256, host, str(disp).encode(), bytes(16)))
        proc = start(demo, ":%d" % disp, bad)
        conn = accept(lst, proc)
        x = FakeX(conn, cookie)
        check(not x.handshake(), "a wrong cookie is refused")
        rc, err = finish(proc)
        conn.close()
        check(rc != 0 and "refused" in err, f"refused connection reported (exit {rc}): {err.strip()}")
        print(f"x11 mock: wrong cookie refused, exit {rc}: {err.strip()}")

        # the fourth tab: the animated cursors turn by ChangeWindowAttributes alone
        rep = full_session(demo, lst, ":%d" % disp, xauth, cookie, "cursors", True, ["--tab", "3"])
        print(f"x11 mock: animated vector cursors: 48 ARGB frames each uploaded when first shown; PROGRESS {rep['PROGRESS'][0]} "
              f"and WAIT {rep['WAIT'][0]} cursor changes in 1.5 s (median {rep['PROGRESS'][1] * 1000:.1f} and "
              f"{rep['WAIT'][1] * 1000:.1f} ms, {rep['PROGRESS'][2]} and {rep['WAIT'][2]} distinct frames), "
              f"no PutImage while they turn; back on the arrow: 0 requests")
        lst.close()

        # 3. DISPLAY as a socket path
        path = os.path.join(tmp, "x11.sock")
        lst = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        lst.bind(path)
        lst.listen(4)
        rep = full_session(demo, lst, "%s:%d" % (path, disp), xauth, cookie, False, False)
        lst.close()
        print(f"x11 mock: DISPLAY as a socket path, a server without RENDER: the cursor font (glyphs {rep['glyphs']}), "
              f"{rep['put_images']} PutImage, the UI's close button: clean exit")

        # 4. a real Xvfb, if there is one
        if a.xvfb:
            xvfb = os.environ.get("XVFB_BIN") or shutil.which("Xvfb")
            if not xvfb:
                print("x11 mock: --xvfb: no Xvfb found, skipped")
            else:
                n = random.randint(5000, 5999)
                xa = os.path.join(tmp, "Xauthority.xvfb")
                with open(xa, "wb") as f:
                    f.write(xauth_entry(256, host, str(n).encode(), cookie))
                srv = subprocess.Popen([xvfb, ":%d" % n, "-nolisten", "tcp", "-auth", xa, "-screen", "0", "1600x1000x24"],
                                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
                try:
                    end = time.time() + 20
                    while not os.path.exists("/tmp/.X11-unix/X%d" % n) and time.time() < end:
                        time.sleep(0.1)
                    proc = start(demo, ":%d" % n, xa, ["--frames", "40"], debug=True)
                    rc, err = finish(proc, 60)
                    check(rc == 0, f"Xvfb run exit {rc}: {err}")
                    check("error" not in err, f"Xvfb accepted every request, the RENDER cursors included: {err.strip()[-400:]}")
                    check("aui: 10 static vector cursors built at 32 px (light) through RENDER, 0 failed" in err,
                          f"Xvfb: the vector cursors made through RENDER, not the cursor font: {err.strip()[-400:]}")
                    print(f"x11 mock: real Xvfb :{n}: 40 frames, 10 static ARGB vector cursors made through RENDER without one X error, "
                          f"clean exit")
                finally:
                    srv.terminate()
                    srv.wait(10)
        print(f"x11_mock_test: {checks} checks PASS")
    except Fail as e:
        print(f"x11_mock_test: FAIL: {e}", file=sys.stderr)
        sys.exit(1)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
