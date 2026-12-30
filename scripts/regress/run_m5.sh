#!/usr/bin/env bash
# scripts/regress/run_m5.sh - M5 (in-order scalar core cycle model + custom-0
# INT8 dot-product extension) automated regression suite.
#
#   1) Guest ELF hygiene: build/isa-tests/m5_vdot.elf
#   2) m5_vdot.elf with default flags (no --custom-ext): every vdot4/vdot4a
#      encoding must trap with mcause=2 / mtval=insn word and be skipped
#      without touching rd.
#   3) m5_vdot.elf with --custom-ext: randomized vectors vs pure-C reference
#      bit-exact, vdot4a chained accumulation, x0 semantics.
#   4) Cycle-model CLI semantics on build/m2_bench.elf:
#      - default:  mcycle == minstret in --stats output (legacy behaviour)
#      - --cpi-model: cycle != instret and cycle > instret
#      - --stats always reports instret/cycle/loads/stores

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

EMU="${EMU:-build/mycomputer}"
GUEST_CC="${GUEST_CC:-clang}"
OBJDUMP="${OBJDUMP:-llvm-objdump}"
RUN_TIMEOUT="${RUN_TIMEOUT:-120}"

TEST_SRC="guest/isa-tests/m5_vdot_test.c"
TEST_OUT_DIR="build/isa-tests"
TEST_ELF="${TEST_OUT_DIR}/m5_vdot.elf"
BENCH_ELF="build/m2_bench.elf"

GUEST_ASM_FLAGS=(
    --target=riscv32
    -march=rv32im_zicsr
    -mabi=ilp32
    -mstrict-align
    -mno-relax
    -ffreestanding
    -nostdlib
    -O2
    -Wall
    -Wextra
    -Werror
    -Icommon
    -Iguest/common
    -fuse-ld=lld
    -T guest/common/link_kernel.ld
)

PASS=0; FAIL=0
FAILED_NAMES=()

record_pass() {
    PASS=$((PASS + 1))
    echo "[run_m5] PASS: $1"
}

record_fail() {
    FAIL=$((FAIL + 1))
    FAILED_NAMES+=("$1")
    echo "[run_m5] FAIL: $1" >&2
}

run_emu_headless() {
    local out_f="$1" err_f="$2"; shift 2
    RC=0
    env -u DISPLAY -u WAYLAND_DISPLAY timeout "$RUN_TIMEOUT" \
        "$EMU" --headless "$@" > "$out_f" 2> "$err_f" || RC=$?
}

# run_and_expect <name> <expected-marker-regex> <args...>
run_and_expect() {
    local name="$1" marker="$2"; shift 2
    run_emu_headless "$TMP_DIR/o.out" "$TMP_DIR/o.err" "$@"
    if [ "$RC" -eq 0 ] && grep -Eq "$marker" "$TMP_DIR/o.out" && \
       grep -Fq "[m5_vdot] ALL CHECKS PASSED" "$TMP_DIR/o.out"; then
        record_pass "$name"
        return 0
    fi
    record_fail "$name (rc=$RC; see $TMP_DIR/o.out / $TMP_DIR/o.err)"
    return 1
}

if [ ! -x "$EMU" ]; then
    echo "[run_m5] FATAL: emulator $EMU not built" >&2
    exit 1
fi
if [ ! -f "$BENCH_ELF" ]; then
    echo "[run_m5] FATAL: missing $BENCH_ELF (run make)" >&2
    exit 1
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

# ---------------------------------------------------------------------------
# 1) Build + ELF hygiene
# ---------------------------------------------------------------------------
echo "[run_m5] (1/4) Building & checking $TEST_ELF ..."
mkdir -p "$TEST_OUT_DIR"
GUEST_OBJS=(build/start_kernel.o build/string.o build/printf.o build/putchar_uart.o)
if ! "$GUEST_CC" "${GUEST_ASM_FLAGS[@]}" -Qunused-arguments \
        -c "$TEST_SRC" -o "$TMP_DIR/m5_vdot.o" \
        2> "$TMP_DIR/cc.err" || \
   ! "$GUEST_CC" "${GUEST_ASM_FLAGS[@]}" "$TMP_DIR/m5_vdot.o" "${GUEST_OBJS[@]}" \
        -o "$TEST_ELF" 2> "$TMP_DIR/cc.err"; then
    echo "[run_m5] FATAL: guest compile failed:" >&2
    cat "$TMP_DIR/cc.err" >&2
    exit 1
