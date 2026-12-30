#!/usr/bin/env bash
# scripts/regress/run_m3.sh - M3 (Zicsr / CLINT / M-U Bus Isolation / Micro-OS)
# automated regression suite.
#
#   1) Disassembly & source hygiene:
#      - build/kernel.elf (entry 0x80000000, 32-bit RV32IM_Zicsr only, 0 (gp)
#        relative addressing, 0 soft-arith helpers, 0 dynamic heap)
#      - build/fault_demo.elf (entry 0x80400000, 32-bit RV32IM_Zicsr only,
#        0 gp refs anywhere, 0 soft-arith helpers)
#      - Host emu/*.c emu/*.h pure-C11 / zero-POSIX / binary-fopen check
#   2) Official upstream rv32mi-p-* ISA tests (riscv_test_m3.h):
#      - 5 required core tests: illegal, mcsr, ma_addr, scall, sbreak
#      - 7 bonus tests: shamt, ma_fetch, lh-misaligned, lw-misaligned,
#        sh-misaligned, sw-misaligned, instret_overflow
#   3) M3 bare-metal unit test (guest/isa-tests/m3_clint_test.c) + --mtime-div:
#      - CLINT reset, monotonic mtime, RO mtime, live mip.MTIP, width/align
#      - CSR WARL/RO & Zicsr rd==0 / rs1==0 side-effect rules
#      - M-mode & U-mode (with MIE=0) timer IRQs, re-arming, mret transitions
#      - U-mode bus R/W/X matrix & alignment-before-permission ordering
#   4) End-to-end Micro-OS + hardware isolation + trampoline + syscall security:
#      - Boot kernel.elf with -r build/fault_demo.elf
#      - Verify boot self-test log & RomFS discovery
#      - Trigger ALL 5 U-mode isolation faults (1: UART write mcause=7,
#        2: Kernel RAM read mcause=5, 3: Kernel RAM exec mcause=1,
#        4: RomFS write mcause=7, 5: U-mode CSR read mcause=2), verifying EACH
#        is caught, logged (mcause/mepc/mtval), and recovered to OS menu!
#      - Re-launch fault_demo.elf, run case '6' (syscall pointer validation
#        -EFAULT/-EINVAL/-ENOENT/-ENOSYS, zero-copy RomFS ELF_MAGIC, perf/time,
#        31-GPR + sp preservation across ecall & timer IRQ), exit cleanly (ESC),
#        verify CLINT timer ticks > 0, and shut down OS menu cleanly (exit 0).
#      - Verify PPM framebuffer dumps & ELF loader rejection of Kernel-RAM ELF.
#   5) Negative CLI / RomFS / --mtime-div error checks.

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

EMU="${EMU:-build/mycomputer}"
GUEST_CC="${GUEST_CC:-clang}"
OBJDUMP="${OBJDUMP:-llvm-objdump}"
PYTHON="${PYTHON:-python3}"
RUN_TIMEOUT="${RUN_TIMEOUT:-60}"

KERNEL_ELF="build/kernel.elf"
FAULT_DEMO_ELF="build/fault_demo.elf"
KERN_SMOKE_ELF="build/m0_kernel_smoke.elf"

RISCV_TESTS_DIR="third_party/riscv-tests"
ISA_OUT_DIR="build/isa-tests"
M3_UNIT_ELF="${ISA_OUT_DIR}/m3_clint_test.elf"
FRAME_PREFIX="build/m3_frame"

FB_W=960
FB_H=540

RV32MI_FLAGS_BASE=(
    --target=riscv32
    -march=rv32im_zicsr
    -mabi=ilp32
    -mstrict-align
    -mno-relax
    -ffreestanding
    -nostdlib
    -include guest/isa-tests/riscv_test_m3.h
    -Icommon
    -Iguest/isa-tests
    "-I${RISCV_TESTS_DIR}/isa/macros/scalar"
    -fuse-ld=lld
)

GUEST_C_FLAGS=(
    --target=riscv32
    -march=rv32im_zicsr
    -mabi=ilp32
    -mstrict-align
    -mno-relax
    -ffreestanding
    -nostdlib
    -O2
    -std=c11
    -Wall
    -Wextra
    -Werror
    -Icommon
    -Iguest/common
)

