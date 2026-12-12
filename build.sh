#!/usr/bin/env bash
# Builds, tests and audits acuens/ui. Linux, macOS, Windows (MSYS2 or Git Bash with MinGW-w64).
# Runs under Bash 3.2 (macOS /bin/bash) to 5.x.
#
#   ./build.sh                 demo, test, audit
#   ./build.sh demo            build/aui_demo (build/aui_demo.exe on Windows): one stripped,
#                              hardened file under 256 KB that links system libraries only
#   ./build.sh test            unit tests (test/test_core.c, SIMD and pure C99 builds), the demo's
#                              --selftest and --snapshot with an independent PNG check; on Linux
#                              also the unit tests under ASan + UBSan and test/x11_mock_test.py
#   ./build.sh demo-bench      the demo's --bench (table frame, dirty refresh, glyphs, SIMD)
#   ./build.sh snapshot [DIR]  the five PNG snapshots (default build/snapshots)
#   ./build.sh audit [PART]    hard gates; PART: demo, source, workflows, privacy or all (default)
#
# Environment (all optional):
#   CC          C compiler. Default: cc (gcc on Windows)
#   PYTHON      Python 3.8+. Default: .venv's python, then python3, then python
#   SANITIZE=0  skip the ASan + UBSan unit tests on Linux
#   FUZZ        malformed-font vectors per seed font in the unit tests. Default: 400
#   XVFB=1      on Linux, also run the demo against a real Xvfb if one is found
#   AUDIT_IDENTITY=0  audit privacy without checking commit authors
set -euo pipefail
cd "$(dirname "$0")"

DEMO_MAX=262144   # bytes (256 KB)
MACOS_MIN=12.0    # oldest macOS the demo runs on, whatever SDK builds it
GLIBC_MAX=2.34    # newest glibc symbol version the Linux program may need
CORE_SRC=(src/aui_ttf.c src/aui_cmd.c src/aui_rast.c src/aui_ui.c src/aui_svg.c src/aui_cursor.c)
WARN=(-std=c99 -O2 -Wall -Wextra -Werror -ffp-contract=off -Iinclude)

die() { echo "build.sh: $*" >&2; exit 1; }

case "$(uname -s)" in
    MINGW* | MSYS* | CYGWIN*) OS=windows EXE=.exe ;;
    Darwin) OS=macos EXE='' ;;
    Linux) OS=linux EXE='' ;;
    *) die "unsupported system $(uname -s)" ;;
esac
DEMO=build/aui_demo$EXE

case $OS in
    windows) PLAT_SRC=(src/aui_plat_win.c) PLAT_LIBS=(-luser32 -lgdi32 -limm32 -lshell32 -ldwmapi) ;;
    macos) PLAT_SRC=(src/aui_plat_mac.m) PLAT_LIBS=(-framework Cocoa) ;;
    linux) PLAT_SRC=(src/aui_plat_x11.c) PLAT_LIBS=() ;;
esac

find_python() {
    local c
    for c in "${PYTHON:-}" .venv/bin/python .venv/Scripts/python.exe python3 python; do
        [ -n "$c" ] || continue
        # A python on PATH can be a stub that does not start: run it.
        if command -v "$c" >/dev/null 2>&1 && "$c" -c 'import sys; sys.exit(sys.version_info < (3, 8))' >/dev/null 2>&1; then
            echo "$c"
            return 0
        fi
    done
    return 1
}

compiler() {
    local cc=${CC:-cc}
    if [ "$OS" = windows ]; then
        cc=${CC:-gcc}
        "$cc" -dumpmachine 2>/dev/null | grep -Eq 'mingw|windows-gnu' ||
            die "on Windows, CC must be a MinGW-w64 gcc or clang (got $("$cc" -dumpmachine 2>&1))"
    fi
    echo "$cc"
}

is_clang() {
    local defs
    # read whole before matching: no `| grep -q` under pipefail. The empty input comes from
    # the shell's redirection, not from a /dev/null argument: with MSYS2_ARG_CONV_EXCL="*" a
    # native Windows compiler would get the literal path and fail
    defs=$("$1" -dM -E -x c - </dev/null 2>/dev/null || true)
    case $defs in *__clang__*) return 0 ;; *) return 1 ;; esac
}

