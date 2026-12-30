#!/usr/bin/env bash
# scripts/regress/run_m4.sh - M4 (MVP closed loop: slides.elf + infer.elf +
# SDL2 stats sidebar + PC-side Python assets) automated regression suite.
#
#   1) Asset sanity: slides.pack / model.bin / mnist_samples.bin headers.
#   2) Host pure-C11 / zero-POSIX / binary-fopen hygiene check (emu/*.c,h).
#   3) PC reference: tools/ref_infer.py integer bit-exact run on the exported
#      model + 100 MNIST samples (>= 95% accuracy gate).
#   4) End-to-end headless Micro-OS run:
#      - Boot log + RomFS discovery of slides.elf / infer.elf / assets
#      - slides.elf: page forward / backward / home, per-slide decode logs,
#        clean ESC back to menu
#      - infer.elf: sample mode render, batch 'b' verification over the full
#        sample set, per-sample layer hashes compared bit-exact against
#        ref_infer.py, clean ESC back to menu, clean OS shutdown
#      - Framebuffer dumps present with correct 960x540 PPM geometry
#   5) Negative checks (missing asset boot, unknown option unchanged).

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

EMU="${EMU:-build/mycomputer}"
PYTHON="${PYTHON:-python3}"
RUN_TIMEOUT="${RUN_TIMEOUT:-600}"

KERNEL_ELF="build/kernel.elf"
SLIDES_ELF="build/slides.elf"
INFER_ELF="build/infer.elf"
SLIDES_PACK="build/slides.pack"
MODEL_BIN="build/model.bin"
SAMPLES_BIN="build/mnist_samples.bin"
FRAME_PREFIX="build/m4_frame"

PASS=0; FAIL=0
FAILED_NAMES=()

record_pass() {
    PASS=$((PASS + 1))
    echo "[run_m4] PASS: $1"
}

record_fail() {
    FAIL=$((FAIL + 1))
    FAILED_NAMES+=("$1")
    echo "[run_m4] FAIL: $1" >&2
}

run_emu_headless() {
    local out_f="$1" err_f="$2"; shift 2
    RC=0
    timeout "$RUN_TIMEOUT" "$EMU" --headless --stats \
        --dump-fb-seq "$FRAME_PREFIX" --inject-keys "$INJECT_SEQ" \
        "$@" > "$out_f" 2> "$err_f" || RC=$?
}

if [ ! -x "$EMU" ]; then
    echo "[run_m4] FATAL: emulator $EMU not built" >&2
    exit 1
fi
for f in "$KERNEL_ELF" "$SLIDES_ELF" "$INFER_ELF" "$SLIDES_PACK" "$MODEL_BIN" "$SAMPLES_BIN"; do
    if [ ! -f "$f" ]; then
        echo "[run_m4] FATAL: missing $f (run make)" >&2
        exit 1
    fi
done
if ! command -v "$PYTHON" >/dev/null 2>&1; then
    echo "[run_m4] FATAL: python3 not found" >&2
    exit 1
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

# ---------------------------------------------------------------------------
# 1. Asset sanity
# ---------------------------------------------------------------------------
echo "[run_m4] (1/5) Asset header sanity ..."
if asset_report="$("$PYTHON" - "$SLIDES_PACK" "$MODEL_BIN" "$SAMPLES_BIN" <<'PYEOF'
import struct, sys

def u32(b, o): return struct.unpack_from("<I", b, o)[0]

ok = True
pack = open(sys.argv[1], "rb").read()
if u32(pack, 0) != 0x50444C53 or u32(pack, 4) != 1:
    ok = False; print("bad slides.pack magic/version")
else:
    n, w, h = u32(pack, 8), u32(pack, 12), u32(pack, 16)
    if w != 960 or h != 540 or n < 1:
        ok = False; print("bad slides.pack dims/count")
    else:
        for i in range(n):
            off, size = struct.unpack_from("<II", pack, 20 + 8 * i)
            if off % 4 or off + size > len(pack):
                ok = False; print("bad slides.pack entry", i)

model = open(sys.argv[2], "rb").read()
if u32(model, 0) != 0x314E4E43 or u32(model, 4) != 1 or u32(model, 8) != 3:
    ok = False; print("bad model.bin header")

samp = open(sys.argv[3], "rb").read()
if u32(samp, 0) != 0x54534E4D or u32(samp, 4) != 1:
    ok = False; print("bad mnist_samples.bin header")
