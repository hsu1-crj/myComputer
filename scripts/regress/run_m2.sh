#!/usr/bin/env bash
# scripts/regress/run_m2.sh - M2 (framebuffer / keyboard / host-time / MIPS)
# automated regression suite.
#
#   1) Guest ELF hygiene: build/m2_demo.elf, build/m2_bench.elf
#      (32-bit RV32IM_Zicsr only, 0 gp refs, 0 soft-arith helpers, entry 0x80000000)
#   2) Host pure-C11 hygiene on emu/*.c emu/*.h (no getopt / clock_gettime /
#      strdup / <unistd.h> / POSIX headers; every fopen uses a binary mode)
#   3) guest/isa-tests/m2_faults/*.S: exact mcause + mtval, mmio_rw_semantics exit 0
#   4) Headless m2_demo.elf scripted-key test (PPM frame sequence, SHA-256 scene
#      comparisons, determinism across runs)
#   5) m2_bench.elf: exit 0, valid PPM, MIPS >= 25.0 (stderr), QOI page < 500 ms
#   6) (Only if linked against libSDL2) SDL_VIDEODRIVER=dummy windowed launch

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

EMU="${EMU:-build/mycomputer}"
GUEST_CC="${GUEST_CC:-clang}"
OBJDUMP="${OBJDUMP:-llvm-objdump}"
PYTHON="${PYTHON:-python3}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"
MIN_MIPS="${MIN_MIPS:-25.0}"
MAX_QOI_MS="${MAX_QOI_MS:-500}"

DEMO_ELF="build/m2_demo.elf"
BENCH_ELF="build/m2_bench.elf"
FRAME_PREFIX="build/m2_frame"
FRAME2_PREFIX="build/m2_frame_ext"
BENCH_PPM="build/m2_bench.ppm"
FAULTS_SRC_DIR="guest/isa-tests/m2_faults"
FAULTS_OUT_DIR="build/isa-tests/m2_faults"

FB_W=960
FB_H=540
PPM_HDR_LEN=15                                   # "P6\n960 540\n255\n"
PPM_SIZE=$((PPM_HDR_LEN + FB_W * FB_H * 3))      # 1555215

COMMON_ASM_FLAGS=(
    --target=riscv32
    -march=rv32im_zicsr
    -mabi=ilp32
    -mstrict-align
    -mno-relax
    -ffreestanding
    -nostdlib
    -Icommon
    -Iguest/isa-tests
    -fuse-ld=lld
    -T guest/common/link_kernel.ld
)

HYG_PASS=0;   HYG_FAIL=0
FAULT_PASS=0; FAULT_FAIL=0
DEMO_PASS=0;  DEMO_FAIL=0
BENCH_PASS=0; BENCH_FAIL=0
SDL_PASS=0;   SDL_FAIL=0; SDL_SKIP=0
FAILED_NAMES=()

record_pass() {
    local cat="$1" name="$2" detail="$3"
    case "$cat" in
        hyg)   HYG_PASS=$((HYG_PASS + 1)) ;;
        fault) FAULT_PASS=$((FAULT_PASS + 1)) ;;
        demo)  DEMO_PASS=$((DEMO_PASS + 1)) ;;
        bench) BENCH_PASS=$((BENCH_PASS + 1)) ;;
        sdl)   SDL_PASS=$((SDL_PASS + 1)) ;;
    esac
    printf '  [PASS] %-40s %s\n' "$name" "$detail"
}

record_fail() {
    local cat="$1" name="$2" reason="$3"
    case "$cat" in
        hyg)   HYG_FAIL=$((HYG_FAIL + 1)) ;;
        fault) FAULT_FAIL=$((FAULT_FAIL + 1)) ;;
        demo)  DEMO_FAIL=$((DEMO_FAIL + 1)) ;;
        bench) BENCH_FAIL=$((BENCH_FAIL + 1)) ;;
        sdl)   SDL_FAIL=$((SDL_FAIL + 1)) ;;
    esac
    FAILED_NAMES+=("$name ($reason)")
    printf '  [FAIL] %-40s %s\n' "$name" "$reason"
}