RV32MI_CORE_TESTS=(
    illegal
    mcsr
    ma_addr
    scall
    sbreak
)

RV32MI_BONUS_TESTS=(
    shamt
    ma_fetch
    lh-misaligned
    lw-misaligned
    sh-misaligned
    sw-misaligned
    instret_overflow
)

HYG_PASS=0;  HYG_FAIL=0
MI_PASS=0;   MI_FAIL=0
UNIT_PASS=0; UNIT_FAIL=0
OS_PASS=0;   OS_FAIL=0
CLI_PASS=0;  CLI_FAIL=0
FAILED_NAMES=()

record_pass() {
    local cat="$1" name="$2" detail="$3"
    case "$cat" in
        hyg)  HYG_PASS=$((HYG_PASS + 1)) ;;
        mi)   MI_PASS=$((MI_PASS + 1)) ;;
        unit) UNIT_PASS=$((UNIT_PASS + 1)) ;;
        os)   OS_PASS=$((OS_PASS + 1)) ;;
        cli)  CLI_PASS=$((CLI_PASS + 1)) ;;
    esac
    printf '  [PASS] %-44s %s\n' "$name" "$detail"
}

record_fail() {
    local cat="$1" name="$2" reason="$3"
    case "$cat" in
        hyg)  HYG_FAIL=$((HYG_FAIL + 1)) ;;
        mi)   MI_FAIL=$((MI_FAIL + 1)) ;;
        unit) UNIT_FAIL=$((UNIT_FAIL + 1)) ;;
        os)   OS_FAIL=$((OS_FAIL + 1)) ;;
        cli)  CLI_FAIL=$((CLI_FAIL + 1)) ;;
    esac
    FAILED_NAMES+=("$name ($reason)")
    printf '  [FAIL] %-44s %s\n' "$name" "$reason"
}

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

# check_elf_hygiene <elf> <expected_entry> <gp_mode: strict|kernel_trap>
check_elf_hygiene() {
    local elf="$1"
    local expected_entry="$2"
    local gp_mode="$3"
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
    syms="$("$OBJDUMP" -t "$elf" 2>/dev/null || true)"

    if printf '%s\n' "$syms" | grep -Eq '__global_pointer\$'; then
        echo "__global_pointer\$ symbol present"
        return 1
    fi

    if [ "$gp_mode" = "strict" ]; then
        bad_gp="$(printf '%s\n' "$body_lines" | grep -E '\bgp\b' || true)"
        if [ -n "$bad_gp" ]; then
            echo "forbidden gp reference detected: $(printf '%s\n' "$bad_gp" | head -n 1)"
            return 1
        fi
    else
        # Kernel trap.S legitimately saves/restores/clears x3 (gp) as a user GPR,
        # but must NEVER use gp-relative addressing `(gp)` or auipc/addi gp relaxation.
        bad_gp="$(printf '%s\n' "$body_lines" | grep -E '\(gp\)' || true)"
        if [ -n "$bad_gp" ]; then
            echo "forbidden gp-relative addressing (gp) detected: $(printf '%s\n' "$bad_gp" | head -n 1)"
            return 1
        fi
        bad_gp_other="$(printf '%s\n' "$insn_lines" | grep -E '\bgp\b' | grep -Ev '(sw|lw)[[:space:]]+gp,[[:space:]]*(0x)?[0-9a-fA-F]+\(sp\)|mv[[:space:]]+gp,[[:space:]]*zero|li[[:space:]]+gp,[[:space:]]*0' || true)"
        if [ -n "$bad_gp_other" ]; then
            echo "unexpected gp instruction outside trap x3 save/restore: $(printf '%s\n' "$bad_gp_other" | head -n 1)"
            return 1
        fi
    fi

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
    print("bad PPM header"); sys.exit(1)
exp = len(hdr) + w * h * 3
if len(data) != exp:
    print("bad PPM size %d (expected %d)" % (len(data), exp)); sys.exit(1)
px = data[len(hdr):]
colours = set()
for i in range(0, len(px), 21):
    colours.add(px[i:i + 3])
    if len(colours) > 4096:
        break
if len(colours) < 6:
    print("frame looks blank (only %d colours)" % len(colours)); sys.exit(1)
print("%s %d" % (hashlib.sha256(data).hexdigest(), len(colours)))
PYEOF
}

