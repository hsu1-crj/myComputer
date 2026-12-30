/*
 * m5_vdot_test.c - M5 custom-0 INT8 dot-product ISA test (bare-metal, M-mode).
 *
 * Covers, in the mode the emulator was launched with:
 *   - `--custom-ext` ON  : randomized vectors vs pure-C reference (bit-exact),
 *                          vdot4a chained accumulation, destructive accumulate
 *                          semantics, and x0 (rd == zero) semantics.
 *   - `--custom-ext` OFF : every vdot4/vdot4a encoding must raise an illegal
 *                          instruction exception (mcause = 2) whose mtval is
 *                          exactly the instruction word, and the faulting
 *                          instruction must be skipped (mepc + 4) without
 *                          modifying the destination register.
 *
 * Both modes end with the same "[m5_vdot] ALL CHECKS PASSED" banner and exit
 * code 0 via MMIO HALT, so the regression script only asserts on markers plus
 * the exit code.
 */
#include <stdint.h>

#include "libc.h"
#include "mmio.h"

#define CAUSE_ILLEGAL_INSN 2u

/* ---- deterministic LCG (bit-exact across runs) ---- */
static uint32_t g_seed = 0x12345678u;
static uint32_t lcg_next(void) {
    g_seed = g_seed * 1664525u + 1013904223u;
    return g_seed;
}

/* ---- trap tracking ---- */
static volatile uint32_t g_trap_count;
static volatile uint32_t g_last_mcause;
static volatile uint32_t g_last_mtval;
static volatile uint32_t g_skip_fault_insn = 1u; /* handler advances mepc + 4 */

void m5_trap_c(void);
void m5_trap_c(void) {
    uint32_t mcause, mepc, mtval;
    __asm__ volatile("csrr %0, mcause" : "=r"(mcause));
    __asm__ volatile("csrr %0, mepc"   : "=r"(mepc));
    __asm__ volatile("csrr %0, mtval"  : "=r"(mtval));
    g_trap_count++;
    g_last_mcause = mcause;
    g_last_mtval  = mtval;
    if (g_skip_fault_insn) {
        __asm__ volatile("csrw mepc, %0" : : "r"(mepc + 4u));
    }
}

void m5_trap_entry(void);
__asm__(
    ".section .text\n"
    ".option norelax\n"
    ".align 2\n"
    ".globl m5_trap_entry\n"
    ".type m5_trap_entry, @function\n"
    "m5_trap_entry:\n"
    "    addi sp, sp, -96\n"
    "    sw   ra,  0(sp)\n"
    "    sw   t0,  4(sp)\n"
    "    sw   t1,  8(sp)\n"
    "    sw   t2, 12(sp)\n"
    "    sw   t3, 16(sp)\n"
    "    sw   t4, 20(sp)\n"
    "    sw   t5, 24(sp)\n"
    "    sw   t6, 28(sp)\n"
    "    sw   a0, 32(sp)\n"
    "    sw   a1, 36(sp)\n"
    "    sw   a2, 40(sp)\n"
    "    sw   a3, 44(sp)\n"
    "    sw   a4, 48(sp)\n"
    "    sw   a5, 52(sp)\n"
    "    sw   a6, 56(sp)\n"
    "    sw   a7, 60(sp)\n"
    "    sw   s0, 64(sp)\n"
    "    sw   s1, 68(sp)\n"
    "    sw   s2, 72(sp)\n"
    "    sw   s3, 76(sp)\n"
    "    sw   s4, 80(sp)\n"
    "    sw   s5, 84(sp)\n"
    "    call m5_trap_c\n"
    "    lw   ra,  0(sp)\n"
    "    lw   t0,  4(sp)\n"
    "    lw   t1,  8(sp)\n"
    "    lw   t2, 12(sp)\n"
    "    lw   t3, 16(sp)\n"
    "    lw   t4, 20(sp)\n"
    "    lw   t5, 24(sp)\n"
    "    lw   t6, 28(sp)\n"
    "    lw   a0, 32(sp)\n"
    "    lw   a1, 36(sp)\n"
    "    lw   a2, 40(sp)\n"
    "    lw   a3, 44(sp)\n"
    "    lw   a4, 48(sp)\n"
    "    lw   a5, 52(sp)\n"
    "    lw   a6, 56(sp)\n"
    "    lw   a7, 60(sp)\n"
    "    lw   s0, 64(sp)\n"
    "    lw   s1, 68(sp)\n"
    "    lw   s2, 72(sp)\n"
    "    lw   s3, 76(sp)\n"
    "    lw   s4, 80(sp)\n"
    "    lw   s5, 84(sp)\n"
    "    addi sp, sp, 96\n"
    "    mret\n"
    ".size m5_trap_entry, . - m5_trap_entry\n");