# run_emu <stdout-file> <stderr-file> <args...> ; sets RC (124 = timeout)
run_emu() {
    local out="$1" err="$2"
    shift 2
    set +e
    timeout "$RUN_TIMEOUT" "$EMU" "$@" >"$out" 2>"$err"
    RC=$?
    set -e
}

# run_emu_headless: same, but with no display server reachable at all.
run_emu_headless() {
    local out="$1" err="$2"
    shift 2
    set +e
    env -u DISPLAY -u WAYLAND_DISPLAY SDL_VIDEODRIVER=offscreen-not-allowed \
        timeout "$RUN_TIMEOUT" "$EMU" "$@" >"$out" 2>"$err"
    RC=$?
    set -e
}

rc_reason() {
    if [ "$1" -eq 124 ]; then echo "timeout after ${RUN_TIMEOUT}s"; else echo "exit=$1"; fi
}

check_elf_hygiene() {
    local elf="$1"
    local expected_entry="$2"
    local disasm insn_lines bad_width bad_c_mnem body_lines bad_gp syms bad_helper hdr

    disasm="$("$OBJDUMP" -d "$elf")"
    insn_lines="$(printf '%s\n' "$disasm" | grep -E '^[[:space:]]*[0-9a-fA-F]+:[[:space:]]+' || true)"
    if [ -z "$insn_lines" ]; then
        echo "no disassembled instructions found"
        return 1
    fi
    bad_width="$(printf '%s\n' "$insn_lines" | grep -Ev '^[[:space:]]*[0-9a-fA-F]+:[[:space:]]+[0-9a-fA-F]{8}([[:space:]]+|$)' || true)"
    if [ -n "$bad_width" ]; then
        echo "compressed / non-32-bit instruction detected: $(printf '%s\n' "$bad_width" | head -n 1)"
        return 1
    fi
    bad_c_mnem="$(printf '%s\n' "$insn_lines" | grep -E '^[[:space:]]*[0-9a-fA-F]+:[[:space:]]+[0-9a-fA-F]{8}[[:space:]]+c\.' || true)"
    if [ -n "$bad_c_mnem" ]; then
        echo "compressed c.* mnemonic detected: $(printf '%s\n' "$bad_c_mnem" | head -n 1)"
        return 1
    fi
    body_lines="$(printf '%s\n' "$disasm" | tail -n +3)"
    bad_gp="$(printf '%s\n' "$body_lines" | grep -E '\bgp\b' || true)"
    if [ -n "$bad_gp" ]; then
        echo "forbidden gp reference detected: $(printf '%s\n' "$bad_gp" | head -n 1)"
        return 1
    fi
    syms="$("$OBJDUMP" -t "$elf" 2>/dev/null || true)"
    bad_helper="$(printf '%s\n%s\n' "$body_lines" "$syms" | grep -E '\b(__mulsi3|__divsi3|__udivsi3|__modsi3|__umodsi3|__muldi3|__divdi3|__udivdi3|__moddi3|__umoddi3|__udivmoddi4|__divmoddi4|__ashldi3|__ashrdi3|__lshrdi3)\b' || true)"
    if [ -n "$bad_helper" ]; then
        echo "forbidden software arithmetic helper detected: $(printf '%s\n' "$bad_helper" | head -n 1)"
        return 1
    fi
    if ! "$OBJDUMP" -f "$elf" | grep -Eiq 'file format elf32-littleriscv'; then
        echo "not an elf32-littleriscv object"
        return 1
    fi
    hdr="$("$OBJDUMP" -f "$elf")"
    if ! printf '%s\n' "$hdr" | grep -Eiq "start address:[[:space:]]*${expected_entry}$"; then
        echo "expected entry ${expected_entry}, got: $(printf '%s\n' "$hdr" | grep -Ei 'start address' || true)"
        return 1
    fi
    return 0
}

