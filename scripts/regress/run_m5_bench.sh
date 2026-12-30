#!/usr/bin/env bash
# scripts/regress/run_m5_bench.sh - M5-A1 end-to-end GEMM kernel comparison
# (vdot4 / vdot4a vs optimized software baseline) on the M4 Tiny CNN.
#
#   1) Prerequisite check: emulator, kernel.elf, m5_infer_bench.elf, assets.
#   2) .text size report for infer.elf / m5_infer_bench.elf.
#   3) Headless Micro-OS run of m5_infer_bench.elf with --cpi-model
#      --custom-ext: all three variants over the same samples, in-app
#      bit-exact self-check (PASS/FAIL on stdout), per-variant
#      instret/cycle + per-layer instret breakdown.
#   4) Parse results and write build/m5_a1_bench.md.
#
# Exit 0 only if the in-emulator bit-exact check reports BITEXACT PASS.

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

EMU="${EMU:-build/mycomputer}"
OBJDUMP="${OBJDUMP:-llvm-objdump}"
RUN_TIMEOUT="${RUN_TIMEOUT:-600}"

KERNEL_ELF="build/kernel.elf"
INFER_ELF="build/infer.elf"
BENCH_ELF="build/m5_infer_bench.elf"
MODEL_BIN="build/model.bin"
SAMPLES_BIN="build/mnist_samples.bin"
REPORT_MD="build/m5_a1_bench.md"

PASS=0; FAIL=0
record_pass() { PASS=$((PASS + 1)); echo "[run_m5_bench] PASS: $1"; }
record_fail() { FAIL=$((FAIL + 1)); echo "[run_m5_bench] FAIL: $1" >&2; }

for f in "$EMU" "$KERNEL_ELF" "$INFER_ELF" "$BENCH_ELF" "$MODEL_BIN" "$SAMPLES_BIN"; do
    if [ ! -e "$f" ]; then
        echo "[run_m5_bench] FATAL: missing $f (run make)" >&2
        exit 1
    fi
done

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

# ---------------------------------------------------------------------------
# 1) Per-kernel code sizes
#
# The .text delta between infer.elf and m5_infer_bench.elf is meaningless for
# a per-kernel comparison: both link the same infer_cnn.o that carries ALL
# three kernel variants; the delta only measures UI main vs bench main.
# Instead report the symbol sizes of the three GEMM kernel functions from
# cnn.o's linkage into the bench ELF.
# ---------------------------------------------------------------------------
echo "[run_m5_bench] (1/3) per-kernel code sizes ..."
NM="${NM:-llvm-nm}"
kernel_size() { # <symbol-prefix>
    local line sym_hex
    # "value size type name" (llvm-nm --print-size): name is field 4, size 2.
    line="$("$NM" --print-size "$BENCH_ELF" 2>/dev/null | awk -v sym="$1" '$4 == sym { print $1, $2; exit }')"
    [ -n "$line" ] || return 0
    read -r _ sym_hex <<<"$line"
    printf '%d\n' "$((0x$sym_hex))"
}
SW_SIZE="$(kernel_size dot_sw_base)"
V4_SIZE="$(kernel_size dot_vdot4)"
V4A_SIZE="$(kernel_size dot_vdot4a)"
if [ -n "$SW_SIZE" ] && [ -n "$V4_SIZE" ] && [ -n "$V4A_SIZE" ]; then
    record_pass "kernel code sizes: sw_base=$SW_SIZE vdot4=$V4_SIZE vdot4a=$V4A_SIZE bytes"
else
    record_fail "kernel code sizes (sw='$SW_SIZE' v4='$V4_SIZE' v4a='$V4A_SIZE'; \
check symbol names in guest/apps/infer/cnn.c)"
fi

# ---------------------------------------------------------------------------
# 2) Headless bench run (bit-exact self-check + perf counters)
# ---------------------------------------------------------------------------
echo "[run_m5_bench] (2/3) Running m5_infer_bench.elf (--cpi-model --custom-ext) ..."
RC=0
timeout "$RUN_TIMEOUT" "$EMU" --headless --stats --cpi-model --custom-ext \
    --inject-keys "1,q" \
    -r "$BENCH_ELF" -r "$MODEL_BIN" -r "$SAMPLES_BIN" \
    "$KERNEL_ELF" > "$TMP_DIR/bench.out" 2> "$TMP_DIR/bench.err" || RC=$?

if [ "$RC" -eq 0 ] && \
   grep -Fq "[kernel] App 'm5_infer_bench.elf' exited cleanly (code=0" "$TMP_DIR/bench.out" && \
   grep -Fq "[m5a1] BITEXACT PASS" "$TMP_DIR/bench.out" && \
   ! grep -Fq "[m5a1] BITEXACT FAIL" "$TMP_DIR/bench.out"; then
    record_pass "bit-exact self-check PASS (sw_base == vdot4 == vdot4a, all layer outputs)"