if [ ! -x "$EMU" ]; then
    echo "[run_m3] ERROR: emulator binary '$EMU' not found or not executable." >&2
    exit 1
fi
if ! command -v "$PYTHON" >/dev/null 2>&1; then
    echo "[run_m3] ERROR: '$PYTHON' is required." >&2
    exit 1
fi

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

# ---------------------------------------------------------------------------
# 1. ELF Disassembly Hygiene, Zero-Heap Kernel Check & Host Pure-C11 Check
# ---------------------------------------------------------------------------
echo "[run_m3] (1/5) ELF disassembly hygiene, zero-heap check & host pure-C11 check ..."

if [ ! -f "$KERNEL_ELF" ]; then
    record_fail hyg "kernel.elf (hygiene)" "missing $KERNEL_ELF"
elif reason="$(check_elf_hygiene "$KERNEL_ELF" 0x80000000 kernel_trap)"; then
    record_pass hyg "kernel.elf (hygiene)" "(entry 0x80000000, 32-bit RV32IM_Zicsr, 0 (gp), 0 helpers)"
else
    record_fail hyg "kernel.elf (hygiene)" "$reason"
fi

if [ ! -f "$FAULT_DEMO_ELF" ]; then
    record_fail hyg "fault_demo.elf (hygiene)" "missing $FAULT_DEMO_ELF"
elif reason="$(check_elf_hygiene "$FAULT_DEMO_ELF" 0x80400000 strict)"; then
    record_pass hyg "fault_demo.elf (hygiene)" "(entry 0x80400000, 32-bit RV32IM_Zicsr, 0 gp, 0 helpers)"
else
    record_fail hyg "fault_demo.elf (hygiene)" "$reason"
fi

if heap_sym="$("$OBJDUMP" -t "$KERNEL_ELF" "$FAULT_DEMO_ELF" | grep -E '\b(kmalloc|kfree|malloc|free|calloc|realloc)\b' || true)" && [ -z "$heap_sym" ]; then
    record_pass hyg "zero dynamic heap (kernel & fault_demo)" "(0 kmalloc/kfree/malloc/free symbols)"
else
    record_fail hyg "zero dynamic heap (kernel & fault_demo)" "found heap symbol: $(printf '%s\n' "$heap_sym" | head -n 1)"
fi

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
# 2. Official rv32mi-p-* Core (5) & Bonus (7) ISA Tests
# ---------------------------------------------------------------------------
echo "[run_m3] (2/5) Building & running official rv32mi-p-* (5 core + 7 bonus) ..."
mkdir -p "$ISA_OUT_DIR"

build_and_run_rv32mi() {
    local t="$1"
    local kind="$2"
    local ldscript="guest/common/link_kernel.ld"
    # scall drops to U-mode via mret into its own .text; link in User RAM (M/U R/W/X).
    if [ "$t" = "scall" ]; then
        ldscript="guest/common/link_user.ld"
    fi
    local src="${RISCV_TESTS_DIR}/isa/rv32mi/${t}.S"
    local elf="${ISA_OUT_DIR}/rv32mi-p-${t}.elf"

    if [ ! -f "$src" ]; then
        record_fail mi "rv32mi-p-${t} (${kind})" "missing $src"
        return
    fi
    if ! "$GUEST_CC" "${RV32MI_FLAGS_BASE[@]}" -T "$ldscript" "$src" -o "$elf" 2>"$TMP_DIR/cc.err"; then
        record_fail mi "rv32mi-p-${t} (${kind})" "compile failed: $(head -n 1 "$TMP_DIR/cc.err")"
        return
    fi
    run_emu_headless "$TMP_DIR/mi.out" "$TMP_DIR/mi.err" --headless --max-insts 2000000 "$elf"
    if [ "$RC" -eq 0 ]; then
        record_pass mi "rv32mi-p-${t} (${kind})" "(exit 0)"
    else
        record_fail mi "rv32mi-p-${t} (${kind})" "$(rc_reason "$RC") (TESTNUM=$RC)"
    fi
}