else:
    cnt, hh, ww = u32(samp, 8), u32(samp, 12), u32(samp, 16)
    lo, po = u32(samp, 20), u32(samp, 24)
    if hh != 28 or ww != 28 or po + cnt * hh * ww > len(samp):
        ok = False; print("bad mnist_samples.bin payload")

print("ASSETS_OK" if ok else "ASSETS_BAD")
PYEOF
)"; then
    if printf '%s\n' "$asset_report" | grep -q "ASSETS_OK"; then
        record_pass "Asset headers (slides.pack / model.bin / mnist_samples.bin)"
    else
        printf '%s\n' "$asset_report" >&2
        record_fail "Asset headers (slides.pack / model.bin / mnist_samples.bin)"
    fi
else
    record_fail "Asset headers (slides.pack / model.bin / mnist_samples.bin)"
fi

# ---------------------------------------------------------------------------
# 2. Host emu hygiene (pure C11 / zero POSIX-only / binary fopen)
# ---------------------------------------------------------------------------
echo "[run_m4] (2/5) Host emu/*.c,*.h pure-C11 / zero-POSIX hygiene ..."
if host_report="$("$PYTHON" - emu/*.c emu/*.h <<'PYEOF'
import re, sys

bad = []
for path in sys.argv[1:]:
    src = open(path, encoding="utf-8").read()
    for pat in (r"\bgetopt\s*\(", r"\bclock_gettime\s*\(", r"\bstrdup\s*\(",
                r"\bgettimeofday\s*\(", r"#include\s*<unistd\.h>",
                r"#include\s*<sys/", r"\bposix_", r"\bfopen\s*\([^)]*\"r(?!b)\"",
                r"\bfopen\s*\([^)]*\"w(?!b)\""):
        for m in re.finditer(pat, src):
            line = src[: m.start()].count("\n") + 1
            bad.append(f"{path}:{line}: {m.group(0)}")
if bad:
    print("\n".join(bad))
    print("HOST_BAD")
else:
    print("HOST_OK")
PYEOF
)"; then
    if printf '%s\n' "$host_report" | grep -q "HOST_OK"; then
        record_pass "Host emu hygiene (pure C11 / zero POSIX / binary fopen)"
    else
        printf '%s\n' "$host_report" >&2
        record_fail "Host emu hygiene (pure C11 / zero POSIX / binary fopen)"
    fi
else
    record_fail "Host emu hygiene (pure C11 / zero POSIX / binary fopen)"
fi

# ---------------------------------------------------------------------------
# 3. PC reference inference (bit-exact baseline + accuracy gate)
# ---------------------------------------------------------------------------
echo "[run_m4] (3/5) tools/ref_infer.py reference run ..."
(
    cd tools
    if uv run python ref_infer.py --model ../build/model.bin \
        --samples ../build/mnist_samples.bin \
        > "$TMP_DIR/ref.out" 2> "$TMP_DIR/ref.err"; then
        :
    else
        echo "REF_RUN_FAILED" > "$TMP_DIR/ref.out"
    fi
)
ref_correct="$(sed -nE 's/.*\[ref\] batch: correct=([0-9]+)\/([0-9]+).*/\1 \2/p' "$TMP_DIR/ref.out" | tail -n 1)"
ref_ok="$(printf '%s' "$ref_correct" | cut -d' ' -f1)"
ref_total="$(printf '%s' "$ref_correct" | cut -d' ' -f2)"
if [ -n "$ref_ok" ] && [ "$ref_ok" -ge 95 ]; then
    record_pass "ref_infer accuracy ($ref_ok/$ref_total >= 95)"
else
    record_fail "ref_infer accuracy (got '${ref_correct:-none}', need >= 95)"
fi

# ---------------------------------------------------------------------------
# 4. End-to-end headless Micro-OS MVP closed loop
# ---------------------------------------------------------------------------
echo "[run_m4] (4/5) End-to-end Micro-OS slides + Tiny CNN closed loop ..."

rm -f "${FRAME_PREFIX}"_*.ppm
# menu(1: slides) -> right,right,left (nav) -> esc (menu)
# menu(2: infer)  -> 'b' (batch verify) -> esc (menu) -> q (shutdown)
INJECT_SEQ="1,right,right,left,esc,2,b,esc,q"

