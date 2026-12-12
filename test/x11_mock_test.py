#!/usr/bin/env python3
"""Drives the Linux demo through a fake X11 server on a local Unix socket. Standard library only.

    x11_mock_test.py build/aui_demo [--xvfb]

The server speaks enough of the core protocol to run the real program end to end: it checks the
MIT-MAGIC-COOKIE-1 of the connection setup, answers InternAtom, GetKeyboardMapping, GetProperty,
keeps the window's properties, and composes every PutImage into its own frame buffer. Its
maximum request length is small (4096 units), so a frame only arrives cut into slices.

Scenario: abstract socket ":N" with the right cookie; the first frame (warm paper page colour
checked in the composed pixels); a click on the theme button (ink-black page colour); a click on
the search field and a key; the wheel; a resize; WM_DELETE_WINDOW and a clean exit. Then a wrong
cookie (refused, non-zero exit) and DISPLAY given as a socket path. With --xvfb, also a run against
a real Xvfb ($XVFB_BIN or Xvfb on PATH) when one is found.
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
LIGHT_PAGE = bytes([0xE5, 0xED, 0xF1])  # #f1ede5 as B, G, R
DARK_PAGE = bytes([0x0E, 0x0D, 0x0B])   # #0b0d0e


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


class FakeX:
    def __init__(self, conn, cookie):
        self.c = conn
        self.cookie = cookie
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
                              ROOT, self.win, 0, x, y, x, y, state, 1))

    def motion(self, x, y):
        self.ev_input(6, 0, x, y)

    def click(self, x, y, button=1):
        self.motion(x, y)
        self.ev_input(4, button, x, y)
        self.ev_input(5, button, x, y, 0x100 << (button - 1))

    def key(self, keycode, state=0):
        self.ev_input(2, keycode, 0, 0, state)
        self.ev_input(3, keycode, 0, 0, state)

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
            self.gc = struct.unpack("<I", r[4:8])[0]
        elif op == 72:  # PutImage
            fmt, depth = r[1], r[21]
            drawable, gc = struct.unpack("<II", r[4:12])
            w, h, x, y = struct.unpack("<HHhh", r[12:20])
            data = r[24:]
            check(fmt == 2 and depth == 24 and r[20] == 0, "PutImage ZPixmap depth 24")
            check(drawable == self.win and gc == self.gc, "PutImage on our window with our GC")
            check(len(r) <= MAX_REQ * 4, f"PutImage of {len(r)} bytes exceeds the maximum request length")
            check(len(data) == w * h * 4, f"PutImage data {len(data)} for {w}x{h}")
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
        elif op in (2, 22, 24, 25, 45, 94, 12, 60, 54):
            pass  # cursor, selections, SendEvent, fonts: nothing to answer
        else:
            self.unknown.add(op)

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


def start(demo, display, xauth, extra=()):
    env = dict(os.environ, DISPLAY=display, XAUTHORITY=xauth)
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


def full_session(demo, listener, display, xauth, cookie, scenario):
    proc = start(demo, display, xauth)
    conn = accept(listener, proc)
    x = FakeX(conn, cookie)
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
        if scenario:
            report = {"first frame": (x.put_images, x.put_bytes)}
            check(x.pixel(5, 60) == LIGHT_PAGE, f"warm paper page colour at (5,60): {x.pixel(5, 60).hex()}")
            # the sparklines animate at 60 fps: their pause button, in the status card's title row
            x.click(W - 74, 94)
            x.settle()
            # theme button: the rightmost 32 x 32 button of the top bar
            x.painted = 0
            x.click(W - 32, 26)
            x.run_until(lambda: x.painted > W * H // 2, 20, "repaint after the theme click")
            x.settle()
            check(x.pixel(5, 60) == DARK_PAGE, f"ink-black page colour after the theme button: {x.pixel(5, 60).hex()}")
            # the search field (its caret blinks: no waiting for quiet), a key, then a click on the
            # empty page takes the focus away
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
            x.click(5, 60)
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
        end = time.time() + 15
        while proc.poll() is None and time.time() < end:
            try:
                x.pump(0.05)
            except EOFError:
                break
        rc, err = finish(proc)
        check(rc == 0, f"clean exit after WM_DELETE_WINDOW (exit {rc}): {err}")
        return report if scenario else {"requests": x.requests, "put_images": x.put_images}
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
        print(f"x11 mock: abstract socket :{disp}, MIT-MAGIC-COOKIE-1 accepted; first frame {rep['first frame'][0]} PutImage "
              f"slices ({rep['first frame'][1]} bytes, largest request {rep['max_put']} <= {MAX_REQ * 4}); theme click, typing, "
              f"wheel, hover, resize, idle (0 requests), WM_DELETE_WINDOW: clean exit; {rep['requests']} requests, "
              f"{rep['put_images']} PutImage; ignored opcodes {rep['unknown']}")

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
        lst.close()

        # 3. DISPLAY as a socket path
        path = os.path.join(tmp, "x11.sock")
        lst = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        lst.bind(path)
        lst.listen(4)
        rep = full_session(demo, lst, "%s:%d" % (path, disp), xauth, cookie, False)
        lst.close()
        print(f"x11 mock: DISPLAY as a socket path: connected, window, {rep['put_images']} PutImage, clean exit")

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
                    proc = start(demo, ":%d" % n, xa, ["--frames", "40"])
                    rc, err = finish(proc, 60)
                    check(rc == 0, f"Xvfb run exit {rc}: {err}")
                    print(f"x11 mock: real Xvfb :{n}: 40 frames, clean exit")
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