# ppm_check <file> : validates exact P6 960x540 header, exact size and
# non-blank content (>= 8 distinct colours, not single-colour).
# Prints "<sha256> <distinct_colours>" on success, a reason on failure.
ppm_check() {
    "$PYTHON" - "$1" "$FB_W" "$FB_H" <<'PYEOF'
import hashlib, sys
path, w, h = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
try:
    data = open(path, "rb").read()
except OSError as e:
    print("cannot open: %s" % e); sys.exit(1)
hdr = b"P6\n%d %d\n255\n" % (w, h)
if not data.startswith(hdr):
    print("bad PPM header %r (expected %r)" % (data[:len(hdr)], hdr)); sys.exit(1)
exp = len(hdr) + w * h * 3
if len(data) != exp:
    print("bad PPM size %d (expected %d)" % (len(data), exp)); sys.exit(1)
px = data[len(hdr):]
colours = set()
step = 3 * 7  # sample every 7th pixel (fast, still covers the whole frame)
for i in range(0, len(px), step):
    colours.add(px[i:i + 3])
    if len(colours) > 4096:
        break
if len(colours) < 8:
    print("frame looks blank (only %d distinct colours sampled)" % len(colours)); sys.exit(1)
print("%s %d" % (hashlib.sha256(data).hexdigest(), len(colours)))
PYEOF
}

if [ ! -x "$EMU" ]; then
    echo "[run_m2] ERROR: emulator binary '$EMU' not found or not executable." >&2
    exit 1
fi
if ! command -v "$PYTHON" >/dev/null 2>&1; then
    echo "[run_m2] ERROR: '$PYTHON' is required for PPM / source analysis." >&2
    exit 1
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

# ---------------------------------------------------------------------------
# 1. Guest ELF hygiene + host pure-C11 hygiene
# ---------------------------------------------------------------------------
echo "[run_m2] (1/6) Guest ELF hygiene & host pure-C11 hygiene ..."

for elf in "$DEMO_ELF" "$BENCH_ELF"; do
    name="$(basename "$elf") (hygiene)"
    if [ ! -f "$elf" ]; then
        record_fail hyg "$name" "missing $elf"
    elif reason="$(check_elf_hygiene "$elf" 0x80000000)"; then
        record_pass hyg "$name" "(32-bit RV32IM_Zicsr, 0 gp, 0 helpers, entry 0x80000000)"
    else
        record_fail hyg "$name" "$reason"
    fi
done

# Host hygiene: strip comments (keep string literals) and scan for POSIX-only
# APIs and non-binary fopen modes.
if host_report="$("$PYTHON" - emu/*.c emu/*.h <<'PYEOF'
import re, sys

def strip_comments(src):
    out, i, n = [], 0, len(src)
    while i < n:
        c = src[i]
        if src.startswith("//", i):
            j = src.find("\n", i)
            i = n if j < 0 else j
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            seg = src[i:(n if j < 0 else j + 2)]
            out.append("\n" * seg.count("\n"))
            i = n if j < 0 else j + 2
        elif c in "\"'":
            j = i + 1
            while j < n and src[j] != c:
                j += 2 if src[j] == "\\" else 1
            out.append(src[i:j + 1]); i = j + 1
        else:
            out.append(c); i += 1
    return "".join(out)

banned = [
    (r"\bgetopt(_long)?\s*\(", "getopt()"),
    (r"\bclock_gettime\s*\(", "clock_gettime()"),
    (r"\bgettimeofday\s*\(", "gettimeofday()"),
    (r"\bu?sleep\s*\(", "sleep()/usleep()"),
    (r"\bnanosleep\s*\(", "nanosleep()"),
    (r"\bstrn?dup\s*\(", "strdup()/strndup()"),
    (r"\bmmap\s*\(", "mmap()"),
    (r"#\s*include\s*<unistd\.h>", "<unistd.h>"),
    (r"#\s*include\s*<sys/[a-z_]+\.h>", "<sys/*.h>"),
    (r"#\s*include\s*<(pthread|fcntl|dirent|termios|getopt)\.h>", "POSIX header"),
]
errors, nfopen = [], 0
for path in sys.argv[1:]:
    src = strip_comments(open(path, "r", encoding="utf-8", errors="replace").read())
    for ln, line in enumerate(src.split("\n"), 1):
        code = re.sub(r'"(\\.|[^"\\])*"', '""', line)
        for pat, what in banned:
            if re.search(pat, code):
                errors.append("%s:%d uses %s" % (path, ln, what))
        for m in re.finditer(r"\bfopen\s*\(", line):
            nfopen += 1
            rest = line[m.end():]
            mm = re.search(r",\s*\"([^\"]*)\"\s*\)", rest)
            if not mm:
                errors.append("%s:%d fopen mode not a string literal" % (path, ln))
            elif "b" not in mm.group(1):
                errors.append("%s:%d fopen mode \"%s\" is not binary (rb/wb)" % (path, ln, mm.group(1)))