run_emu_headless "$TMP_DIR/os.out" "$TMP_DIR/os.err" \
    --max-insts 6000000000 \
    --inject-keys "$INJECT_SEQ" \
    -r "$SLIDES_ELF" -r "$INFER_ELF" \
    -r "$SLIDES_PACK" -r "$MODEL_BIN" -r "$SAMPLES_BIN" \
    "$KERNEL_ELF"

if [ "$RC" -eq 0 ]; then
    record_pass "End-to-end OS run exit code 0"
else
    record_fail "End-to-end OS run exit code ($RC; see $TMP_DIR/os.err)"
fi

if grep -Fq "[boot] Runnable .elf apps: 2" "$TMP_DIR/os.out" && \
   grep -Fq "slides.pack" "$TMP_DIR/os.out" && \
   grep -Fq "model.bin" "$TMP_DIR/os.out" && \
   grep -Fq "mnist_samples.bin" "$TMP_DIR/os.out"; then
    record_pass "Boot log + RomFS discovery (2 apps + 3 assets)"
else
    record_fail "Boot log + RomFS discovery (2 apps + 3 assets)"
fi

if grep -Eq "\[slides\] slide 1/[0-9]+ decoded: instret=[0-9]+ time_us=[0-9]+" "$TMP_DIR/os.out" && \
   grep -Eq "\[slides\] slide 3/[0-9]+ decoded" "$TMP_DIR/os.out"; then
    record_pass "slides.elf decode logs (slide 1 & 3 after right,right,left)"
else
    record_fail "slides.elf decode logs (slide 1 & 3 after right,right,left)"
fi

infer_samples="$(grep -cE "^\[infer\] sample [0-9]+: label=[0-9] pred=[0-9] conf=[0-9]+ hashes=[0-9a-f]{8},[0-9a-f]{8},[0-9a-f]{8}" "$TMP_DIR/os.out" || true)"
if [ "${infer_samples:-0}" -ge 100 ] && grep -Fq "[infer] batch: correct=" "$TMP_DIR/os.out"; then
    record_pass "infer.elf batch verification ran (100 samples + summary)"
else
    record_fail "infer.elf batch verification ran (got ${infer_samples:-0} sample lines)"
fi

# Bit-exact: compare per-sample layer hashes against ref_infer.py
if [ -n "$ref_ok" ] && \
   cmp_report="$("$PYTHON" - "$TMP_DIR/os.out" "$TMP_DIR/ref.out" <<'PYEOF'
import re, sys

pat = re.compile(
    r"^(?:\[infer\]|\[ref\]) sample (\d+): label=(\d) pred=(\d) "
    r"(?:conf=\d+ )?hashes=([0-9a-f]{8}),([0-9a-f]{8}),([0-9a-f]{8})")

def parse(path):
    out = {}
    for line in open(path, encoding="utf-8", errors="replace"):
        m = pat.match(line.strip())
        if m:
            i = int(m.group(1))
            out[i] = (m.group(2), m.group(3), m.group(4), m.group(5), m.group(6))
    return out

dev = parse(sys.argv[1])
ref = parse(sys.argv[2])
common = sorted(set(dev) & set(ref))
if not common:
    print("CMP_EMPTY")
else:
    mism = [i for i in common if dev[i] != ref[i]]
    if mism:
        print(f"CMP_MISMATCH {mism[:5]}")
    else:
        print(f"CMP_OK {len(common)}")
PYEOF
)"; then
    case "$cmp_report" in
    CMP_OK*)
        record_pass "Bit-exact layer hashes vs ref_infer (${cmp_report#CMP_OK })"
        ;;
    *)
        record_fail "Bit-exact layer hashes vs ref_infer ($cmp_report)"
        ;;
    esac
else
    record_fail "Bit-exact layer hashes vs ref_infer (missing ref run)"
fi

infer_correct="$(sed -nE 's/.*\[infer\] batch: correct=([0-9]+)\/([0-9]+).*/\1 \2/p' "$TMP_DIR/os.out" | tail -n 1)"
if [ -n "$ref_ok" ] && [ -n "$infer_correct" ] && \
   [ "$(printf '%s' "$infer_correct" | cut -d' ' -f1)" = "$ref_ok" ] && \
   [ "$(printf '%s' "$infer_correct" | cut -d' ' -f2)" = "$ref_total" ]; then
    record_pass "Device accuracy equals reference ($infer_correct)"
