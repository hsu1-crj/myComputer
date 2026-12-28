/*
 * m0_kernel_smoke.c - Minimal freestanding C11 kernel smoke test (M0).
 *
 * Verifies the M0 toolchain red lines for RV32IM + Zicsr:
 *   - .bss and .data globals accessed without gp-relative addressing
 *   - RV32M mul / div / divu / rem / remu and 32x32->64 widening mul+mulh
 *     with NO software libgcc/compiler-rt calls (__mulsi3/__divsi3/__divdi3)
 *   - Zicsr instruction (csrr mhartid)
 *   - Clean guest inclusion of common/{mmio,elf32,romfs,font8x16}.h
 *   - No implicit memcpy/memset calls
 */
#include <stdint.h>

#include "elf32.h"
#include "font8x16.h"
#include "mmio.h"
#include "romfs.h"

/* Globals placed in .bss and .data to verify section layout and -mno-relax. */
static volatile uint32_t g_bss_zero;
static volatile uint32_t g_data_seed = 0x12345678u;

/* Volatile operands prevent -O2 constant-folding of RV32M instructions. */
static volatile int32_t  g_s_lhs = -123456;
static volatile int32_t  g_s_rhs = 789;
static volatile uint32_t g_u_lhs = 0x01020304u;
static volatile uint32_t g_u_rhs = 97u;

static inline void uart_putc(char c) {
    *(volatile uint32_t *)(uintptr_t)MMIO_UART_TX = (uint32_t)(uint8_t)c;
}

static void uart_puts(const char *s) {
    while (*s != '\0') {
        uart_putc(*s++);
    }
}

static inline uint32_t read_mhartid(void) {
    uint32_t hartid;
    __asm__ volatile("csrr %0, mhartid" : "=r"(hartid));
    return hartid;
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

__attribute__((noinline))
static uint32_t rv32m_urem32(uint32_t a, uint32_t b) {
    return a % b;
}

/* 32x32->64 signed widening multiply (must emit mul + mulh, no helper call). */
__attribute__((noinline))
static int64_t rv32m_widen_mul(int32_t a, int32_t b) {
    return (int64_t)a * (int64_t)b;
}

int main(void) {
    /* 1. Verify .bss zeroing and .data initialization. */
    if (g_bss_zero != 0u) {
        return 1;
    }
    if (g_data_seed != 0x12345678u) {
        return 2;
    }
    g_bss_zero = g_data_seed ^ 0xA5A5A5A5u;
    if (g_bss_zero != (0x12345678u ^ 0xA5A5A5A5u)) {
        return 3;
    }

    /* 2. Verify RV32M 32-bit mul/div/rem and 32x32->64 widening multiply. */
    int32_t sa = g_s_lhs;
    int32_t sb = g_s_rhs;
    uint32_t ua = g_u_lhs;
    uint32_t ub = g_u_rhs;

    int32_t prod32 = rv32m_mul32(sa, sb);
    int32_t squot  = rv32m_sdiv32(sa, sb);
    int32_t srem   = rv32m_srem32(sa, sb);
    uint32_t uquot = rv32m_udiv32(ua, ub);
    uint32_t urem  = rv32m_urem32(ua, ub);
    int64_t prod64 = rv32m_widen_mul(sa, 1000000);

    if (prod32 != (-123456 * 789)) {
        return 4;
    }
    if ((squot * sb + srem) != sa) {
        return 5;
    }
    if ((uquot * ub + urem) != ua) {
        return 6;
    }
    if (prod64 != -123456000000LL) {
        return 7;
    }

    /* 3. Exercise Zicsr (mhartid is fixed to 0 on MyComputer). */
    if (read_mhartid() != 0u) {
        return 8;
    }

    /* 4. Touch shared headers (elf32.h, romfs.h, font8x16.h). */
    uint8_t glyph_row = font8x16['A' - FONT8X16_FIRST][2];
    if (glyph_row == 0u ||
        sizeof(Elf32_Ehdr) != 52u ||
        sizeof(romfs_header_t) != 16u) {
        return 9;
    }

    /* 5. Emit short ASCII banner over MMIO UART_TX. */
    uart_puts("M0 kernel smoke OK\n");
    return 0;
}