if errors:
    print("; ".join(errors)); sys.exit(1)
print("%d files, %d fopen calls all binary" % (len(sys.argv) - 1, nfopen))
PYEOF
)"; then
    record_pass hyg "host emu/*.c emu/*.h pure-C11" "($host_report)"
else
    record_fail hyg "host emu/*.c emu/*.h pure-C11" "$host_report"
fi

# ---------------------------------------------------------------------------
# 2. M2 fault / MMIO-semantics unit tests
# ---------------------------------------------------------------------------
echo "[run_m2] (2/6) Building & running ${FAULTS_SRC_DIR}/*.S ..."
mkdir -p "$FAULTS_OUT_DIR"

# name -> "mcause mtval" ; "0" = must exit 0 (no fault)
declare -A FAULT_EXPECT=(
    [fetch_fb_fault]="1 0x20000000"
    [misaligned_fb_lw]="4 0x20000002"
    [misaligned_fb_sw]="6 0x20000002"
    [mmio_byte_load_kbd]="5 0x10000010"
    [mmio_byte_store_fbctrl]="7 0x10000020"
    [mmio_rw_semantics]="0"
)

for req in "${!FAULT_EXPECT[@]}"; do
    if [ ! -f "${FAULTS_SRC_DIR}/${req}.S" ]; then
        record_fail fault "$req" "missing ${FAULTS_SRC_DIR}/${req}.S"
    fi
done

