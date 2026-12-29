/*
 * riscv_test.h - Custom zero-CSR M1 test environment for official riscv-tests.
 *
 * Linked at 0x8000_0000 via guest/common/link_kernel.ld.
 * - No CSR instructions or trap setup (M1 RV32IM has no Zicsr/trap yet).
 * - RVTEST_PASS writes 0 to MMIO_HALT (0x1000_0004) and spins.
 * - RVTEST_FAIL writes TESTNUM (gp, x3) to MMIO_HALT (forcing 0xFF if low 8
 *   bits are 0 so failure always produces a non-zero exit code) and spins.
 */
#ifndef MYCOMPUTER_RISCV_TEST_H
#define MYCOMPUTER_RISCV_TEST_H

#include "mmio.h"

#define TESTNUM gp

#define RVTEST_RV32U
#define RVTEST_RV64U

#define RVTEST_CODE_BEGIN                                               \
        .section .text.init, "ax", @progbits;                           \
        .option norelax;                                                \
        .align 2;                                                       \
        .globl _start;                                                  \
_start:

#define RVTEST_CODE_END

#define RVTEST_PASS                                                     \
        li   t0, MMIO_HALT;                                             \
        sw   zero, 0(t0);                                               \
        j    .

#define RVTEST_FAIL                                                     \
        andi t1, TESTNUM, 0xFF;                                         \
        bne  t1, zero, 99f;                                             \
        li   t1, 0xFF;                                                  \
99:     li   t0, MMIO_HALT;                                             \
        sw   t1, 0(t0);                                                 \
        j    .

#define RVTEST_DATA_BEGIN                                               \
        .data;                                                          \
        .align 2

#define RVTEST_DATA_END

#endif /* MYCOMPUTER_RISCV_TEST_H */