for t in "${RV32MI_CORE_TESTS[@]}"; do
    build_and_run_rv32mi "$t" "core"
done

for t in "${RV32MI_BONUS_TESTS[@]}"; do
    build_and_run_rv32mi "$t" "bonus"
done

# ---------------------------------------------------------------------------
# 3. Focused M3 Bare-Metal Unit Test (CLINT / CSR / M-U Isolation / --mtime-div)
# ---------------------------------------------------------------------------
echo "[run_m3] (3/5) Building & running M3 bare-metal CLINT/CSR/isolation unit tests ..."

if "$GUEST_CC" "${GUEST_C_FLAGS[@]}" -c guest/isa-tests/m3_clint_test.c -o "$TMP_DIR/m3_clint_test.o" 2>"$TMP_DIR/cc.err" && \
   "$GUEST_CC" --target=riscv32 -march=rv32im_zicsr -mabi=ilp32 -mstrict-align -mno-relax -ffreestanding -nostdlib \
       -fuse-ld=lld -T guest/common/link_kernel.ld \
       build/start_kernel.o build/string.o build/printf.o build/putchar_uart.o "$TMP_DIR/m3_clint_test.o" \
       -o "$M3_UNIT_ELF" 2>>"$TMP_DIR/cc.err"; then

    if reason="$(check_elf_hygiene "$M3_UNIT_ELF" 0x80000000 strict)"; then
        record_pass unit "m3_clint_test.elf (hygiene)" "(entry 0x80000000, 0 gp, 0 helpers)"
    else
        record_fail unit "m3_clint_test.elf (hygiene)" "$reason"
    fi

    run_emu_headless "$TMP_DIR/u1.out" "$TMP_DIR/u1.err" --headless --max-insts 5000000 "$M3_UNIT_ELF"
    if [ "$RC" -eq 0 ] && grep -Fq "[m3_clint_test] ALL CHECKS PASSED" "$TMP_DIR/u1.out"; then
        record_pass unit "m3_clint_test (default --mtime-div 1)" "(exit 0, M/U timer + CSR + bus checks OK)"
    else
        record_fail unit "m3_clint_test (default --mtime-div 1)" "$(rc_reason "$RC"): $(tail -n 1 "$TMP_DIR/u1.out") $(head -n 1 "$TMP_DIR/u1.err")"
    fi

    run_emu_headless "$TMP_DIR/u4.out" "$TMP_DIR/u4.err" --headless --mtime-div 4 --max-insts 5000000 "$M3_UNIT_ELF"
    if [ "$RC" -eq 0 ] && grep -Fq "[m3_clint_test] ALL CHECKS PASSED" "$TMP_DIR/u4.out"; then
        md1="$(sed -nE 's/.*mtime_delta=([0-9]+).*/\1/p' "$TMP_DIR/u1.out" | tail -n 1)"
        md4="$(sed -nE 's/.*mtime_delta=([0-9]+).*/\1/p' "$TMP_DIR/u4.out" | tail -n 1)"
        if [ -n "$md1" ] && [ -n "$md4" ] && [ "$md1" -gt $((md4 * 2)) ]; then
            record_pass unit "m3_clint_test (--mtime-div 4 scaling)" "(mtime_delta div1=$md1 vs div4=$md4)"
        else
            record_fail unit "m3_clint_test (--mtime-div 4 scaling)" "unexpected mtime_delta div1=$md1 div4=$md4"
        fi
    else
        record_fail unit "m3_clint_test (--mtime-div 4 scaling)" "$(rc_reason "$RC")"
    fi
else
    record_fail unit "m3_clint_test.elf build" "compile/link failed: $(head -n 2 "$TMP_DIR/cc.err")"
fi

# ---------------------------------------------------------------------------
# 4. End-to-End Micro-OS + 5 Hardware Isolation Faults + Syscall Audit + Recovery
# ---------------------------------------------------------------------------
echo "[run_m3] (4/5) End-to-end Micro-OS + fault_demo isolation & recovery suite ..."