shopt -s nullglob
for src in "${FAULTS_SRC_DIR}"/*.S; do
    name="$(basename "$src" .S)"
    elf="${FAULTS_OUT_DIR}/${name}.elf"
    if ! "$GUEST_CC" "${COMMON_ASM_FLAGS[@]}" "$src" -o "$elf" 2>"$TMP_DIR/cc.err"; then
        record_fail fault "$name" "compile failed: $(head -n 1 "$TMP_DIR/cc.err")"
        continue
    fi
    if ! reason="$(check_elf_hygiene "$elf" 0x80000000)"; then
        record_fail fault "$name" "hygiene: $reason"
        continue
    fi
    expect="${FAULT_EXPECT[$name]:-0}"
    run_emu_headless "$TMP_DIR/f.out" "$TMP_DIR/f.err" --headless "$elf"
    if [ "$expect" = "0" ]; then
        if [ "$RC" -eq 0 ]; then
            record_pass fault "$name" "(exit 0)"
        else
            record_fail fault "$name" "$(rc_reason "$RC") (expected 0): $(head -n 1 "$TMP_DIR/f.err")"
        fi
        continue
    fi
    cause="${expect%% *}"
    mtval="${expect##* }"
    if [ "$RC" -eq 0 ]; then
        record_fail fault "$name" "expected fault mcause=$cause, got exit=0"
    elif [ "$RC" -eq 124 ]; then
        record_fail fault "$name" "$(rc_reason "$RC")"
    elif ! grep -Eq "mcause=${cause}\b" "$TMP_DIR/f.err"; then
        record_fail fault "$name" "exit=$RC but stderr missing mcause=$cause: $(head -n 1 "$TMP_DIR/f.err")"
    elif ! grep -Eiq "mtval=${mtval}\b" "$TMP_DIR/f.err"; then
        record_fail fault "$name" "mcause=$cause OK but mtval!=$mtval: $(head -n 1 "$TMP_DIR/f.err")"
    else
        record_pass fault "$name" "(exit $RC, mcause=$cause, mtval=$mtval)"
    fi
done
shopt -u nullglob

# ---------------------------------------------------------------------------
# 3. Headless m2_demo.elf scripted-key test
# ---------------------------------------------------------------------------
echo "[run_m2] (3/6) Headless m2_demo.elf (--inject-keys right,right,left,esc) ..."

declare -a H=()
if [ ! -f "$DEMO_ELF" ]; then
    record_fail demo "m2_demo headless run" "missing $DEMO_ELF"
else
    rm -f "${FRAME_PREFIX}"_*.ppm
    run_emu_headless "$TMP_DIR/demo.out" "$TMP_DIR/demo.err" \
        --headless --dump-fb-seq "$FRAME_PREFIX" --inject-keys right,right,left,esc "$DEMO_ELF"
    if [ "$RC" -ne 0 ]; then
        record_fail demo "m2_demo headless run" "$(rc_reason "$RC") (expected 0): $(head -n 1 "$TMP_DIR/demo.err")"
    elif [ ! -s "$TMP_DIR/demo.out" ]; then
        record_fail demo "m2_demo headless run" "no UART banner on stdout"
    else
        record_pass demo "m2_demo headless run" "(exit 0, UART: $(head -n 1 "$TMP_DIR/demo.out" | tr -d '\r' | cut -c1-40))"
    fi

    nframes="$(ls "${FRAME_PREFIX}"_*.ppm 2>/dev/null | wc -l || true)"
    if [ "$nframes" -ne 4 ]; then
        record_fail demo "m2_demo frame count" "found $nframes ${FRAME_PREFIX}_*.ppm (expected exactly 4: 000..003)"
    else
        record_pass demo "m2_demo frame count" "(4 frames 000..003)"
    fi

    frames_ok=1
    for i in 0 1 2 3; do
        f="$(printf '%s_%03d.ppm' "$FRAME_PREFIX" "$i")"
        if res="$(ppm_check "$f")"; then
            H[$i]="${res%% *}"
            record_pass demo "$(basename "$f") P6 ${FB_W}x${FB_H}" "(size $PPM_SIZE, ${res##* } colours sampled)"
        else
            frames_ok=0
            record_fail demo "$(basename "$f") P6 ${FB_W}x${FB_H}" "$res"
        fi
    done

    if [ "$frames_ok" -eq 1 ]; then
        if [ "${H[0]}" != "${H[1]}" ] && [ "${H[1]}" != "${H[2]}" ] && [ "${H[0]}" != "${H[2]}" ]; then
            record_pass demo "scene0 != scene1 != scene2 (SHA-256)" "(${H[0]:0:12} ${H[1]:0:12} ${H[2]:0:12})"
        else
            record_fail demo "scene0 != scene1 != scene2 (SHA-256)" "duplicate scene hashes: ${H[0]:0:12} ${H[1]:0:12} ${H[2]:0:12}"
        fi
        if [ "${H[3]}" = "${H[1]}" ]; then
            record_pass demo "frame003 (left -> scene1) == frame001" "(${H[3]:0:12})"
        else
            record_fail demo "frame003 (left -> scene1) == frame001" "${H[3]:0:12} != ${H[1]:0:12}"
        fi
    fi

    # Extended: digit / space / pgup / q bindings + cross-run determinism.
    #   000 s0 | '2'->001 s1 | space->002 s2 | pgup->003 s1 | '3'->004 s2 | '1'->005 s0 | 'q' halt
    echo "[run_m2]       extended: --inject-keys 2,space,pgup,3,1,q (determinism) ..."
    rm -f "${FRAME2_PREFIX}"_*.ppm
    run_emu_headless "$TMP_DIR/demo2.out" "$TMP_DIR/demo2.err" \
        --headless --dump-fb-seq "$FRAME2_PREFIX" --inject-keys 2,space,pgup,3,1,q "$DEMO_ELF"
    nframes2="$(ls "${FRAME2_PREFIX}"_*.ppm 2>/dev/null | wc -l || true)"
    if [ "$RC" -ne 0 ]; then
        record_fail demo "m2_demo keys 2,space,pgup,3,1,q" "$(rc_reason "$RC") (expected 0)"
    elif [ "$nframes2" -ne 6 ]; then
        record_fail demo "m2_demo keys 2,space,pgup,3,1,q" "found $nframes2 frames (expected 6)"
    elif [ "$frames_ok" -eq 1 ]; then
        declare -a E=()
        ext_ok=1
        for i in 0 1 2 3 4 5; do
            f="$(printf '%s_%03d.ppm' "$FRAME2_PREFIX" "$i")"
            if res="$(ppm_check "$f")"; then E[$i]="${res%% *}"; else ext_ok=0; E[$i]="bad:$res"; fi
        done
        if [ "$ext_ok" -ne 1 ]; then
            record_fail demo "m2_demo keys 2,space,pgup,3,1,q" "invalid PPM in extended run"
        elif [ "${E[0]}" = "${H[0]}" ] && [ "${E[5]}" = "${H[0]}" ] \
          && [ "${E[1]}" = "${H[1]}" ] && [ "${E[3]}" = "${H[1]}" ] \
          && [ "${E[2]}" != "${H[1]}" ] && [ "${E[4]}" != "${H[0]}" ] && [ "${E[4]}" != "${H[1]}" ]; then
            record_pass demo "m2_demo keys 2,space,pgup,3,1,q" "(6 frames; scene0/scene1 byte-identical across runs)"
        else
            record_fail demo "m2_demo keys 2,space,pgup,3,1,q" \
                "hash mismatch: ext=[${E[0]:0:8} ${E[1]:0:8} ${E[2]:0:8} ${E[3]:0:8} ${E[4]:0:8} ${E[5]:0:8}] ref s0=${H[0]:0:8} s1=${H[1]:0:8}"
        fi
    fi
fi

# ---------------------------------------------------------------------------
# 4. m2_bench.elf: MIPS + QOI decode estimate
# ---------------------------------------------------------------------------
echo "[run_m2] (4/6) m2_bench.elf (--headless --stats --dump-fb ${BENCH_PPM}) ..."

if [ ! -f "$BENCH_ELF" ]; then
    record_fail bench "m2_bench run" "missing $BENCH_ELF"
else
    rm -f "$BENCH_PPM"
    run_emu_headless "$TMP_DIR/bench.out" "$TMP_DIR/bench.err" \
        --headless --stats --dump-fb "$BENCH_PPM" "$BENCH_ELF"
    if [ "$RC" -ne 0 ]; then
        record_fail bench "m2_bench run" "$(rc_reason "$RC") (expected 0): $(head -n 1 "$TMP_DIR/bench.err")"
    else
        record_pass bench "m2_bench run" "(exit 0)"
    fi
    sed 's/^/         | /' "$TMP_DIR/bench.out"
    sed 's/^/         ! /' "$TMP_DIR/bench.err"

    if res="$(ppm_check "$BENCH_PPM")"; then
        record_pass bench "m2_bench.ppm P6 ${FB_W}x${FB_H}" "(size $PPM_SIZE, ${res##* } colours sampled)"
    else
        record_fail bench "m2_bench.ppm P6 ${FB_W}x${FB_H}" "$res"
    fi

    stats_line="$(grep -Ei 'MIPS' "$TMP_DIR/bench.err" | tail -n 1 || true)"
    mips="$(printf '%s\n' "$stats_line" | sed -nE 's/.*MIPS[[:space:]]*[=:][[:space:]]*([0-9]+(\.[0-9]+)?).*/\1/ip' | head -n 1)"
    if [ -z "$mips" ]; then
        mips="$(printf '%s\n' "$stats_line" | sed -nE 's/.*[^0-9.]([0-9]+(\.[0-9]+)?)[[:space:]]*MIPS.*/\1/ip' | head -n 1)"
    fi
    if [ -z "$mips" ]; then
        record_fail bench "MIPS >= ${MIN_MIPS} (--stats on stderr)" "no parsable MIPS figure on stderr"
    elif [ -n "$stats_line" ] && grep -Fxq -- "$stats_line" "$TMP_DIR/bench.out"; then
        record_fail bench "MIPS >= ${MIN_MIPS} (--stats on stderr)" "--stats line leaked onto stdout"
    elif awk -v m="$mips" -v t="$MIN_MIPS" 'BEGIN { exit !(m + 0 >= t + 0) }'; then
        record_pass bench "MIPS >= ${MIN_MIPS} (--stats on stderr)" "(measured ${mips} MIPS)"
    else
        record_fail bench "MIPS >= ${MIN_MIPS} (--stats on stderr)" "measured ${mips} MIPS < ${MIN_MIPS}"
    fi

    qoi_line="$(grep -Ei 'QOI' "$TMP_DIR/bench.out" | grep -Ei 'per[- ]?page' | grep -Ei '[0-9][[:space:]]*ms' | tail -n 1 || true)"
    if [ -z "$qoi_line" ]; then
        qoi_line="$(grep -Ei 'QOI' "$TMP_DIR/bench.out" | grep -Ei '[0-9][[:space:]]*ms' | tail -n 1 || true)"
    fi
    qoi_ms="$(printf '%s\n' "$qoi_line" | grep -Eo '[0-9]+(\.[0-9]+)?[[:space:]]*ms' | tail -n 1 | grep -Eo '^[0-9]+(\.[0-9]+)?' || true)"
    if [ -z "$qoi_ms" ]; then
        record_fail bench "QOI single-page decode < ${MAX_QOI_MS} ms" "no 'QOI ... <n> ms' estimate on UART stdout"
    elif awk -v q="$qoi_ms" -v t="$MAX_QOI_MS" 'BEGIN { exit !(q + 0 < t + 0 && q + 0 > 0) }'; then
        record_pass bench "QOI single-page decode < ${MAX_QOI_MS} ms" "(${qoi_ms} ms: $(printf '%s' "$qoi_line" | tr -d '\r' | cut -c1-60))"
    else
        record_fail bench "QOI single-page decode < ${MAX_QOI_MS} ms" "estimate ${qoi_ms} ms out of range (0, ${MAX_QOI_MS})"
    fi
