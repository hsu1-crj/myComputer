/*
 * m0_user_smoke.c - Minimal freestanding C11 user-mode smoke test (M0).
 *
 * Exercises U-mode code generation (no kernel MMIO access):
 *   - .bss and .data globals in User RAM (0x8040_0000 .. 0x80FF_FFFF)
 *   - RV32M 32-bit multiply/divide/rem and 32x32->64 widening multiply
 *   - Inline-asm ecall wrapper for SYS_WRITE (fd = 1) using syscall_nums.h
 *   - Clean guest inclusion of common/{mmio,syscall_nums,font8x16}.h
 *   - Returns 0 so crt0_user.S terminates via SYS_EXIT(0)
 */
#include <stdint.h>

#include "font8x16.h"
#include "mmio.h"
#include "syscall_nums.h"

/* Globals placed in .bss and .data within User RAM. */
static volatile uint32_t g_user_bss;
static volatile uint32_t g_user_data = 0xCAFEBABEu;

/* Volatile operands prevent -O2 constant-folding of RV32M instructions. */
static volatile int32_t  g_s_lhs = -654321;
static volatile int32_t  g_s_rhs = 321;
static volatile uint32_t g_u_lhs = 0x00ABCDEFu;
static volatile uint32_t g_u_rhs = 113u;

static inline int32_t sys_write(int32_t fd, const void *buf, uint32_t len) {
    register int32_t   a0 __asm__("a0") = fd;
    register uintptr_t a1 __asm__("a1") = (uintptr_t)buf;
    register uint32_t  a2 __asm__("a2") = len;
    register uint32_t  a7 __asm__("a7") = SYS_WRITE;
    __asm__ volatile("ecall"
                     : "+r"(a0)
                     : "r"(a1), "r"(a2), "r"(a7)
                     : "memory");
    return a0;
}

__attribute__((noinline))
static int32_t rv32m_mul32(int32_t a, int32_t b) {
    return a * b;
}

__attribute__((noinline))
static int32_t rv32m_sdiv32(int32_t a, int32_t b) {
    return a / b;
}

__attribute__((noinline))
static int32_t rv32m_srem32(int32_t a, int32_t b) {
    return a % b;
}

__attribute__((noinline))
static uint32_t rv32m_udiv32(uint32_t a, uint32_t b) {
    return a / b;
}

/* 32x32->64 signed widening multiply (must emit mul + mulh, no helper call). */
__attribute__((noinline))
static int64_t rv32m_widen_mul(int32_t a, int32_t b) {
    return (int64_t)a * (int64_t)b;
}

int main(void) {
    /* 1. Verify .bss zeroing, .data init, and User RAM address bounds. */
    if (g_user_bss != 0u) {
        return 1;
    }
    if (g_user_data != 0xCAFEBABEu) {
        return 2;
    }
    uintptr_t data_addr = (uintptr_t)&g_user_data;
    if (data_addr < USER_RAM_BASE || data_addr >= USER_RAM_END) {
        return 3;
    }
    g_user_bss = g_user_data ^ 0x5A5A5A5Au;

    /* 2. Verify RV32M arithmetic and 32x32->64 widening multiply. */
    int32_t  sa = g_s_lhs;
    int32_t  sb = g_s_rhs;
    uint32_t ua = g_u_lhs;
    uint32_t ub = g_u_rhs;

    int32_t  prod32 = rv32m_mul32(sa, sb);
    int32_t  squot  = rv32m_sdiv32(sa, sb);
    int32_t  srem   = rv32m_srem32(sa, sb);
    uint32_t uquot  = rv32m_udiv32(ua, ub);
    int64_t  prod64 = rv32m_widen_mul(sa, 1000000);

    if (prod32 != (-654321 * 321)) {
        return 4;
    }
    if ((squot * sb + srem) != sa) {
        return 5;
    }
    if (uquot != (0x00ABCDEFu / 113u)) {
        return 6;
    }
    if (prod64 != -654321000000LL) {
        return 7;
    }

    /* 3. Touch font8x16.h to ensure clean guest compilation. */
    uint8_t glyph_row = font8x16['A' - FONT8X16_FIRST][2];
    if (glyph_row == 0u) {
        return 8;
    }

    /* 4. Emit short message via SYS_WRITE(1, ...) ecall. */
    static const char msg[] = "M0 user smoke OK\n";
    int32_t wr = sys_write(1, msg, (uint32_t)(sizeof(msg) - 1u));
    if (wr < 0) {
        return 9;
    }

    return 0;
}