rm -f "${FRAME_PREFIX}"_*.ppm
# Key script:
#   menu(1) -> fault_demo(1: UART write mcause=7) ->
#   menu(1) -> fault_demo(2: Kernel RAM read mcause=5) ->
#   menu(1) -> fault_demo(3: Kernel RAM exec mcause=1) ->
#   menu(1) -> fault_demo(4: RomFS write mcause=7) ->
#   menu(1) -> fault_demo(5: U-mode csrr mstatus mcause=2) ->
#   menu(1) -> fault_demo(6: syscall & RomFS self-test -> esc: sys_exit(0)) ->
#   menu(q: clean shutdown)
INJECT_SEQ="1,1,1,2,1,3,1,4,1,5,1,6,esc,q"

run_emu_headless "$TMP_DIR/os.out" "$TMP_DIR/os.err" \
    --headless \
    --max-insts 80000000 \
    --dump-fb-seq "$FRAME_PREFIX" \
    --inject-keys "$INJECT_SEQ" \
    -r "$FAULT_DEMO_ELF" \
    "$KERNEL_ELF"

if [ "$RC" -eq 0 ]; then
    record_pass os "Micro-OS end-to-end exit code" "(exit 0 after 5 faults + self-test + shutdown)"
else
    record_fail os "Micro-OS end-to-end exit code" "$(rc_reason "$RC"): $(head -n 1 "$TMP_DIR/os.err")"
fi

# Boot self-test & RomFS checks
if grep -Fq "[boot] mhartid=0 misa=0x40101100" "$TMP_DIR/os.out" && \
   grep -Fq "[boot] CLINT timer: armed" "$TMP_DIR/os.out" && \
   grep -Fq "[boot] RomFS      : valid, 1 file(s)" "$TMP_DIR/os.out" && \
   grep -Fq "fault_demo.elf" "$TMP_DIR/os.out"; then
    record_pass os "Boot self-test & RomFS discovery log" "(misa, CLINT, RomFS fault_demo.elf OK)"
else
    record_fail os "Boot self-test & RomFS discovery log" "missing expected [boot] lines in UART output"
fi

# Verify each of the 5 U-mode hardware isolation faults was caught with exact mcause & mtval/mepc
if grep -Eq "\[kernel\] U-mode fault: Store Access Fault mcause=7 .* mtval=0x10000000" "$TMP_DIR/os.out"; then
    record_pass os "Fault [1] U-mode UART write -> mcause=7" "(mtval=0x10000000 caught)"
else
    record_fail os "Fault [1] U-mode UART write -> mcause=7" "missing mcause=7 mtval=0x10000000 diagnostic"
fi

if grep -Eq "\[kernel\] U-mode fault: Load Access Fault mcause=5 .* mtval=0x80000000" "$TMP_DIR/os.out"; then
    record_pass os "Fault [2] U-mode Kernel RAM read -> mcause=5" "(mtval=0x80000000 caught)"
else
    record_fail os "Fault [2] U-mode Kernel RAM read -> mcause=5" "missing mcause=5 mtval=0x80000000 diagnostic"
fi

if grep -Eq "\[kernel\] U-mode fault: Instruction Access Fault mcause=1 .* mepc=0x80000000 mtval=0x80000000" "$TMP_DIR/os.out"; then
    record_pass os "Fault [3] U-mode Kernel RAM exec -> mcause=1" "(mepc=0x80000000 mtval=0x80000000 caught)"
else
    record_fail os "Fault [3] U-mode Kernel RAM exec -> mcause=1" "missing mcause=1 mepc/mtval=0x80000000 diagnostic"
fi

if grep -Eq "\[kernel\] U-mode fault: Store Access Fault mcause=7 .* mtval=0x81000000" "$TMP_DIR/os.out"; then
    record_pass os "Fault [4] U-mode RomFS write -> mcause=7" "(mtval=0x81000000 caught)"
else
    record_fail os "Fault [4] U-mode RomFS write -> mcause=7" "missing mcause=7 mtval=0x81000000 diagnostic"
fi