build_demo() {
    local cc flags=("${WARN[@]}" -ffunction-sections -fdata-sections)
    cc=$(compiler)
    mkdir -p build
    case $OS in
        linux)
            # No _GNU_SOURCE anywhere: glibc 2.38+ would redirect symbols past GLIBC_2.34.
            # -U first: some distributions' gcc already define _FORTIFY_SOURCE=3.
            flags+=(-fPIE -pie -fstack-protector-strong -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2
                "-Wl,--gc-sections" "-Wl,-z,relro" "-Wl,-z,now" "-Wl,-z,noexecstack" -s) ;;
        macos)
            # Without a deployment target the binary is marked for the SDK's macOS.
            flags+=("-mmacosx-version-min=$MACOS_MIN" -fstack-protector-strong -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=2
                -fobjc-arc "-Wl,-dead_strip") ;;
        windows)
            # Static runtime (no libgcc / libwinpthread DLLs), GUI subsystem, ASLR and DEP.
            # No -fstack-protector: MinGW's libssp would import ADVAPI32. AVX2 is compiled per
            # function and chosen at run time. GCC assumes 32-byte aligned stacks for AVX
            # spills, Windows gives 16: its assembler is told to emit unaligned moves. Clang
            # realigns the stack itself, and its assembler has no such option.
            flags+=(-static -s -mwindows "-Wl,--gc-sections" "-Wl,--dynamicbase" "-Wl,--nxcompat" "-Wl,--high-entropy-va")
            if ! is_clang "$cc"; then flags+=("-Wa,-muse-unaligned-vector-move"); fi ;;
    esac
    # PLAT_LIBS is empty on Linux; macOS's /bin/bash 3.2 calls "${a[@]}" of an empty array
    # unbound under set -u, hence the ${a[@]+"${a[@]}"} form throughout.
    "$cc" "${flags[@]}" -o "$DEMO" examples/aui_demo.c "${CORE_SRC[@]}" "${PLAT_SRC[@]}" "${PLAT_LIBS[@]+"${PLAT_LIBS[@]}"}"
    if [ "$OS" = macos ]; then
        strip "$DEMO"
        # strip invalidates the linker's ad-hoc signature; Apple silicon kills an arm64 binary
        # whose signature is invalid: sign it again (ad hoc).
        codesign --force --sign - "$DEMO"
    fi
    echo "demo: $DEMO $(wc -c < "$DEMO" | tr -d ' ') bytes ($("$DEMO" --version))"
}