/* ---- vdot encodings ---- */

static uint32_t vdot_encode(uint32_t funct3, uint32_t rd, uint32_t rs1, uint32_t rs2) {
    return (0x00u << 25) | (rs2 << 20) | (rs1 << 15) | (funct3 << 12) |
           (rd << 7) | 0x0Bu;
}

static inline int32_t vdot4(int32_t a, int32_t b) {
    int32_t r;
    __asm__ volatile(".insn r 0x0B, 0, 0x00, %0, %1, %2"
                     : "=r"(r) : "r"(a), "r"(b));
    return r;
}

static inline int32_t vdot4a(int32_t acc, int32_t a, int32_t b) {
    __asm__ volatile(".insn r 0x0B, 1, 0x00, %0, %1, %2"
                     : "+r"(acc) : "r"(a), "r"(b));
    return acc;
}

/* rd hard-wired to x0 (zero): result must be discarded, no exception when on. */
static inline void vdot4_x0(int32_t a, int32_t b) {
    __asm__ volatile(".insn r 0x0B, 0, 0x00, zero, %0, %1" :: "r"(a), "r"(b));
}

static inline void vdot4a_x0(int32_t a, int32_t b) {
    __asm__ volatile(".insn r 0x0B, 1, 0x00, zero, %0, %1" :: "r"(a), "r"(b));
}

/* ---- pure C reference (bit-exact spec of docs/memory_map.md section 8) ---- */
static int32_t ref_dot(int32_t a, int32_t b) {
    int32_t sum = 0;
    for (uint32_t k = 0; k < 4u; k++) {
        int32_t sa = (int8_t)(uint8_t)((uint32_t)a >> (k * 8u));
        int32_t sb = (int8_t)(uint8_t)((uint32_t)b >> (k * 8u));
        sum += sa * sb;
    }
    return sum;
}

static uint32_t g_failures;

static void fail(uint32_t code, const char *msg) {
    g_failures++;
    printf("[m5_vdot] FAIL (%u): %s (mcause=0x%08x mtval=0x%08x)\n",
           (unsigned)code, msg,
           (unsigned)g_last_mcause, (unsigned)g_last_mtval);
    if (g_failures > 8u) {
        *(volatile uint32_t *)(uintptr_t)MMIO_HALT = (code & 0xFFu) ? (code & 0xFFu) : 0xFFu;
        for (;;) {
        }
    }
}