if grep -Eq "\[kernel\] U-mode fault: Illegal Instruction mcause=2 " "$TMP_DIR/os.out"; then
    record_pass os "Fault [5] U-mode CSR read -> mcause=2" "(Illegal Instruction caught)"
else
    record_fail os "Fault [5] U-mode CSR read -> mcause=2" "missing mcause=2 diagnostic"
fi

recover_cnt="$(grep -Fc "[kernel] Recovered from U-mode fault in 'fault_demo.elf'; back in OS menu" "$TMP_DIR/os.out" || true)"
if [ "$recover_cnt" -eq 5 ]; then
    record_pass os "Trampoline recovery count == 5" "(5/5 faults returned cleanly to OS menu)"
else
    record_fail os "Trampoline recovery count == 5" "got $recover_cnt recoveries (expected 5)"
fi

if grep -Fq "[fault_demo] SELF-TEST PASS" "$TMP_DIR/os.out"; then
    selftest_line="$(grep -F "[fault_demo] SELF-TEST PASS" "$TMP_DIR/os.out" | tail -n 1)"
    record_pass os "Case [6] Syscall security & RomFS zero-copy" "(${selftest_line#\[fault_demo\] })"
else
    record_fail os "Case [6] Syscall security & RomFS zero-copy" "missing '[fault_demo] SELF-TEST PASS'"
fi

if grep -Fq "[kernel] App 'fault_demo.elf' exited cleanly (code=0," "$TMP_DIR/os.out"; then
    record_pass os "Clean U-mode sys_exit(0) return to menu" "(code=0)"
else
    record_fail os "Clean U-mode sys_exit(0) return to menu" "missing clean exit log"
fi

final_ticks="$(sed -nE 's/.*\[kernel\] Shutdown requested \(timer_ticks=([0-9]+)\).*/\1/p' "$TMP_DIR/os.out" | tail -n 1)"
if [ -n "$final_ticks" ] && [ "$final_ticks" -gt 0 ]; then
    record_pass os "CLINT timer ticks advanced during OS run" "(timer_ticks=$final_ticks)"
else
    record_fail os "CLINT timer ticks advanced during OS run" "timer_ticks='${final_ticks:-missing}' (expected > 0)"
fi

nframes="$(ls "${FRAME_PREFIX}"_*.ppm 2>/dev/null | wc -l || true)"
if [ "$nframes" -eq 14 ] && res0="$(ppm_check "${FRAME_PREFIX}_000.ppm")" && res12="$(ppm_check "${FRAME_PREFIX}_012.ppm")"; then
    record_pass os "Headless PPM sequence (14 frames 960x540)" "(menu=${res0%% *}.. selftest=${res12%% *}..)"
else
    record_fail os "Headless PPM sequence (14 frames 960x540)" "found $nframes frames (expected 14 valid PPMs)"
fi

# Kernel ELF32 loader boundary protection: reject an ELF linked at Kernel RAM (0x80000000)
# and also verify `-r name=path` explicit RomFS naming!
if [ -f "$KERN_SMOKE_ELF" ]; then
    run_emu_headless "$TMP_DIR/badelf.out" "$TMP_DIR/badelf.err" \
        --headless --max-insts 20000000 --inject-keys 1,q \
        -r "bad_kern.elf=${KERN_SMOKE_ELF}" \
        "$KERNEL_ELF"
    if [ "$RC" -eq 0 ] && grep -Fq "[kernel] Failed to load 'bad_kern.elf'" "$TMP_DIR/badelf.out"; then
        record_pass os "Kernel ELF loader rejects Kernel-RAM PT_LOAD" "(-r bad_kern.elf=... safely rejected, exit 0)"
    else
        record_fail os "Kernel ELF loader rejects Kernel-RAM PT_LOAD" "$(rc_reason "$RC")"
    fi
fi

# Empty RomFS boot (zero -r flags) + clean shutdown
run_emu_headless "$TMP_DIR/noromfs.out" "$TMP_DIR/noromfs.err" \
    --headless --max-insts 20000000 --inject-keys esc \
    "$KERNEL_ELF"