# test_core links the core, the platform file and the test; console program on Windows
build_test() {
    local cc out=$1 extra=()
    shift
    cc=$(compiler)
    if [ $# -gt 0 ]; then extra=("$@"); fi
    if [ "$OS" = macos ]; then extra+=(-fobjc-arc); fi
    "$cc" "${WARN[@]}" "${extra[@]+"${extra[@]}"}" -o "$out" test/test_core.c "${CORE_SRC[@]}" "${PLAT_SRC[@]}" \
        "${PLAT_LIBS[@]+"${PLAT_LIBS[@]}"}"
}

sanitizers_work() {
    local cc
    cc=$(compiler)
    echo 'int main(void){return 0;}' > build/san_probe.c
    "$cc" -fsanitize=address,undefined -o build/san_probe build/san_probe.c >/dev/null 2>&1 && ./build/san_probe
}

run_tests() {
    local py fuzz=${FUZZ:-400}
    py=$(find_python) || die "test: needs Python 3.8+ (set PYTHON)"
    mkdir -p build
    build_test "build/test_core$EXE"
    "./build/test_core$EXE" --fuzz "$fuzz"
    # the pure C99 build: scalar kernels and the Newton square root, the same expectations
    build_test "build/test_core_c99$EXE" -DAUI_NO_SIMD
    "./build/test_core_c99$EXE" --fuzz 100
    if [ "$OS" = linux ] && [ "${SANITIZE:-1}" != 0 ]; then
        if sanitizers_work; then
            build_test build/test_core_asan -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=all
            ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1 ./build/test_core_asan --fuzz "$fuzz"
        else
            die "test: the compiler cannot build with -fsanitize=address,undefined (SANITIZE=0 to skip)"
        fi
    fi
    build_demo # never test a stale binary
    "$DEMO" --selftest
    rm -rf build/test-snapshots
    "$DEMO" --snapshot build/test-snapshots --scale 1.5
    "$py" -I test/audit.py --png build/test-snapshots
    if [ "$OS" = linux ]; then
        "$py" -I test/x11_mock_test.py "$DEMO" ${XVFB:+--xvfb}
    fi
}

snapshot() {
    local dir=${1:-build/snapshots} py
    [ -x "$DEMO" ] || build_demo
    "$DEMO" --snapshot "$dir" --scale "${SCALE:-1.5}"
    if py=$(find_python); then "$py" -I test/audit.py --png "$dir"; fi
}

# libraries, hardening, size and --selftest of the demo
audit_demo() {
    local size libs bad
    [ -x "$DEMO" ] || die "audit demo: no $DEMO (./build.sh demo)"
    size=$(wc -c < "$DEMO" | tr -d ' ')
    [ "$size" -lt "$DEMO_MAX" ] || die "audit demo: $DEMO is $size bytes, limit $DEMO_MAX"
    case $OS in
        linux)
            # Each readelf output is read whole before it is searched: no `| grep -q` under
            # pipefail, and -W, as readelf otherwise truncates long names.
            local re=readelf hdr dyn seg syms stack glibc
            command -v readelf >/dev/null 2>&1 || re=llvm-readelf
            hdr=$("$re" -hW "$DEMO")
            dyn=$("$re" -dW "$DEMO")
            seg=$("$re" -lW "$DEMO")
            syms=$("$re" --dyn-syms -W "$DEMO")
            libs=$(sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' <<<"$dyn")
            bad=$(grep -v -x -E 'libc\.so\.6' <<<"$libs" || true)
            [ -z "$bad" ] || die "audit demo: links $bad (allowed: libc.so.6)"
            if ! grep -q 'Type: *DYN' <<<"$hdr" || ! grep -q 'FLAGS_1.*PIE' <<<"$dyn"; then die "audit demo: not a PIE"; fi
            grep -q GNU_RELRO <<<"$seg" || die "audit demo: no RELRO"
            stack=$(grep GNU_STACK <<<"$seg" || true)
            if [ -z "$stack" ] || [[ $stack == *RWE* ]]; then die "audit demo: executable or unmarked stack"; fi
            grep -q 'BIND_NOW\|FLAGS_1.*NOW' <<<"$dyn" || die "audit demo: no BIND_NOW"
            grep -q '__stack_chk_fail' <<<"$syms" || die "audit demo: no stack protector"
            glibc=$(grep -o 'GLIBC_[0-9][0-9.]*' <<<"$syms" | sed 's/GLIBC_//' | sort -u -t. -k1,1n -k2,2n -k3,3n | tail -n 1)
            [ "$(printf '%s\n%s\n' "$glibc" "$GLIBC_MAX" | sort -t. -k1,1n -k2,2n -k3,3n | tail -n 1)" = "$GLIBC_MAX" ] ||
                die "audit demo: needs GLIBC_$glibc, newer than GLIBC_$GLIBC_MAX"
            echo "  readelf -d NEEDED: $(tr '\n' ' ' <<<"$libs"); PIE, RELRO, BIND_NOW, GNU_STACK RW, stack protector; newest symbol version GLIBC_${glibc:-none}" ;;
        macos)
            local lc arch minos sdk
            libs=$(otool -L "$DEMO" | tail -n +2 | awk '{print $1}')
            bad=$(grep -v -x -E '/System/Library/Frameworks/[A-Za-z]+\.framework/Versions/[A-Z]/[A-Za-z]+|/usr/lib/libSystem\.B\.dylib|/usr/lib/libobjc\.A\.dylib' <<<"$libs" || true)
            [ -z "$bad" ] || die "audit demo: links $bad (allowed: system frameworks, libSystem, libobjc)"
            lc=$(otool -l "$DEMO")
            minos=$(awk '$1 == "minos" { print $2; exit }' <<<"$lc")
            sdk=$(awk '$1 == "sdk" { print $2; exit }' <<<"$lc")
            [ "$minos" = "$MACOS_MIN" ] || die "audit demo: deployment target is macOS ${minos:-unknown}, want $MACOS_MIN"
            codesign --verify --strict "$DEMO" || die "audit demo: invalid code signature (Apple silicon would kill it)"
            arch=$(lipo -archs "$DEMO" 2>/dev/null || echo unknown)
            echo "  otool -L: $(tr '\n' ' ' <<<"$libs"); arch $arch; minos $minos (sdk ${sdk:-unknown}); ad-hoc signature valid" ;;
        windows)
            local od=objdump pe
            command -v objdump >/dev/null 2>&1 || od=llvm-objdump
            pe=$("$od" -p "$DEMO" | tr -d '\r')
            libs=$(sed -n 's/^[[:space:]]*DLL Name: \(.*\)$/\1/p' <<<"$pe")
            [ -n "$libs" ] || die "audit demo: could not read the import table of $DEMO"
            bad=$(grep -v -i -x -E 'kernel32\.dll|user32\.dll|gdi32\.dll|imm32\.dll|shell32\.dll|dwmapi\.dll|msvcrt\.dll|ucrtbase\.dll|api-ms-win-crt-[a-z0-9-]+\.dll' <<<"$libs" || true)
            [ -z "$bad" ] || die "audit demo: imports $(tr '\n' ' ' <<<"$bad")(allowed: KERNEL32 USER32 GDI32 IMM32 SHELL32 DWMAPI and the C runtime)"
            if grep -i -E 'libgcc|libwinpthread|libstdc\+\+|d2d1|dwrite|ole32|advapi32' <<<"$libs"; then die "audit demo: forbidden DLL"; fi
            grep -q 'HIGH_ENTROPY_VA' <<<"$pe" && grep -q 'DYNAMIC_BASE' <<<"$pe" && grep -q 'NX_COMPAT' <<<"$pe" ||
                die "audit demo: missing ASLR (DYNAMIC_BASE, HIGH_ENTROPY_VA) or DEP (NX_COMPAT)"
            echo "  objdump -p DLL Name: $(tr '\n' ' ' <<<"$libs"); DYNAMIC_BASE, HIGH_ENTROPY_VA, NX_COMPAT" ;;
    esac
    "$DEMO" --selftest >/dev/null || die "audit demo: --selftest failed"
    echo "audit demo: $DEMO $size bytes (< $DEMO_MAX), system libraries only, --selftest PASS"
}

audit() {
    local py
    py=$(find_python) || die "audit: needs Python 3.8+"
    case ${1:-all} in
        demo) audit_demo ;;
        source) "$py" -I test/audit.py --source . ;;
        workflows) "$py" -I test/audit.py --workflows .github/workflows ;;
        privacy)
            if [ "${AUDIT_IDENTITY:-1}" = 0 ]; then "$py" -I test/audit.py --privacy . --any-author
            else "$py" -I test/audit.py --privacy .; fi ;;
        all)
            audit_demo
            "$py" -I test/audit.py --source . --workflows .github/workflows
            audit privacy
            echo "audit: all gates PASS" ;;
        *) die "audit: unknown part $1 (demo, source, workflows, privacy, all)" ;;
    esac
}

case ${1:-all} in
    demo) build_demo ;;
    test) run_tests ;;
    demo-bench) build_demo; "$DEMO" --bench ;;
    snapshot) snapshot "${2:-}" ;;
    audit) audit "${2:-all}" ;;
    all) build_demo; run_tests; audit all ;;
    *) die "unknown command $1 (demo, test, demo-bench, snapshot, audit)" ;;
esac