fi

# ---------------------------------------------------------------------------
# 5. Real SDL2 build: link check + dummy-video windowed launch
# ---------------------------------------------------------------------------
echo "[run_m2] (5/6) SDL2 link & SDL_VIDEODRIVER=dummy launch ..."

if command -v ldd >/dev/null 2>&1 && ldd "$EMU" 2>/dev/null | grep -q 'libSDL2'; then
    if ldd "$EMU" | grep -Eq 'not found'; then
        record_fail sdl "SDL2 dynamic linkage" "unresolved libs: $(ldd "$EMU" | grep 'not found' | head -n 1)"
    else
        record_pass sdl "SDL2 dynamic linkage" "($(ldd "$EMU" | grep -o 'libSDL2[^ ]*' | head -n 1))"
    fi
    if [ -f "$DEMO_ELF" ]; then
        set +e
        SDL_VIDEODRIVER=dummy timeout "$RUN_TIMEOUT" "$EMU" --inject-keys right,esc "$DEMO_ELF" \
            >"$TMP_DIR/sdl.out" 2>"$TMP_DIR/sdl.err"
        RC=$?
        set -e
        if [ "$RC" -eq 0 ] && ! grep -Fq "dev_sdl:" "$TMP_DIR/sdl.err"; then
            record_pass sdl "m2_demo SDL dummy --inject-keys right,esc" "(exit 0, window+renderer+ABGR8888 texture OK)"
        else
            record_fail sdl "m2_demo SDL dummy --inject-keys right,esc" "$(rc_reason "$RC"): $(head -n 1 "$TMP_DIR/sdl.err")"
        fi
    else
        record_fail sdl "m2_demo SDL dummy --inject-keys right,esc" "missing $DEMO_ELF"
    fi