if [ "$RC" -eq 0 ] && grep -Fq "[boot] Runnable .elf apps: 0" "$TMP_DIR/noromfs.out"; then
    record_pass os "Boot Micro-OS with zero -r flags (empty RomFS)" "(exit 0)"
else
    record_fail os "Boot Micro-OS with zero -r flags (empty RomFS)" "$(rc_reason "$RC")"
fi

# ---------------------------------------------------------------------------
# 5. Negative CLI / RomFS / --mtime-div Error Handling
# ---------------------------------------------------------------------------
echo "[run_m3] (5/5) Negative RomFS & --mtime-div CLI checks ..."

expect_cli_fail() {
    local label="$1"
    shift
    run_emu_headless "$TMP_DIR/cli.out" "$TMP_DIR/cli.err" --headless "$@"
    if [ "$RC" -ne 0 ] && [ "$RC" -ne 124 ] && [ -s "$TMP_DIR/cli.err" ]; then
        record_pass cli "$label" "(exit $RC)"
    else
        record_fail cli "$label" "expected non-zero error exit, got $(rc_reason "$RC")"
    fi
}

expect_cli_fail "RomFS missing host file (-r nonexistent)" \
    -r "$TMP_DIR/no_such_file.elf" "$KERNEL_ELF"

expect_cli_fail "RomFS duplicate entry name (-r dup)" \
    -r "$FAULT_DEMO_ELF" -r "fault_demo.elf=${FAULT_DEMO_ELF}" "$KERNEL_ELF"

expect_cli_fail "RomFS name > 31 chars rejected" \
    -r "name_exceeding_thirty_one_chars_limit.elf=${FAULT_DEMO_ELF}" "$KERNEL_ELF"

expect_cli_fail "Invalid --mtime-div 0 rejected" \
    --mtime-div 0 "$KERNEL_ELF"

expect_cli_fail "Invalid --mtime-div non-numeric rejected" \
    --mtime-div abc "$KERNEL_ELF"

# ---------------------------------------------------------------------------
# Summary
# ---------------------------------------------------------------------------
TOTAL_PASS=$((HYG_PASS + MI_PASS + UNIT_PASS + OS_PASS + CLI_PASS))
TOTAL_FAIL=$((HYG_FAIL + MI_FAIL + UNIT_FAIL + OS_FAIL + CLI_FAIL))

echo ""
echo "================================================================"
echo " M3 Regression Summary"
echo "================================================================"
printf " %-30s | %6s | %6s | %6s\n" "Suite" "PASS" "FAIL" "TOTAL"
echo "--------------------------------+--------+--------+-------"
printf " %-30s | %6d | %6d | %6d\n" "ELF / Zero-Heap / Host C11" "$HYG_PASS" "$HYG_FAIL" "$((HYG_PASS + HYG_FAIL))"
printf " %-30s | %6d | %6d | %6d\n" "rv32mi-p-* (5 core + 7 bonus)" "$MI_PASS" "$MI_FAIL" "$((MI_PASS + MI_FAIL))"
printf " %-30s | %6d | %6d | %6d\n" "M3 CLINT/CSR/Bus Unit Tests" "$UNIT_PASS" "$UNIT_FAIL" "$((UNIT_PASS + UNIT_FAIL))"
printf " %-30s | %6d | %6d | %6d\n" "Micro-OS + Isolation + Audit" "$OS_PASS" "$OS_FAIL" "$((OS_PASS + OS_FAIL))"
printf " %-30s | %6d | %6d | %6d\n" "Negative CLI / RomFS Checks" "$CLI_PASS" "$CLI_FAIL" "$((CLI_PASS + CLI_FAIL))"
echo "--------------------------------+--------+--------+-------"
printf " %-30s | %6d | %6d | %6d\n" "TOTAL" "$TOTAL_PASS" "$TOTAL_FAIL" "$((TOTAL_PASS + TOTAL_FAIL))"
echo "================================================================"

if [ "$TOTAL_FAIL" -ne 0 ]; then
    echo "[run_m3] FAILED checks:"
    for item in "${FAILED_NAMES[@]}"; do
        echo "  - $item"
    done
    exit 1
fi

echo "[run_m3] ALL M3 REGRESSION CHECKS PASSED."