fi
disasm="$("$OBJDUMP" -d "$TEST_ELF")"
if printf '%s\n' "$disasm" | grep -vE '^[[:space:]]*[0-9a-fA-F]+:[[:space:]]+[0-9a-fA-F]{8}([[:space:]]+|$)' \
        | grep -Eq '^[[:space:]]*[0-9a-fA-F]+:'; then
    record_fail "m5_vdot.elf 32-bit instruction hygiene (compressed insn found)"
else
    record_pass "m5_vdot.elf builds clean (32-bit RV32IM_Zicsr, -Werror)"
fi

# ---------------------------------------------------------------------------
# 2) Legacy mode (no --custom-ext): illegal instruction path
# ---------------------------------------------------------------------------
echo "[run_m5] (2/4) Legacy mode (default flags) ..."
run_and_expect "vdot4/vdot4a illegal instruction traps (mcause=2, mtval=insn)" \
    "mode=legacy illegal_traps=4" "$TEST_ELF"

# ---------------------------------------------------------------------------
# 3) custom-ext mode: bit-exact vs reference, chaining, x0
# ---------------------------------------------------------------------------
echo "[run_m5] (3/4) --custom-ext mode ..."
run_and_expect "vdot4 bit-exact 256/256 vs C reference + vdot4a chain + x0" \
    "bitexact vdot4 256/256.*|vdot4a chain/x0 OK" --custom-ext "$TEST_ELF"

# ---------------------------------------------------------------------------
# 4) Cycle-model CLI semantics on m2_bench.elf
# ---------------------------------------------------------------------------
echo "[run_m5] (4/4) Cycle model on $BENCH_ELF ..."

stats_field() { # <file> <field>
    sed -nE "s/.*\[emu\] stats:.* ${2}=([0-9]+).*/\1/p" "$1" | tail -n 1
}

# Default: mcycle == minstret (legacy口径), loads/stores present.
run_emu_headless "$TMP_DIR/bench0.out" "$TMP_DIR/bench0.err" --stats "$BENCH_ELF"
if [ "$RC" -ne 0 ]; then
    record_fail "m2_bench default run (rc=$RC)"
else
    i0="$(stats_field "$TMP_DIR/bench0.err" instret)"
    c0="$(stats_field "$TMP_DIR/bench0.err" cycle)"
    l0="$(stats_field "$TMP_DIR/bench0.err" loads)"
    s0="$(stats_field "$TMP_DIR/bench0.err" stores)"
    if [ -n "$i0" ] && [ -n "$c0" ] && [ -n "$l0" ] && [ -n "$s0" ] && \
       [ "$i0" -gt 0 ] && [ "$c0" -eq "$i0" ] && [ "$l0" -gt 0 ] && [ "$s0" -gt 0 ]; then
        record_pass "default: cycle == instret ($c0) + load/store counts ($l0/$s0)"
    else
        record_fail "default: cycle == instret (instret=$i0 cycle=$c0 loads=$l0 stores=$s0)"
    fi
fi

# cpi-model on: cycle must differ from instret (m2_bench is loop-heavy, so
# taken branches alone guarantee cycle > instret) and report both numbers.
run_emu_headless "$TMP_DIR/bench1.out" "$TMP_DIR/bench1.err" --cpi-model --stats "$BENCH_ELF"
if [ "$RC" -ne 0 ]; then
    record_fail "m2_bench --cpi-model run (rc=$RC)"
else
    i1="$(stats_field "$TMP_DIR/bench1.err" instret)"
    c1="$(stats_field "$TMP_DIR/bench1.err" cycle)"
    if [ -n "$i1" ] && [ -n "$c1" ] && [ "$i1" -gt 0 ] && [ "$c1" -gt "$i1" ]; then
        record_pass "--cpi-model: instret=$i1 cycle=$c1 (cycle > instret)"
    else
        record_fail "--cpi-model: instret=$i1 cycle=$c1 (expected cycle > instret)"
    fi
fi

# ---------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------
echo ""
echo "================================================================"
echo " M5 Regression Summary"
echo "================================================================"
printf " %-46s | %6s\n" "Suite" "PASS/FAIL"
echo "--------------------------------+--------+-------"
printf " %-46s | %3d/%-3d\n" "M5 cycle model + custom INT8 vdot" "$PASS" "$FAIL"
echo "--------------------------------+--------+-------"

if [ "$FAIL" -ne 0 ]; then
    echo "Failed checks:" >&2
    for n in "${FAILED_NAMES[@]}"; do
        echo "  - $n" >&2
    done
    exit 1
fi

echo "[run_m5] ALL M5 REGRESSION CHECKS PASSED."