else
    SDL_SKIP=1
    echo "  [SKIP] $EMU not linked against libSDL2 (EMU_NO_SDL build)"
fi

# ---------------------------------------------------------------------------
# 6. M1 CLI compatibility: plain M1 ELF must not open a window / need display
# ---------------------------------------------------------------------------
echo "[run_m2] (6/6) M1 compatibility (no display, no --headless) ..."
if [ ! -f build/m1_demo.elf ]; then
    make -s build/m1_demo.elf >/dev/null 2>&1 || true
fi
if [ -f build/m1_demo.elf ]; then
    set +e
    env -u DISPLAY -u WAYLAND_DISPLAY SDL_VIDEODRIVER=offscreen-not-allowed \
        timeout "$RUN_TIMEOUT" "$EMU" build/m1_demo.elf \
        >"$TMP_DIR/m1.out" 2>"$TMP_DIR/m1.err"
    RC=$?
    set -e
    if [ "$RC" -eq 0 ] && grep -Fq "Hello from MyComputer" "$TMP_DIR/m1.out" && [ ! -s "$TMP_DIR/m1.err" ]; then
        record_pass hyg "m1_demo.elf without display" "(exit 0, lazy SDL video init)"
    else
        record_fail hyg "m1_demo.elf without display" "$(rc_reason "$RC"): $(head -n 1 "$TMP_DIR/m1.err")"
    fi
