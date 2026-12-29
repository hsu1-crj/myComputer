#!/usr/bin/env bash
# scripts/regress/run_m1.sh - M1 RV32IM automated regression suite.
#
# Builds all official rv32ui/rv32um ISA tests and M1 negative/fault unit tests
# into build/isa-tests/, then executes build/mycomputer on:
#   1) build/m0_kernel_smoke.elf (+ --itrace stderr/stdout isolation check)
#   2) build/m1_demo.elf (+ M0 disassembly hygiene checks)
#   3) Official rv32ui-p-* (41 pass tests excl. fence_i & ma_data; ma_data
#      verified to trap with mcause=4 per strict-alignment spec)
#   4) Official rv32um-p-* (all 8 M-extension tests)
#   5) guest/isa-tests/m1_faults/* (15 fault & edge-case tests)

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

EMU="${EMU:-build/mycomputer}"
GUEST_CC="${GUEST_CC:-clang}"
OBJDUMP="${OBJDUMP:-llvm-objdump}"

RISCV_TESTS_DIR="third_party/riscv-tests"
ISA_OUT_DIR="build/isa-tests"
FAULTS_OUT_DIR="$ISA_OUT_DIR/m1_faults"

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
    "-I${RISCV_TESTS_DIR}/isa/macros/scalar"
    -fuse-ld=lld
    -T guest/common/link_kernel.ld
)

# Official rv32ui tests from Makefrag, excluding:
#   - fence_i (Zifencei not in M1 RV32IM)
#   - ma_data (expects hardware misaligned ld/st; verified separately to trap mcause=4)
RV32UI_TESTS=(
    simple
    add addi
    and andi
    auipc
    beq bge bgeu blt bltu bne
    fence
    jal jalr
    lb lbu lh lhu lw ld_st
    lui
    or ori
    sb sh sw st_ld
    sll slli
    slt slti sltiu sltu
    sra srai
    srl srli
    sub
    xor xori
)

RV32UM_TESTS=(
    div divu
    mul mulh mulhsu mulhu
    rem remu
)

# Counters per category
SMOKE_PASS=0; SMOKE_FAIL=0
UI_PASS=0;    UI_FAIL=0
UM_PASS=0;    UM_FAIL=0
FAULT_PASS=0; FAULT_FAIL=0

FAILED_NAMES=()

record_pass() {
    local cat="$1"
    case "$cat" in
        smoke) SMOKE_PASS=$((SMOKE_PASS + 1)) ;;
        ui)    UI_PASS=$((UI_PASS + 1)) ;;
        um)    UM_PASS=$((UM_PASS + 1)) ;;
        fault) FAULT_PASS=$((FAULT_PASS + 1)) ;;
    esac
}

record_fail() {
    local cat="$1" name="$2" reason="$3"
    case "$cat" in
        smoke) SMOKE_FAIL=$((SMOKE_FAIL + 1)) ;;
        ui)    UI_FAIL=$((UI_FAIL + 1)) ;;
        um)    UM_FAIL=$((UM_FAIL + 1)) ;;
        fault) FAULT_FAIL=$((FAULT_FAIL + 1)) ;;
    esac
    FAILED_NAMES+=("$name ($reason)")
    printf '  [FAIL] %-34s %s\n' "$name" "$reason"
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
        echo "compressed / non-32-bit instruction detected"
        return 1
    fi
    bad_c_mnem="$(printf '%s\n' "$insn_lines" | grep -E '^[[:space:]]*[0-9a-fA-F]+:[[:space:]]+[0-9a-fA-F]{8}[[:space:]]+c\.' || true)"
    if [ -n "$bad_c_mnem" ]; then
        echo "compressed c.* mnemonic detected"
        return 1
    fi
    body_lines="$(printf '%s\n' "$disasm" | tail -n +3)"
    bad_gp="$(printf '%s\n' "$body_lines" | grep -E '\bgp\b' || true)"
    if [ -n "$bad_gp" ]; then
        echo "forbidden gp reference detected"
        return 1
    fi
    syms="$("$OBJDUMP" -t "$elf" 2>/dev/null || true)"
    bad_helper="$(printf '%s\n%s\n' "$body_lines" "$syms" | grep -E '\b(__mulsi3|__divsi3|__udivsi3|__modsi3|__umodsi3|__divdi3|__udivdi3|__moddi3|__umoddi3)\b' || true)"
    if [ -n "$bad_helper" ]; then
        echo "forbidden software arithmetic helper detected"
        return 1
    fi
    hdr="$("$OBJDUMP" -f "$elf")"
    if ! printf '%s\n' "$hdr" | grep -Eiq "start address:[[:space:]]*${expected_entry}$"; then
        echo "expected entry ${expected_entry}"
        return 1
    fi
    return 0
}

