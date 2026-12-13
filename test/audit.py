#!/usr/bin/env python3
"""Static audit gates of acuens/ui (./build.sh audit). Standard library only (PyYAML, where
installed, also parses the workflows).

    audit.py --source .                   pure C99 core: public header, the five primitives, no
                                          third-party or platform libraries, no _GNU_SOURCE, no
                                          libm, no global -mavx2, no native popup menu, compiler
                                          flags, Bash 3.2 rules, LF line endings
    audit.py --workflows .github/workflows   YAML syntax, started only by hand, pinned actions, runners,
                                          artifacts kept one day, release with a separate publish job
    audit.py --privacy .                  personal paths, tokens, keys and e-mail addresses in files,
                                          git objects and commits; commit identity; file modes
    audit.py --png DIR                    the eight snapshots: valid PNG (CRC, zlib, filters decoded
                                          here), size, theme colours at known pixels, the 1-pixel
                                          window border, the title bar buttons, the context menu,
                                          the tooltip, the icons and cursors page, the rich
                                          text card (highlight and code capsules, wrapped lines)
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import zlib

checks = 0


def check(cond, msg):
    global checks
    checks += 1
    if not cond:
        print(f"audit: FAIL: {msg}", file=sys.stderr)
        sys.exit(1)


def read(root, path):
    with open(os.path.join(root, path), encoding="utf-8") as f:
        return f.read()


# ---------------------------------------------------------------- source

LAYOUT = ["include/acuens_ui.h", "src/aui_internal.h", "src/aui_ttf.c", "src/aui_cmd.c", "src/aui_rast.c", "src/aui_ui.c",
          "src/aui_svg.c", "src/aui_cursor.c",
          "src/aui_plat_win.c", "src/aui_plat_x11.c", "src/aui_plat_mac.m", "examples/aui_demo.c", "test/test_core.c",
          "test/x11_mock_test.py", "test/audit.py", ".github/workflows/ci.yml", ".github/workflows/release.yml", "build.sh",
          "docs/ARCHITECTURE.md", "LICENSE", "README.md", "README_CN.md"]
# headers of libraries this project must not use (UI, graphics, fonts, images, windowing)
FOREIGN = re.compile(r"#\s*(?:include|import)\s*[<\"](?:ft2build|freetype/|hb\.h|hb-|harfbuzz|stb_truetype|stb_image|skia|"
                     r"cairo|X11/|xcb/|SDL|GLFW|gtk/|Qt|png\.h|zlib\.h|d2d1|dwrite|d3d|GL/|OpenGL/|CoreText/|wincodec|"
                     r"gdiplus|fontconfig|pango)", re.I)
GNU = re.compile(r"#\s*define\s+_GNU_SOURCE|-D\s*_GNU_SOURCE")
ALLOWED_PLATFORM = {
    "src/aui_plat_win.c": {"windows.h", "dwmapi.h", "imm.h", "psapi.h", "shellapi.h"},
    "src/aui_plat_mac.m": {"Cocoa/Cocoa.h", "mach/mach.h"},
}
STD = {"stddef.h", "stdint.h", "stdlib.h", "string.h", "stdio.h", "emmintrin.h", "immintrin.h", "cpuid.h", "arm_neon.h",
       "malloc.h", "dirent.h", "errno.h", "fcntl.h", "poll.h", "sys/mman.h", "sys/socket.h", "sys/stat.h", "sys/un.h",
       "sys/utsname.h", "time.h", "unistd.h"}


def audit_source(root):
    for p in LAYOUT:
        check(os.path.isfile(os.path.join(root, p)), f"layout: {p}")
    hdr = read(root, "include/acuens_ui.h")
    incs = re.findall(r"#\s*include\s*[<\"]([^>\"]+)[>\"]", hdr)
    check(incs == ["stddef.h", "stdint.h"], f"acuens_ui.h includes only stddef.h and stdint.h: {incs}")
    m = re.search(r"typedef enum aui_cmd_type \{(.*?)\} aui_cmd_type;", hdr, re.S)
    check(m is not None, "aui_cmd_type in the public header")
    prims = re.findall(r"(AUI_CMD_\w+)\s*=", m.group(1))
    check(prims == ["AUI_CMD_CLIP", "AUI_CMD_RECT", "AUI_CMD_PATH", "AUI_CMD_GLYPH", "AUI_CMD_IMAGE"], f"the five primitives: {prims}")
    check(re.search(r"\bwindows\.h|\bX11\b|Cocoa|HWND|Display\s*\*", hdr) is None, "no platform type in the public header")
    sources = []
    for d in ("src", "examples", "test", "include"):
        for f in sorted(os.listdir(os.path.join(root, d))):
            if f.endswith((".c", ".h", ".m")):
                sources.append(f"{d}/{f}")
    for p in sources:
        t = read(root, p)
        check(FOREIGN.search(t) is None, f"{p}: includes a third-party or forbidden library header")
        check(GNU.search(t) is None, f"{p}: defines _GNU_SOURCE (glibc symbol versions)")
        if not p.startswith("test/"):
            check(re.search(r"#\s*include\s*<math\.h>", t) is None, f"{p}: math.h (the Linux program must not need libm)")
        for inc in re.findall(r"#\s*(?:include|import)\s*<([^>]+)>", t):
            ok = inc in STD or inc in ALLOWED_PLATFORM.get(p, set())
            check(ok, f"{p}: <{inc}> is not on the allow-list")
    # every popup menu is the UI's own: no native one on any platform, no dead interface for it
    for p, apis in (("src/aui_plat_win.c", ("TrackPopupMenu", "CreatePopupMenu", "AppendMenu")),
                    ("src/aui_plat_mac.m", ("popUpMenuPositioningItem", "menuChosen")),
                    ("include/acuens_ui.h", ("aui_in_menu",)), ("src/aui_internal.h", ("native_menus", "aui_ctx_take_menu"))):
        t = read(root, p)
        for api in apis:
            check(api not in t, f"{p}: {api} (popup menus are drawn by the UI)")
    # the vector data holds geometry and nothing else: every string of the cursors is SVG path
    # data, and the icon table is the header's icon names, each with its path
    svgchars = re.compile(r"[MmLlHhVvCcSsQqTtAaZz0-9.,\- |#*]*")
    literal = re.compile(r'"((?:[^"\\\n]|\\.)*)"')  # a C string literal, as written
    code = re.sub(r"/\*.*?\*/|^#include[^\n]*", "", read(root, "src/aui_cursor.c"), flags=re.S | re.M)  # no comments, no includes
    lits = literal.findall(code)
    check(len(lits) >= 12, f"src/aui_cursor.c: the twelve cursor shapes found ({len(lits)} strings)")
    for lit in lits:
        check(svgchars.fullmatch(lit) is not None, f"src/aui_cursor.c: a string that is not SVG path data: {lit[:40]}")
    svg = read(root, "src/aui_svg.c")
    m = re.search(r"static const char ICONS\[\] =(.*?);\n", svg, re.S)
    check(m is not None, "src/aui_svg.c: the icon table")
    blob = "".join(literal.findall(m.group(1))).split("\\0")[:-1]  # name, path, name, path ...
    enum = re.search(r"enum aui_icon \{(.*?)\};", hdr, re.S).group(1)
    want = [n.lower().replace("_", "-") for n in re.findall(r"AUI_ICON_(\w+)", enum) if n != "COUNT"]
    check(blob[0::2] == want, f"the icon table's names are the header's icons, in order ({len(blob) // 2} of {len(want)})")
    for name, path in zip(blob[0::2], blob[1::2]):
        check(svgchars.fullmatch(path) is not None, f"icon {name}: its path is SVG path data only")
    rast = read(root, "src/aui_rast.c")
    check('__attribute__((target("avx2")))' in rast, "AVX2 code compiled per function (target attribute)")
    check("cpu_has_avx2" in rast and "xgetbv" in rast, "AVX2 chosen at run time (CPUID and XGETBV)")
    build = read(root, "build.sh")
    for name in ("build.sh", ".github/workflows/ci.yml", ".github/workflows/release.yml"):
        t = read(root, name)
        check(re.search(r"-mavx2|-march=|-mavx\b|-mfma", t) is None, f"{name}: no global AVX/-march flags")
        check(GNU.search(t) is None, f"{name}: defines _GNU_SOURCE")
    check("WARN=(-std=c99 -O2 -Wall -Wextra -Werror" in build, "build.sh: -std=c99 -O2 -Wall -Wextra -Werror")
    check("DEMO_MAX=262144" in build and "GLIBC_MAX=2.34" in build and "MACOS_MIN=12.0" in build, "build.sh: size, glibc and macOS gates")
    check(build.startswith("#!/usr/bin/env bash\n"), "build.sh: bash shebang")
    # Bash 3.2: no Bash 4 features; arrays that can be empty only expanded as ${a[@]+"${a[@]}"}
    for pat, what in ((r"declare\s+-A|local\s+-A", "associative arrays"), (r"\bmapfile\b|\breadarray\b", "mapfile"),
                      (r"\$\{\w+(,,|\^\^)", "case conversion"), (r"\|&", "|&"), (r"&>>", "&>>"), (r"\bcoproc\b", "coproc"),
                      (r"\$\{\w+\[-\d+\]\}", "negative array index")):
        check(re.search(pat, build) is None, f"build.sh: {what} (Bash 4+)")
    empty = set(re.findall(r"\b(\w+)=\(\)", build))
    for name in sorted(empty):
        for m in re.finditer(r'"\$\{' + name + r'\[@\]\}"', build):
            before = build[max(0, m.start() - len(name) - 8):m.start()]
            check(before.endswith("${" + name + "[@]+"), f"build.sh: {name} can be empty: expand as ${{{name}[@]+\"${{{name}[@]}}\"}}")
    # LF only
    files = subprocess.run(["git", "-C", root, "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
                           capture_output=True).stdout.decode().split("\0")
    for f in filter(None, files):
        if f.endswith((".png", ".bin")) or not os.path.isfile(os.path.join(root, f)):
            continue
        with open(os.path.join(root, f), "rb") as fh:
            check(b"\r" not in fh.read(), f"{f}: LF line endings")
    print(f"audit source: layout, public header (stddef.h, stdint.h), the five primitives, {len(sources)} C sources "
          f"without third-party headers, _GNU_SOURCE or libm, no native popup menu, icons and cursors that are geometry only, "
          f"AVX2 per function with run-time dispatch, "
          f"C99 -Wall -Wextra -Werror, Bash 3.2-safe build.sh, LF ({checks} checks)")


# ---------------------------------------------------------------- workflows

PINS = {
    "actions/checkout": "3d3c42e5aac5ba805825da76410c181273ba90b1",
    "actions/upload-artifact": "cf430e030ddbb5b0abf93d22962f4752f3646cd9",
    "actions/download-artifact": "9000827ccba6bdab643e8b6fd33ac0654aef8333",
    "actions/attest-build-provenance": "4d101475d8b20a2381f78447822ac1eab6504dd8",
}

# GitHub reads a workflow with a YAML parser and, on a syntax error, rejects the whole file: the
# run fails with no job. The errors a single line can hold are caught here, line by line, for
# the YAML the workflows use (block mappings and sequences; plain, quoted and block scalars; flow
# collections on one line). Comments and the lines of block scalars (| and >) are skipped.
#   ": " or a final ":" inside an unquoted value   mapping values are not allowed in this context
#   an unquoted value starting with an indicator   !tag &anchor *alias % @ ` , ] } and "- " "? " ": "
#   a quote or a flow collection left open, a bad block scalar header, a tab outside a comment or block scalar
#   a line indented under a value on the line above: a plain value goes on there, with the ": " rule
# The structure (indentation, a mapping mixed with a sequence) needs a parser: PyYAML, if installed.
YAML_KEY = re.compile(r":(?=[ \t]|$)")  # the colon of "key: value" and of "key:"
YAML_COMMENT = re.compile(r"[ \t]#")  # where a comment starts after a plain scalar
YAML_BLOCK = re.compile(r"[|>](?:[1-9][+-]?|[+-][1-9]?)?(?:[ \t]+#.*)?")
# The check is tried on these first, so that it cannot pass by finding nothing: (text, the lines
# it must report). Where PyYAML is installed, it must reject exactly the samples with errors.
YAML_SAMPLES = [
    ("- name: Benchmark (shared runners, informative)\n  run: a\n", []),
    ("- name: Benchmark (shared runners: informative)\n", [1]),
    ("name: ends with a colon:\n", [1]),
    ("a: 'b: c'\nd: \"e: f\" # g: h\ni: j # k: l\nm: c:d\n", []),
    ("run: |\n  echo a: b\n\n  - x: y: z\nnext: a: b\n", [5]),
    ("- |\n  a: b\n- >-\n  c: d\n", []),
    ("if: !cancelled()\nx: *alias\ny: @z\n", [1, 2, 3]),
    ("a: 'b\nc: [d, e\nf: |x\n", [1, 2, 3]),
    ("needs: [tag, build]\npermissions: {}\next: ''\n", []),
    ("\tname: a\nb: c\t# d\ne: f # g\th\n# i\tj\n", [1, 2]),
    ("on: x\n  workflow_dispatch:\n", [2]),
    ("a: 'b'\n  c: d\ne: [f]\n  g\n", [2, 4]),
    ("a: b\n  c d\n  - e [f] !g\n", []),
    ("a: b\n  c: d\n", [2]),
    ("- e\n  f\n- g\n", []),
]


def yaml_quoted_end(s):
    """The index after the quoted scalar that starts s, or -1 if it does not close on the line."""
    q, i = s[0], 1
    while i < len(s):
        if q == '"' and s[i] == "\\":
            i += 2
        elif s[i] == q and q == "'" and s[i + 1:i + 2] == "'":
            i += 2
        elif s[i] == q:
            return i + 1
        else:
            i += 1
    return -1


def yaml_value_error(v):
    """What is wrong with the value v (after "key:" or "- "), or None."""
    v = v.strip(" \t")
    if not v or v[0] == "#":
        return None
    if v[0] in "\"'":
        end = yaml_quoted_end(v)
        if end < 0:
            return "a quoted value that does not close on its line"
        rest = v[end:]
        if rest.strip(" \t") and not re.match(r"[ \t]+#", rest):
            return f"text after the quoted value: {rest.strip()!r}"
        return None
    if v[0] in "|>":
        return None if YAML_BLOCK.fullmatch(v) else f"a bad block scalar header {v!r}"
    text = YAML_COMMENT.split(v, 1)[0].rstrip(" \t")
    if v[0] in "[{":
        close = "]" if v[0] == "[" else "}"
        if not text.endswith(close) or text.count(v[0]) != text.count(close):
            return "a flow collection that does not close on its line"
        return None
    if v[0] in ",]}&*!%@`" or re.match(r"[-?:](?:[ \t]|$)", v):
        return f"the unquoted value {text!r} starts with the indicator {v[0]!r} (quote it)"
    return yaml_plain_error(text)


def yaml_plain_error(text):
    """The error in text, part of an unquoted value with its comment removed, or None."""
    if YAML_KEY.search(text):
        return (f"': ' or a final ':' inside the unquoted value {text!r}: mapping values are not allowed in this "
                f"context (quote the value or drop the colon)")
    return None


def yaml_errors(text):
    """The syntax errors of a workflow, as (line, what)."""
    errors, block = [], None  # block: inside a block scalar, whose lines are indented more than this
    under = None  # (column, quoted) of the value on the line above: a line indented more belongs to it
    for n, line in enumerate(text.split("\n"), 1):
        body = line.lstrip(" ")
        col = len(line) - len(body)
        if block is not None:
            if not body.strip(" \t") or col > block:
                continue
            block = None
        m = re.search(r"(?:^|[ \t])#", body)  # YAML parsers differ on tabs: spaces only, but in comments
        if "\t" in body[:m.end() - 1 if m else len(body)]:
            errors.append((n, "a tab outside a comment or block scalar"))
            continue
        if not body or body[0] == "#":
            continue
        if under is not None and col > under[0]:
            # a quoted value or a flow collection ends on its line; a plain value may go on, and its
            # next line is then part of it: the same rules apply ("key: a" over "  b: c" is an error)
            err = ("a line indented under a quoted value or flow collection" if under[1] else
                   yaml_plain_error(YAML_COMMENT.split(body, 1)[0].rstrip(" \t")))
            if err:
                errors.append((n, f"{err} (the line goes on with the value above)"))
            continue
        under = None
        dash = -1  # the column of the last "- " of the line
        while body == "-" or body.startswith(("- ", "-\t")):
            rest = body[1:].lstrip(" \t")
            dash, col, body = col, col + len(body) - len(rest), rest
        if not body or body[0] == "#":
            continue
        value, owner = body, dash  # owner: the column a block scalar's lines must exceed
        if body[0] in "\"'":
            end = yaml_quoted_end(body)
            after = body[end:].lstrip(" \t") if end > 0 else ""
            if YAML_KEY.match(after):
                value, owner = after[1:], col
        elif body[0] not in "[{":
            m = YAML_KEY.search(YAML_COMMENT.split(body, 1)[0])
            if m:
                value, owner = body[m.end():], col
        v = value.strip(" \t")
        err = yaml_value_error(v)
        if err:
            errors.append((n, err))
        elif v[:1] in ("|", ">"):
            block = owner
        elif v and v[0] != "#":
            under = (owner, v[0] in "\"'[{")
    return errors


def audit_workflows(d):
    ci = open(os.path.join(d, "ci.yml"), encoding="utf-8").read()
    rel = open(os.path.join(d, "release.yml"), encoding="utf-8").read()
    try:
        import yaml  # optional: where PyYAML is installed, it parses the workflows too
    except ImportError:
        yaml = None
    for text, lines in YAML_SAMPLES:
        got = [n for n, _ in yaml_errors(text)]
        check(got == lines, f"the YAML check on {text!r} reports lines {got}, not {lines}")
        if yaml is not None:
            try:
                yaml.safe_load(text)
                rejected = False
            except yaml.YAMLError:
                rejected = True
            check(rejected == bool(lines), f"PyYAML {'rejects' if rejected else 'accepts'} {text!r}")
    for name, y in (("ci.yml", ci), ("release.yml", rel)):
        errs = yaml_errors(y)
        check(not errs, f"{name}: YAML syntax: " + "; ".join(f"line {n}: {e}" for n, e in errs))
        if yaml is not None:
            try:
                doc = yaml.safe_load(y)
            except yaml.YAMLError as e:
                check(False, f"{name}: PyYAML: {e}")
            check(isinstance(doc, dict) and isinstance(doc.get("jobs"), dict), f"{name}: PyYAML reads a mapping with jobs")
        on = re.search(r"^on:\n((?:[ \t].*\n|\n)*?)^\S", y, re.M)
        check(on is not None, f"{name}: an on: block")
        triggers = re.findall(r"^  (\w[\w-]*):", on.group(1), re.M)
        check(triggers == ["workflow_dispatch"], f"{name}: started only by hand, triggers {triggers}")
        for bad in ("push:", "pull_request", "pull_request_target", "schedule:", "workflow_run", "release:"):
            check(re.search(r"^\s*" + re.escape(bad), y, re.M) is None, f"{name}: {bad}")
        uses = re.findall(r"uses:\s*(\S+)", y)
        check(uses, f"{name}: uses actions")
        for u in uses:
            m = re.fullmatch(r"([\w.-]+/[\w.-]+)@([0-9a-f]{40})", u)
            check(m is not None, f"{name}: {u} not pinned to a commit")
            check(PINS.get(m.group(1)) == m.group(2), f"{name}: {u} is not the agreed commit")
        for m in re.finditer(r"retention-days:\s*(\d+)", y):
            check(m.group(1) == "1", f"{name}: retention-days {m.group(1)}")
        check("persist-credentials: false" in y, f"{name}: checkout without persisted credentials")
        for os_ in ("ubuntu-24.04", "macos-26", "windows-latest"):
            check(os_ in y, f"{name}: runner {os_}")
        check(re.search(r"-mavx2", y) is None, f"{name}: no -mavx2")
    check(re.search(r"^permissions:\n  contents: read", ci, re.M) is not None, "ci.yml: contents: read")
    check(re.search(r"all_platforms:\n(?:.*\n)*?\s+default: false", ci) is not None, "ci.yml: all_platforms defaults to false")
    check("./build.sh test" in ci and "./build.sh audit" in ci, "ci.yml: tests and audit")
    check(re.search(r"^permissions: \{\}", rel, re.M) is not None, "release.yml: no default permissions")
    check(re.search(r"dry_run:\n(?:.*\n)*?\s+default: true", rel) is not None, "release.yml: dry_run defaults to true")
    check(re.search(r"tag:\n(?:.*\n)*?\s+required: true", rel) is not None, "release.yml: tag required")
    check(r"^v[0-9]+\.[0-9]+\.[0-9]+$" in rel, "release.yml: the tag is checked")
    check("publish:" in rel and "contents: write" in rel.split("publish:")[1], "a separate publish job")
    check(rel.count("contents: write") == 1, "only publish may write")
    check(f"actions/attest-build-provenance@{PINS['actions/attest-build-provenance']} # v4.2.2" in rel, "SLSA attestation v4.2.2")
    for f in ("aui-demo-$TAG-linux-x86_64", "aui-demo-$TAG-macos-arm64", "aui-demo-$TAG-windows-x86_64.exe", "SHA256SUMS.txt",
              "acuens-release.json"):
        check(f in rel, f"release asset {f}")
    for k in ('"name"', '"version"', '"tag"', '"commit"', '"license"', '"homepage"', '"repository"', '"artifacts"'):
        check(k in rel, f"acuens-release.json field {k}")
    print(f"audit workflows: ci.yml and release.yml are valid YAML (checked line by line, the check tried on "
          f"{len(YAML_SAMPLES)} samples first; PyYAML {'parses them too' if yaml else 'is not installed, not used'}), "
          "start only by hand (workflow_dispatch), actions pinned to the agreed "
          "commits, ubuntu-24.04 / macos-26 / windows-latest, artifacts kept 1 day, dry-run release with a separate "
          "publish job, SLSA attestation v4.2.2 and acuens-release.json")


# ---------------------------------------------------------------- privacy

# Generic leak patterns only. No person, account, repository or machine is named in this
# repository, in any form; lists of such names belong to the auditor, outside it. Each
# pattern is written so that its own source text does not match it.
LEAKS = [
    ("a Windows or MSYS user directory", re.compile(rb"\b[a-z]:[/\\]+(?:users|home)[/\\]", re.I)),
    ("an MSYS drive path to a user directory", re.compile(rb"/[a-z]/(?:users|home)/", re.I)),
    ("a Unix home directory", re.compile(rb"/(?:home|users)/[a-z0-9._-]+/", re.I)),
    ("a GitHub token", re.compile(rb"github_pat_[A-Za-z0-9_]{20,}|\bgh[pousr]_[A-Za-z0-9]{30,}")),
    ("a private key", re.compile(rb"-----BEGIN [A-Z ]*PRIVATE KEY-----")),
]
EMAIL = re.compile(rb"[A-Za-z0-9._%+-]+@[A-Za-z0-9.-]+\.[A-Za-z]{2,}")
EMAIL_OK = re.compile(rb"[0-9]+\+[a-z0-9-]+@users\.noreply\.github\.com|noreply@github\.com")
EXECUTABLE = {"build.sh", "test/audit.py", "test/x11_mock_test.py"}


def leaks(data):
    found = [what for what, rx in LEAKS if rx.search(data)]
    for m in EMAIL.finditer(data):
        if not EMAIL_OK.fullmatch(m.group(0)):
            found.append("an e-mail address other than a GitHub noreply address")
            break
    return found


def audit_privacy(root, identity_required=True):
    identity = "Acuens <367625276+acuens@users.noreply.github.com>"
    web_flow = "GitHub <noreply@github.com>"
    out = subprocess.run(["git", "-C", root, "ls-files", "-z", "--cached", "--others", "--exclude-standard"],
                         capture_output=True, check=True).stdout
    files = sorted(set(p for p in out.decode().split("\0") if p and os.path.isfile(os.path.join(root, p))))
    check(files, "git lists the files")
    for f in files:
        found = leaks(open(os.path.join(root, f), "rb").read()) + leaks(f.encode())
        check(not found, f"{f} contains {', '.join(found)}")
    # every object in the repository (all commits, trees and blobs ever stored), not only the current tree
    raw = subprocess.run(["git", "-C", root, "cat-file", "--batch-all-objects", "--batch"], capture_output=True).stdout
    nobj, p = 0, 0
    while p < len(raw):
        nl = raw.index(b"\n", p)
        sha, kind, size = raw[p:nl].split()
        body = raw[nl + 1:nl + 1 + int(size)]
        p = nl + 1 + int(size) + 1
        nobj += 1
        found = leaks(body)
        check(not found, f"git object {sha[:12].decode()} ({kind.decode()}) contains {', '.join(found)}")
    commits = 0
    log = subprocess.run(["git", "-C", root, "log", "--all", "--format=%an <%ae>%x00%cn <%ce>%x00%B%x01"],
                         capture_output=True, text=True, encoding="utf-8")
    if log.returncode == 0:
        for entry in filter(None, (e.strip() for e in log.stdout.split("\x01"))):
            author, committer, body = entry.split("\x00", 2)
            commits += 1
            if identity_required:
                check(author == identity and committer in (identity, web_flow), f"commit identity {author} / {committer}")
            found = leaks(body.encode())
            check(not found, f"a commit message contains {', '.join(found)}")
    modes = subprocess.run(["git", "-C", root, "ls-files", "-s"], capture_output=True, text=True).stdout
    for line in modes.splitlines():
        mode, _, _, path = line.split(None, 3)
        if path in EXECUTABLE:
            check(mode == "100755", f"{path} is executable in git (mode {mode})")
        else:
            check(mode == "100644", f"{path} is not executable in git (mode {mode})")
    print(f"audit privacy: {len(files)} files, {nobj} git objects and {commits} commits: 0 personal directory paths, "
          f"tokens, private keys or non-noreply e-mail addresses" +
          (f"; every commit by {identity}" if commits and identity_required else "") + "; file modes")


# ---------------------------------------------------------------- snapshots

def png_decode(path):
    """RGB(A) 8-bit PNG to (w, h, channels, rows of bytes); every chunk CRC checked"""
    b = open(path, "rb").read()
    check(b[:8] == b"\x89PNG\r\n\x1a\n", f"{path}: PNG signature")
    p, idat, ihdr, end = 8, b"", None, False
    while p < len(b):
        n, kind = struct.unpack(">I4s", b[p:p + 8])
        data = b[p + 8:p + 8 + n]
        crc = struct.unpack(">I", b[p + 8 + n:p + 12 + n])[0]
        check(zlib.crc32(kind + data) & 0xFFFFFFFF == crc, f"{path}: CRC of {kind}")
        if kind == b"IHDR":
            ihdr = struct.unpack(">IIBBBBB", data)
        elif kind == b"IDAT":
            idat += data
        elif kind == b"IEND":
            end = True
        p += 12 + n
    check(ihdr is not None and end, f"{path}: IHDR and IEND")
    w, h, depth, ctype, comp, filt, inter = ihdr
    check(depth == 8 and ctype in (2, 6) and comp == 0 and filt == 0 and inter == 0, f"{path}: 8-bit RGB(A), not interlaced")
    ch = 3 if ctype == 2 else 4
    raw = zlib.decompress(idat)
    stride = w * ch
    check(len(raw) == h * (stride + 1), f"{path}: image data size")
    # None, Sub and Up as whole-row big-integer arithmetic: bytewise addition without carries
    # (SWAR), Sub as a prefix sum in log2(width) steps; Average and Paeth byte by byte
    m7 = int.from_bytes(b"\x7f" * stride, "big")
    m8 = int.from_bytes(b"\x80" * stride, "big")

    def add(a, b):
        return ((a & m7) + (b & m7)) ^ ((a ^ b) & m8)

    rows, prev = [], bytes(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)]
        check(f <= 4, f"{path}: filter type {f}")
        if f == 1:
            s, k = int.from_bytes(line, "big"), 1
            while k * ch < stride:
                s = add(s, s >> (8 * ch * k))
                k *= 2
            line = s.to_bytes(stride, "big")
        elif f == 2:
            line = add(int.from_bytes(line, "big"), int.from_bytes(prev, "big")).to_bytes(stride, "big")
        elif f in (3, 4):
            out = bytearray(line)
            for i in range(stride):
                a = out[i - ch] if i >= ch else 0
                up = prev[i]
                c = prev[i - ch] if i >= ch else 0
                if f == 3:
                    out[i] = (out[i] + ((a + up) >> 1)) & 0xFF
                else:
                    pa, pb, pc = abs(up - c), abs(a - c), abs(a + up - 2 * c)
                    out[i] = (out[i] + (a if pa <= pb and pa <= pc else up if pb <= pc else c)) & 0xFF
            line = bytes(out)
        rows.append(line)
        prev = line
    return w, h, ch, rows


LIGHT = {"page": (0xF1, 0xED, 0xE5), "canvas": (0xFA, 0xF8, 0xF4), "hover": (0xF5, 0xF1, 0xE9), "red": (0xA3, 0x32, 0x1F),
         "line": (0xDC, 0xD6, 0xCA),
         "border": (194, 188, 177)}  # border: mix(line, muted, 0.28), the focused window's
DARK = {"page": (0x0B, 0x0D, 0x0E), "canvas": (0x11, 0x13, 0x15), "border": (69, 71, 73)}  # mix(line, muted, 0.35)


def audit_png(d):
    themes = {"demo-light.png": LIGHT, "demo-dark.png": DARK, "demo-type.png": LIGHT, "demo-image.png": DARK,
              "demo-menu.png": LIGHT, "demo-tooltip.png": LIGHT, "demo-icons.png": LIGHT, "demo-icons-dark.png": DARK}
    # the overview and the icons tab: a card at (24, 74)
    cards = ("demo-light.png", "demo-dark.png", "demo-menu.png", "demo-tooltip.png", "demo-icons.png", "demo-icons-dark.png")
    sizes, summary, rich = set(), [], ""
    for name, th in themes.items():
        page = th["page"]
        w, h, ch, rows = png_decode(os.path.join(d, name))
        sizes.add((w, h))
        s = w / 1280.0  # logical 1280 x 800
        check(w >= 1280 and abs(h / s - 800) < 1, f"{name}: {w} x {h} is 1280 x 800 at a scale")

        def px(x, y):
            o = int(x * s) * ch
            return tuple(rows[int(y * s)][o:o + 3])

        def phys(x, y):
            return tuple(rows[y][x * ch:x * ch + 3])
        check(px(5, 60) == page, f"{name}: page colour at (5, 60) is {px(5, 60)}, want {page}")
        if name in cards:
            check(px(24, 74) == th["canvas"], f"{name}: card colour at (24, 74) is {px(24, 74)}, want {th['canvas']}")
        # the window drawn whole by the UI: a border of exactly one pixel on all four sides
        for where, (x, y) in (("left", (0, h // 2)), ("right", (w - 1, h // 2)), ("top", (w // 2, 0)), ("bottom", (w // 2, h - 1))):
            check(phys(x, y) == th["border"], f"{name}: {where} border pixel {phys(x, y)}, want {th['border']}")
        check(phys(1, h // 2) == page, f"{name}: the border is one pixel wide ({phys(1, h // 2)} next to it)")
        # and its title bar's minimize, maximize and close glyphs, right-aligned in 42-unit buttons
        for label, lx, least in (("minimize", 1280 - 126, 10), ("maximize", 1280 - 84, 40), ("close", 1280 - 42, 40)):
            ink = 0
            for y in range(1, int(52 * s) - 2):
                r = rows[y]
                for x in range(int(lx * s), int((lx + 42) * s)):
                    c = r[x * ch:x * ch + 3]
                    ink += max(abs(c[k] - th["canvas"][k]) for k in range(3)) > 60
            check(ink >= least, f"{name}: the {label} button's glyph ({ink} pixels)")
        colours = set()
        for y in range(0, h, 3):
            r = rows[y]
            for x in range(0, w * ch, ch * 3):
                colours.add(r[x:x + 3])
        check(len(colours) > 300, f"{name}: {len(colours)} distinct colours: anti-aliased content")
        if name == "demo-image.png":
            vivid = 0
            for y in range(0, h, 4):
                r = rows[y]
                for x in range(0, w * ch, ch * 4):
                    c = r[x:x + 3]
                    vivid += max(c) - min(c) > 150
            check(vivid > 5000, f"{name}: the test image's saturated colours ({vivid} samples)")
        if name == "demo-type.png":
            # the multi-line rich text card under the type ramp (left column, from y 454): the
            # ==highlight== capsule (the accent, 36/255 over the card), the `code` capsules (the
            # tag colour in an outline of the line colour) and the paragraph in three lines or
            # more. Colour emoji depend on the fonts installed: counted, not required.
            acc, alpha, tag, line = (0xA8, 0x4C, 0x12), 36, (0xEF, 0xEB, 0xE2), th["line"]
            hl = tuple((acc[k] * alpha + th["canvas"][k] * (255 - alpha) + 127) // 255 for k in range(3))
            xs = range(int(36 * s), int(740 * s))

            def near(c, want):
                return all(abs(c[k] - want[k]) <= 3 for k in range(3))

            def longest(want, y0, y1):
                best = 0
                for y in range(int(y0 * s), int(y1 * s)):
                    r, n = rows[y], 0
                    for x in xs:
                        n = n + 1 if near(r[x * ch:x * ch + 3], want) else 0
                        best = max(best, n)
                return best / s
            hl_run, tag_run = longest(hl, 490, 660), longest(tag, 490, 660)
            check(hl_run >= 24, f"{name}: the highlight capsule ({hl_run:.0f} units of {hl} in a row)")
            outline = sum(1 for y in range(int(490 * s), int(660 * s)) for x in xs if tuple(rows[y][x * ch:x * ch + 3]) == line)
            check(tag_run >= 16 and outline >= 30, f"{name}: the code capsules ({tag_run:.0f} units of tag, {outline} outline pixels)")
            lines, inked = 0, False
            for y in range(int(494 * s), int(600 * s)):
                r = rows[y]
                ink = any(max(r[x * ch:x * ch + 3]) < 120 for x in xs)
                lines += ink and not inked
                inked = ink
            check(lines >= 3, f"{name}: the wrapped paragraph in {lines} lines")
            emoji = sum(1 for y in range(int(640 * s), int(760 * s)) for x in xs if max(rows[y][x * ch:x * ch + 3]) -
                        min(rows[y][x * ch:x * ch + 3]) > 80)
            rich = (f"; demo-type.png's rich text in {lines} lines, its highlight {hl_run:.0f} and code {tag_run:.0f} units "
                    f"wide, {emoji} colour emoji pixels")
        if name == "demo-menu.png":
            # the context menu: its hovered item, a run of the hover colour 160 units wide, and
            # the red "end process" item just above it, inside the card
            hover, best = th["hover"], (0, 0, 0)
            for y in range(h):
                r, n = rows[y], 0
                for x in range(w):
                    n = n + 1 if tuple(r[x * ch:x * ch + 3]) == hover else 0
                    if n > best[0]:
                        best = (n, x - n + 1, y)
            run, x0, y0 = best
            check(run >= int(150 * s), f"{name}: the hovered menu item ({run} pixels of the hover colour in a row)")
            top = y0
            while top > 0 and tuple(rows[top - 1][(x0 + 2) * ch:(x0 + 2) * ch + 3]) == hover:
                top -= 1
            red = sum(1 for y in range(max(0, top - int(30 * s)), top) for x in range(x0, x0 + run)
                      if tuple(rows[y][x * ch:x * ch + 3]) == th["red"])
            check(red >= 5, f"{name}: the danger item above the hovered one is red ({red} pixels)")
        if name == "demo-tooltip.png":
            # the dirty-region button's tooltip, a card right under the title bar button: the
            # strip of page between the title bar (52) and the cards (66) is the card's canvas,
            # text is drawn in it, and its outline runs along its bottom edge
            cx = 1280 - 135 - 8 - 32 - 6 - 16  # the button's centre: controls, gap, theme button, gap, half of it
            area = [(x, y) for y in range(int(53 * s), int(64 * s)) for x in range(int((cx - 50) * s), int((cx + 50) * s))]
            canvas = sum(1 for x, y in area if tuple(rows[y][x * ch:x * ch + 3]) == th["canvas"])
            check(canvas * 4 >= len(area), f"{name}: the tooltip card under the button ({canvas} of {len(area)} pixels canvas)")
            ink = sum(1 for y in range(int(50 * s), int(72 * s)) for x in range(int((cx - 80) * s), int((cx + 80) * s))
                      if max(rows[y][x * ch:x * ch + 3]) < 110)
            check(ink >= 100, f"{name}: the tooltip's text ({ink} ink pixels)")
            line, outline = th["line"], 0
            for y in range(int(66 * s), int(80 * s)):
                n = 0
                for x in range(int((cx - 120) * s), int((cx + 120) * s)):
                    n = n + 1 if tuple(rows[y][x * ch:x * ch + 3]) == line else 0
                    outline = max(outline, n)
            check(outline >= int(60 * s), f"{name}: the tooltip card's outline ({outline} pixels in a row)")
        if name in ("demo-icons.png", "demo-icons-dark.png"):
            # the fourth tab, in both themes: 61 icons in a grid of 76 x 62 cells, sixteen a row,
            # each with ink in its 22-unit box (dark ink on paper, light ink on the ink-black
            # card); below, twelve cursor cards, each preview with the cursor's dark body (on
            # paper) or its light rim (on ink), and the PROGRESS and WAIT cards with the clay of
            # their comets (a warm hue: red over green over blue)
            dark = th is DARK

            def inked(c):
                return min(c) > 150 if dark else max(c) < 110
            empty = []
            for i in range(61):
                x0, y0 = 32 + (i % 16) * 76 + 25, 108 + (i // 16) * 62 + 8
                ink = sum(1 for y in range(int(y0 * s), int((y0 + 22) * s)) for x in range(int(x0 * s), int((x0 + 22) * s))
                          if inked(rows[y][x * ch:x * ch + 3]))
                if ink < 8:
                    empty.append(i)
            check(not empty, f"{name}: every icon of the grid drawn (empty cells {empty})")
            top = 54 + 4 * 62
            cy, chh = 66 + top + 12 + 12 + 30, (720 - top - 12 - 24 - 30 - 12) / 2
            cw = (1216 - 60) / 6
            blank, clays = [], []
            for card in range(12):
                x0, y0 = 32 + (card % 6) * (cw + 12), cy + (card // 6) * (chh + 12)
                area = [rows[y][x * ch:x * ch + 3] for y in range(int((y0 + 30) * s), int((y0 + chh - 26) * s))
                        for x in range(int(x0 * s), int((x0 + cw) * s))]
                drawn = sum(1 for c in area if (min(c) > 200 if dark else max(c) < 60 or c[0] > 150 and c[1] < 90))  # or the red
                if drawn < 20:
                    blank.append(card)
                if card >= 10:
                    clay = sum(1 for c in area if c[0] > c[1] > c[2] and c[0] - c[2] > 60 and c[0] > 120)
                    clays.append(clay)
                    check(clay >= 40, f"{name}: the {'PROGRESS' if card == 10 else 'WAIT'} cursor's clay comets ({clay} pixels)")
            check(not blank, f"{name}: every cursor card shows its cursor (blank cards {blank})")
        summary.append(f"{name} {w}x{h} {len(colours)} colours")
    check(len(sizes) == 1, f"one size for all snapshots: {sizes}")
    print(f"audit png: {', '.join(summary)}; valid PNG (CRC, zlib, filters), theme page and card colours exact, 1-pixel "
          f"window border, title bar buttons, the context menu's hovered and danger items, the tooltip's card, text and outline, "
          f"the 61 icons and the 12 cursor previews in both themes, the animated cursors' clay comets{rich}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--source")
    ap.add_argument("--workflows")
    ap.add_argument("--privacy")
    ap.add_argument("--png")
    ap.add_argument("--any-author", action="store_true")
    a = ap.parse_args()
    if a.source:
        audit_source(a.source)
    if a.workflows:
        audit_workflows(a.workflows)
    if a.privacy:
        audit_privacy(a.privacy, not a.any_author)
    if a.png:
        audit_png(a.png)


if __name__ == "__main__":
    main()