else
    record_fail hyg "m1_demo.elf without display" "missing build/m1_demo.elf"
fi

# ---------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------
TOTAL_PASS=$((HYG_PASS + FAULT_PASS + DEMO_PASS + BENCH_PASS + SDL_PASS))
TOTAL_FAIL=$((HYG_FAIL + FAULT_FAIL + DEMO_FAIL + BENCH_FAIL + SDL_FAIL))

echo ""
echo "================================================================"
echo " M2 Regression Summary"
echo "================================================================"
printf " %-28s | %6s | %6s | %6s\n" "Suite" "PASS" "FAIL" "TOTAL"
echo "------------------------------+--------+--------+-------"
printf " %-28s | %6d | %6d | %6d\n" "ELF / host hygiene / M1 cli" "$HYG_PASS" "$HYG_FAIL" "$((HYG_PASS + HYG_FAIL))"
printf " %-28s | %6d | %6d | %6d\n" "m2_faults/*" "$FAULT_PASS" "$FAULT_FAIL" "$((FAULT_PASS + FAULT_FAIL))"
printf " %-28s | %6d | %6d | %6d\n" "m2_demo headless frames" "$DEMO_PASS" "$DEMO_FAIL" "$((DEMO_PASS + DEMO_FAIL))"
printf " %-28s | %6d | %6d | %6d\n" "m2_bench MIPS / QOI" "$BENCH_PASS" "$BENCH_FAIL" "$((BENCH_PASS + BENCH_FAIL))"
if [ "$SDL_SKIP" -eq 1 ]; then
    printf " %-28s | %6s | %6s | %6s\n" "SDL2 dummy launch" "skip" "skip" "skip"
else
    printf " %-28s | %6d | %6d | %6d\n" "SDL2 dummy launch" "$SDL_PASS" "$SDL_FAIL" "$((SDL_PASS + SDL_FAIL))"
fi
echo "------------------------------+--------+--------+-------"
printf " %-28s | %6d | %6d | %6d\n" "TOTAL" "$TOTAL_PASS" "$TOTAL_FAIL" "$((TOTAL_PASS + TOTAL_FAIL))"
echo "================================================================"

if [ "$TOTAL_FAIL" -ne 0 ]; then
    echo "[run_m2] FAILED checks:"
    for item in "${FAILED_NAMES[@]}"; do
        echo "  - $item"
    done
    exit 1
fi

echo "[run_m2] ALL M2 REGRESSION CHECKS PASSED."