echo "[run_m1] Building official riscv-tests & m1_faults ELFs into ${ISA_OUT_DIR}/ ..."
mkdir -p "$ISA_OUT_DIR" "$FAULTS_OUT_DIR"

for t in "${RV32UI_TESTS[@]}" ma_data; do
    "$GUEST_CC" "${COMMON_ASM_FLAGS[@]}" \
        "${RISCV_TESTS_DIR}/isa/rv32ui/${t}.S" \
        -o "${ISA_OUT_DIR}/rv32ui-p-${t}.elf"
done

for t in "${RV32UM_TESTS[@]}"; do
    "$GUEST_CC" "${COMMON_ASM_FLAGS[@]}" \
        "${RISCV_TESTS_DIR}/isa/rv32um/${t}.S" \
        -o "${ISA_OUT_DIR}/rv32um-p-${t}.elf"
done

for src in guest/isa-tests/m1_faults/*.S; do
    name="$(basename "$src" .S)"
    "$GUEST_CC" "${COMMON_ASM_FLAGS[@]}" \
        "$src" \
        -o "${FAULTS_OUT_DIR}/${name}.elf"
done

if [ ! -x "$EMU" ]; then
    echo "[run_m1] ERROR: emulator binary '$EMU' not found or not executable." >&2
    exit 1
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

# ---------------------------------------------------------------------------
# 1. Smoke & M1 Demo + --itrace check
# ---------------------------------------------------------------------------
echo "[run_m1] (1/4) Running Smoke, M1 Demo, Disassembly Hygiene & --itrace ..."

# 1a. m0_kernel_smoke.elf
if [ ! -f build/m0_kernel_smoke.elf ]; then
    record_fail smoke "m0_kernel_smoke.elf" "missing build/m0_kernel_smoke.elf"
else
    set +e
    "$EMU" build/m0_kernel_smoke.elf >"$TMP_DIR/smoke.out" 2>"$TMP_DIR/smoke.err"
    rc=$?
    set -e
    if [ "$rc" -ne 0 ]; then
        record_fail smoke "m0_kernel_smoke.elf" "exit=$rc (expected 0)"
    elif ! grep -Fq "M0 kernel smoke OK" "$TMP_DIR/smoke.out"; then
        record_fail smoke "m0_kernel_smoke.elf" "stdout missing 'M0 kernel smoke OK'"
    else
        record_pass smoke
        printf '  [PASS] %-34s (exit 0, UART output OK)\n' "m0_kernel_smoke.elf"
    fi

    # 1b. --itrace check on m0_kernel_smoke.elf
    set +e
    "$EMU" --itrace build/m0_kernel_smoke.elf >"$TMP_DIR/itrace.out" 2>"$TMP_DIR/itrace.err"
    rc=$?
    set -e
    if [ "$rc" -ne 0 ]; then
        record_fail smoke "m0_kernel_smoke (--itrace)" "exit=$rc (expected 0)"
    elif ! cmp -s "$TMP_DIR/smoke.out" "$TMP_DIR/itrace.out"; then
        record_fail smoke "m0_kernel_smoke (--itrace)" "--itrace polluted stdout"
    elif ! grep -Eiq '80000000' "$TMP_DIR/itrace.err"; then
        record_fail smoke "m0_kernel_smoke (--itrace)" "stderr missing instruction trace at 0x80000000"
    else
        record_pass smoke
        printf '  [PASS] %-34s (stdout clean, trace on stderr)\n' "m0_kernel_smoke (--itrace)"
    fi
fi

# 1c. m1_demo.elf + disassembly hygiene
if [ ! -f build/m1_demo.elf ]; then
    record_fail smoke "m1_demo.elf" "missing build/m1_demo.elf"
else
    if reason="$(check_elf_hygiene build/m1_demo.elf 0x80000000)"; then
        record_pass smoke
        printf '  [PASS] %-34s (32-bit RV32IM_Zicsr, 0 gp, 0 helpers)\n' "m1_demo.elf (hygiene)"
    else
        record_fail smoke "m1_demo.elf (hygiene)" "$reason"
    fi

    set +e
    "$EMU" build/m1_demo.elf >"$TMP_DIR/demo.out" 2>"$TMP_DIR/demo.err"
    rc=$?
    set -e
    if [ "$rc" -ne 0 ]; then
        record_fail smoke "m1_demo.elf (run)" "exit=$rc (expected 0)"
    elif ! grep -Fq "Hello from MyComputer" "$TMP_DIR/demo.out"; then
        record_fail smoke "m1_demo.elf (run)" "stdout missing 'Hello from MyComputer'"
    else
        record_pass smoke
        printf '  [PASS] %-34s (exit 0, UART output OK)\n' "m1_demo.elf (run)"
    fi
fi

# ---------------------------------------------------------------------------
# 2. Official rv32ui-p-* (41 pass tests)
# ---------------------------------------------------------------------------
echo "[run_m1] (2/4) Running official rv32ui-p-* (${#RV32UI_TESTS[@]} tests, excl. fence_i & ma_data) ..."

for t in "${RV32UI_TESTS[@]}"; do
    elf="${ISA_OUT_DIR}/rv32ui-p-${t}.elf"
    set +e
    "$EMU" "$elf" >"$TMP_DIR/t.out" 2>"$TMP_DIR/t.err"
    rc=$?
    set -e
    if [ "$rc" -eq 0 ]; then
        record_pass ui
    else
        record_fail ui "rv32ui-p-${t}" "exit=$rc (TESTNUM=${rc})"
    fi
done

# ---------------------------------------------------------------------------
# 3. Official rv32um-p-* (8 tests)
# ---------------------------------------------------------------------------
echo "[run_m1] (3/4) Running official rv32um-p-* (${#RV32UM_TESTS[@]} tests) ..."

for t in "${RV32UM_TESTS[@]}"; do
    elf="${ISA_OUT_DIR}/rv32um-p-${t}.elf"
    set +e
    "$EMU" "$elf" >"$TMP_DIR/t.out" 2>"$TMP_DIR/t.err"
    rc=$?
    set -e
    if [ "$rc" -eq 0 ]; then
        record_pass um
    else
        record_fail um "rv32um-p-${t}" "exit=$rc (TESTNUM=${rc})"
    fi
done

# ---------------------------------------------------------------------------
# 4. M1 negative / fault / edge-case tests (+ rv32ui-p-ma_data strict-align check)
# ---------------------------------------------------------------------------
echo "[run_m1] (4/4) Running m1_faults/* & rv32ui-p-ma_data strict-align check ..."

run_fault_case() {
    local name="$1"
    local elf="$2"
    local expected_cause="$3"

    set +e
    "$EMU" "$elf" >"$TMP_DIR/f.out" 2>"$TMP_DIR/f.err"
    local rc=$?
    set -e

    if [ "$rc" -eq 0 ]; then
        record_fail fault "$name" "expected non-zero exit (mcause=$expected_cause), got exit=0"
    elif ! grep -Eiq "mcause[^0-9a-fx]*(0x0*)?${expected_cause}\b" "$TMP_DIR/f.err"; then
        record_fail fault "$name" "exit=$rc but stderr missing mcause=$expected_cause"
    else
        record_pass fault
        printf '  [PASS] %-34s (exit %d, mcause=%s)\n' "$name" "$rc" "$expected_cause"
    fi
}

run_fault_case "rv32ui-p-ma_data (strict-align)" "${ISA_OUT_DIR}/rv32ui-p-ma_data.elf" 4
run_fault_case "misaligned_fetch"                "${FAULTS_OUT_DIR}/misaligned_fetch.elf" 0
run_fault_case "access_fault_fetch_mmio"         "${FAULTS_OUT_DIR}/access_fault_fetch_mmio.elf" 1
run_fault_case "illegal_opcode"                  "${FAULTS_OUT_DIR}/illegal_opcode.elf" 2
run_fault_case "illegal_csr"                     "${FAULTS_OUT_DIR}/illegal_csr.elf" 2
run_fault_case "illegal_csr_write"               "${FAULTS_OUT_DIR}/illegal_csr_write.elf" 2
run_fault_case "misaligned_load_lh"              "${FAULTS_OUT_DIR}/misaligned_load_lh.elf" 4
run_fault_case "misaligned_load_lw"              "${FAULTS_OUT_DIR}/misaligned_load_lw.elf" 4
run_fault_case "access_fault_load_unmapped"      "${FAULTS_OUT_DIR}/access_fault_load_unmapped.elf" 5
run_fault_case "access_fault_load_past_ram"      "${FAULTS_OUT_DIR}/access_fault_load_past_ram.elf" 5
run_fault_case "access_fault_load_mmio_undef"    "${FAULTS_OUT_DIR}/access_fault_load_mmio_undef.elf" 5
run_fault_case "misaligned_store_sh"             "${FAULTS_OUT_DIR}/misaligned_store_sh.elf" 6
run_fault_case "misaligned_store_sw"             "${FAULTS_OUT_DIR}/misaligned_store_sw.elf" 6
run_fault_case "access_fault_store_unmapped"     "${FAULTS_OUT_DIR}/access_fault_store_unmapped.elf" 7
run_fault_case "access_fault_store_mmio_undef"   "${FAULTS_OUT_DIR}/access_fault_store_mmio_undef.elf" 7

# ebreak -> graceful halt (exit 0)
set +e
"$EMU" "${FAULTS_OUT_DIR}/ebreak_halt.elf" >"$TMP_DIR/eb.out" 2>"$TMP_DIR/eb.err"
rc=$?
set -e
if [ "$rc" -eq 0 ]; then
    record_pass fault
    printf '  [PASS] %-34s (exit 0, graceful halt)\n' "ebreak_halt"
else
    record_fail fault "ebreak_halt" "exit=$rc (expected 0)"
fi

# ---------------------------------------------------------------------------
# Summary Table
# ---------------------------------------------------------------------------
TOTAL_PASS=$((SMOKE_PASS + UI_PASS + UM_PASS + FAULT_PASS))
TOTAL_FAIL=$((SMOKE_FAIL + UI_FAIL + UM_FAIL + FAULT_FAIL))

echo ""
echo "================================================================"
echo " M1 Regression Summary"
echo "================================================================"
printf " %-28s | %6s | %6s | %6s\n" "Suite" "PASS" "FAIL" "TOTAL"
echo "------------------------------+--------+--------+-------"
printf " %-28s | %6d | %6d | %6d\n" "Smoke / Demo / --itrace" "$SMOKE_PASS" "$SMOKE_FAIL" "$((SMOKE_PASS + SMOKE_FAIL))"
printf " %-28s | %6d | %6d | %6d\n" "rv32ui-p-* (excl fence_i/ma)" "$UI_PASS" "$UI_FAIL" "$((UI_PASS + UI_FAIL))"
printf " %-28s | %6d | %6d | %6d\n" "rv32um-p-*" "$UM_PASS" "$UM_FAIL" "$((UM_PASS + UM_FAIL))"
printf " %-28s | %6d | %6d | %6d\n" "m1_faults/* + ma_data" "$FAULT_PASS" "$FAULT_FAIL" "$((FAULT_PASS + FAULT_FAIL))"
echo "------------------------------+--------+--------+-------"
printf " %-28s | %6d | %6d | %6d\n" "TOTAL" "$TOTAL_PASS" "$TOTAL_FAIL" "$((TOTAL_PASS + TOTAL_FAIL))"
echo "================================================================"

if [ "$TOTAL_FAIL" -ne 0 ]; then
    echo "[run_m1] FAILED tests:"
    for item in "${FAILED_NAMES[@]}"; do
        echo "  - $item"
    done
    exit 1
fi

echo "[run_m1] ALL M1 REGRESSION CHECKS PASSED."