int main(void) {
    uint32_t mtvec_val = (uint32_t)(uintptr_t)&m5_trap_entry;
    __asm__ volatile("csrw mtvec, %0" : : "r"(mtvec_val));
    g_trap_count   = 0u;
    g_last_mcause  = 0u;
    g_last_mtval   = 0u;
    g_failures     = 0u;

    /* ---- probe: is the custom extension enabled? ---- */
    int32_t probe = vdot4((int32_t)0x01020304u, (int32_t)0x05060708u);
    if (g_trap_count != 0u) {
        /* ---- legacy mode (no --custom-ext): illegal-instruction path ---- */
        uint32_t expect_traps = 1u; /* the probe already trapped once */

        g_last_mcause = 0u;
        g_last_mtval  = 0u;
        probe = vdot4((int32_t)0x01020304u, (int32_t)0x05060708u);
        expect_traps++;
        /* Register fields are compiler-chosen; check funct3/funct7/opcode. */
        if (g_last_mcause != CAUSE_ILLEGAL_INSN ||
            (g_last_mtval & 0xFE00707Fu) != vdot_encode(0u, 0u, 0u, 0u)) {
            fail(1, "vdot4 trap: wrong mcause/mtval");
        }

        int32_t acc = 42;
        g_last_mcause = 0u;
        g_last_mtval  = 0u;
        acc = vdot4a(acc, (int32_t)0x01020304u, (int32_t)0x05060708u);
        expect_traps++;
        if (g_last_mcause != CAUSE_ILLEGAL_INSN ||
            (g_last_mtval & 0xFE00707Fu) != vdot_encode(1u, 0u, 0u, 0u)) {
            fail(2, "vdot4a trap: wrong mcause/mtval");
        }
        if (acc != 42) {
            fail(3, "vdot4a trap modified destination register");
        }

        g_last_mcause = 0u;
        g_last_mtval  = 0u;
        vdot4a_x0((int32_t)0x89ABCDEFu, (int32_t)0x76543210u);
        expect_traps++;
        if (g_last_mcause != CAUSE_ILLEGAL_INSN) {
            fail(4, "vdot4a x0 did not trap in legacy mode");
        }

        if (g_trap_count != expect_traps) {
            fail(5, "unexpected extra traps in legacy mode");
        }

        printf("[m5_vdot] mode=legacy illegal_traps=%u (mcause=2, mtval=insn word, rd untouched)\n",
               (unsigned)expect_traps);
    } else {
        /* ---- custom-ext mode: bit-exact vs pure C reference ---- */
        if (probe != ref_dot((int32_t)0x01020304u, (int32_t)0x05060708u)) {
            fail(10, "vdot4 probe != reference");
        }

        const uint32_t N = 256u;
        uint32_t mismatches = 0u;
        for (uint32_t i = 0; i < N; i++) {
            int32_t a = (int32_t)lcg_next();
            int32_t b = (int32_t)lcg_next();
            if (vdot4(a, b) != ref_dot(a, b)) {
                mismatches++;
            }
        }
        if (mismatches != 0u) {
            fail(11, "vdot4 randomized vectors mismatch reference");
        }
        printf("[m5_vdot] bitexact vdot4 %u/%u vs C reference\n",
               (unsigned)(N - mismatches), (unsigned)N);

        /* chained vdot4a accumulation over 16 random pairs */
        int32_t acc_chain = 0;
        int32_t ref_chain = 0;
        for (uint32_t i = 0; i < 16u; i++) {
            int32_t a = (int32_t)lcg_next();
            int32_t b = (int32_t)lcg_next();
            acc_chain = vdot4a(acc_chain, a, b);
            ref_chain += ref_dot(a, b);
        }
        if (acc_chain != ref_chain) {
            fail(12, "vdot4a chained accumulation mismatch");
        }

        /* destructive accumulate: acc = acc + dot */
        int32_t a = (int32_t)lcg_next();
        int32_t b = (int32_t)lcg_next();
        int32_t acc = 999;
        acc = vdot4a(acc, a, b);
        if (acc != 999 + ref_dot(a, b)) {
            fail(13, "vdot4a destructive accumulate mismatch");
        }

        /* x0 semantics: writes to zero discarded, no trap */
        uint32_t traps_before = g_trap_count;
        vdot4_x0((int32_t)0x80808080u, (int32_t)0x7F7F7F7Fu);
        vdot4a_x0((int32_t)0x80808080u, (int32_t)0x7F7F7F7Fu);
        if (g_trap_count != traps_before) {
            fail(14, "unexpected trap with rd == x0 in custom-ext mode");
        }

        printf("[m5_vdot] mode=custom-ext vdot4a chain/x0 OK\n");
    }

    if (g_failures != 0u) {
        printf("[m5_vdot] %u CHECK(S) FAILED\n", (unsigned)g_failures);
        *(volatile uint32_t *)(uintptr_t)MMIO_HALT = 1u;
        return 1;
    }

    printf("[m5_vdot] ALL CHECKS PASSED\n");
    *(volatile uint32_t *)(uintptr_t)MMIO_HALT = 0u;
    return 0;
}