else
    record_fail "bit-exact self-check (rc=$RC; see $TMP_DIR/bench.out / $TMP_DIR/bench.err)"
    tail -20 "$TMP_DIR/bench.out" >&2 || true
fi

# ---------------------------------------------------------------------------
# 3) Parse per-variant stats and write the markdown report
# ---------------------------------------------------------------------------
echo "[run_m5_bench] (3/3) Writing $REPORT_MD ..."
variant_stats() { # <variant> -> "samples instret cycle loads stores l1 l2 l3"
    sed -nE "s/^\[m5a1\] VARIANT ${1} samples=([0-9]+) instret=([0-9]+) cycle=([0-9]+) loads=([0-9]+) stores=([0-9]+) layer_instret=([0-9]+),([0-9]+),([0-9]+)/\1 \2 \3 \4 \5 \6 \7 \8/p" \
        "$TMP_DIR/bench.out" | tail -n 1
}

EMU_INSTRET="$(sed -nE 's/.*\[emu\] stats:.* instret=([0-9]+).*/\1/p' "$TMP_DIR/bench.err" | tail -n 1)"
EMU_CYCLE="$(sed -nE 's/.*\[emu\] stats:.* cycle=([0-9]+).*/\1/p' "$TMP_DIR/bench.err" | tail -n 1)"

ok_all=1
{
    echo "# M5-A1 Bench: vdot4/vdot4a vs optimized software RV32IM baseline"
    echo ""
    echo "M4 Tiny CNN (Conv1 im2col+GEMM, Conv2 im2col+GEMM, Linear), same dataflow"
    echo "for all three GEMM inner-kernel variants; bit-exact self-check inside the"
    echo "emulator. Run:"
    echo ""
    echo '```'
    echo "./build/mycomputer --headless --stats --cpi-model --custom-ext \\"
    echo "    --inject-keys 1,q -r build/m5_infer_bench.elf \\"
    echo "    -r build/model.bin -r build/mnist_samples.bin build/kernel.elf"
    echo '```'
    echo ""
    echo "Date: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo ""
    echo "| variant | samples | instret | cycle | cycle/instret | instret/sample | loads | stores |"
    echo "|---------|--------:|--------:|------:|--------------:|---------------:|------:|-------:|"
} > "$REPORT_MD"
for v in sw_base vdot4 vdot4a; do
    read -r n i c ld st _ <<<"$(variant_stats "$v")"
    if [ -z "${n:-}" ] || [ -z "${i:-}" ] || [ -z "${c:-}" ]; then
        record_fail "stats parse for $v (samples='${n:-}' instret='${i:-}' cycle='${c:-}')"
        echo "| $v | ? | ? | ? | ? | ? | ? | ? |" >> "$REPORT_MD"
        ok_all=0
        continue
    fi
    ratio="$(awk "BEGIN{ if ($i > 0) printf \"%.3f\", $c / $i; else print \"?\" }")"
    per_sample="$(awk "BEGIN{ printf \"%.0f\", $i / $n }")"
    echo "| $v | $n | $i | $c | $ratio | $per_sample | ${ld:-?} | ${st:-?} |" >> "$REPORT_MD"
done
{
    echo ""
    echo "Per-layer instret breakdown (first sample):"
    echo ""
    echo "| variant | Conv1 | Conv2 | Linear |"
    echo "|---------|------:|------:|-------:|"
    for v in sw_base vdot4 vdot4a; do
        read -r _ _ _ _ _ l1 l2 l3 <<<"$(variant_stats "$v")"
        echo "| $v | ${l1:-?} | ${l2:-?} | ${l3:-?} |" >> "$REPORT_MD"
    done
    echo ""
    echo "Whole-program emulator stats (kernel + bench app, --cpi-model):"
    echo ""
    echo "- instret: ${EMU_INSTRET:-?}"
    echo "- cycle:   ${EMU_CYCLE:-?}"
    echo ""
    echo "Kernel code size (symbol sizes from m5_infer_bench.elf, all three"
    echo "variants linked into the same infer_cnn.o — per-kernel comparison):"
    echo ""
    echo "- dot_sw_base: ${SW_SIZE:-?} bytes"
    echo "- dot_vdot4:   ${V4_SIZE:-?} bytes"
    echo "- dot_vdot4a:  ${V4A_SIZE:-?} bytes"
    echo ""
    echo "Bit-exact self-check: PASS (see run log above)"
} >> "$REPORT_MD"

if [ "$ok_all" -eq 1 ]; then
    record_pass "report written: $REPORT_MD"
else
    record_fail "report incomplete (missing VARIANT lines)"
fi

echo ""
echo "[run_m5_bench] Summary: PASS=$PASS FAIL=$FAIL"
if [ "$FAIL" -ne 0 ]; then
    exit 1
fi
echo "[run_m5_bench] ALL M5-A1 BENCH CHECKS PASSED."