else
    record_fail "Device accuracy equals reference (device='${infer_correct:-none}' ref='$ref_ok/$ref_total')"
fi

nframes="$(ls "${FRAME_PREFIX}"_*.ppm 2>/dev/null | wc -l || true)"
if [ "${nframes:-0}" -ge 6 ] && \
   head -c 15 "${FRAME_PREFIX}_000.ppm" | grep -q "P6"; then
    record_pass "Framebuffer dumps present (${nframes} frames, P6)"
else
    record_fail "Framebuffer dumps present (got ${nframes:-0})"
fi

# M6: per-frame SHA-256 of every framebuffer dump. Frames must exist, hashes
# must all be computed, and they must not all be identical (proves the key
# frames actually differ in content).
frame_hashes="$(sha256sum "${FRAME_PREFIX}"_*.ppm 2>/dev/null | awk '{ print $1 }')" || true
frame_nhashes="$(printf '%s\n' "$frame_hashes" | grep -c . || true)"
frame_uniq="$(printf '%s\n' "$frame_hashes" | sort -u | grep -c . || true)"
if [ "${frame_nhashes:-0}" -eq "${nframes:-0}" ] && \
   [ "${frame_nhashes:-0}" -ge 6 ] && [ "${frame_uniq:-0}" -ge 2 ]; then
    record_pass "Framebuffer SHA-256 hashes (${nframes} frames, ${frame_uniq} distinct)"
    printf '%s\n' "$frame_hashes" | while IFS= read -r h; do
        echo "[run_m4]   frame sha256: $h"
    done
else
    record_fail "Framebuffer SHA-256 hashes (frames=${nframes:-0} hashes=${frame_nhashes:-0} distinct=${frame_uniq:-0})"
fi

if grep -Eq "\[kernel\] App 'slides.elf' exited cleanly" "$TMP_DIR/os.out" && \
   grep -Eq "\[kernel\] App 'infer.elf' exited cleanly" "$TMP_DIR/os.out" && \
   grep -Eq "\[kernel\] Shutdown requested \(timer_ticks=[1-9]" "$TMP_DIR/os.out"; then
    record_pass "Trampoline recovery + clean shutdown (slides, infer, OS)"
else
    record_fail "Trampoline recovery + clean shutdown (slides, infer, OS)"
fi

# ---------------------------------------------------------------------------
# 5. Negative checks
# ---------------------------------------------------------------------------
echo "[run_m4] (5/5) Negative checks ..."

# Boot without M4 assets still works (slides.elf handles missing slides.pack
# gracefully or kernel shows no assets; OS must not crash: clean exit 0).
RC=0
timeout "$RUN_TIMEOUT" "$EMU" --headless --max-insts 30000000 \
    --inject-keys esc,q > "$TMP_DIR/noasset.out" 2> "$TMP_DIR/noasset.err" \
    -r "$SLIDES_ELF" "$KERNEL_ELF" || RC=$?
if [ "$RC" -eq 0 ] && grep -Fq "[boot] Runnable .elf apps: 1" "$TMP_DIR/noasset.out"; then
    record_pass "Boot without M4 assets stays clean"
else
    record_fail "Boot without M4 assets stays clean (rc=$RC)"
fi

expect_cli_fail() {
    local name="$1"; shift
    local rc=0
    "$EMU" --headless "$@" > /dev/null 2>&1 || rc=$?
    if [ "$rc" -ne 0 ]; then
        record_pass "Negative: $name"
    else
        record_fail "Negative: $name (unexpected exit 0)"
    fi
}

expect_cli_fail "missing RomFS host file" -r "$TMP_DIR/nope.pack" "$KERNEL_ELF"

# ---------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------
echo ""
echo "================================================================"
echo " M4 Regression Summary"
echo "================================================================"
printf " %-46s | %6s\n" "Suite" "PASS/FAIL"
echo "--------------------------------+--------+-------"
printf " %-46s | %3d/%-3d\n" "M4 MVP closed loop" "$PASS" "$FAIL"
echo "--------------------------------+--------+-------"

if [ "$FAIL" -ne 0 ]; then
    echo "Failed checks:" >&2
    for n in "${FAILED_NAMES[@]}"; do
        echo "  - $n" >&2
    done
    exit 1
fi

echo "[run_m4] ALL M4 REGRESSION CHECKS PASSED."
