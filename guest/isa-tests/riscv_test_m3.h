/*
 * riscv_test_m3.h - Streamlined M3 bare-metal `p` environment for rv32mi-p-*.
 *
 * Pre-included via `-include guest/isa-tests/riscv_test_m3.h` when compiling
 * upstream `third_party/riscv-tests/isa/rv32mi/*.S` so that their
 * `#include "riscv_test.h"` resolves cleanly without modifying upstream files
 * or M1's zero-CSR `guest/isa-tests/riscv_test.h`.
 *
 * Design (docs/PROJECT_PLAN.md §5 M3 & docs/memory_map.md §7):
 * - Preserves direct `mtvec` installation (`mtvec_handler` if defined by the
 *   test, otherwise `_m3_default_trap`), `mret` privilege transitions, and
 *   `TESTNUM` (`gp`) pass/fail reporting via `MMIO_HALT` (`0x1000_0004`).
 * - Installs `mtvec_handler` directly into `mtvec` at `_start` so trap entry
 *   clobbers zero GPRs (`t0`/`t1`/`t2`/`a5` remain intact for `ma_addr`,
 *   `ma_fetch`, `scall`, and `*-misaligned` handlers).
 * - Omits S-mode / virtual-memory / PMP startup CSR writes (`medeleg`,
 *   `mideleg`, `satp`, `pmp*`) that would trap on our M+U-only RV32IM+Zicsr CPU.
 */
#ifndef MYCOMPUTER_RISCV_TEST_M3_H
#define MYCOMPUTER_RISCV_TEST_M3_H

/* Suppress guest/isa-tests/riscv_test.h when upstream .S includes it. */
#define MYCOMPUTER_RISCV_TEST_H

#include "mmio.h"

#define TESTNUM gp

#define RVTEST_RV32U
#define RVTEST_RV64U
#define RVTEST_RV32M
#define RVTEST_RV64M
#define RVTEST_RV32S
#define RVTEST_RV64S

/* Privilege modes */
#define PRV_U 0
#define PRV_S 1
#define PRV_M 3

/* mstatus / sstatus bit masks */
#define MSTATUS_SIE         0x00000002
#define MSTATUS_MIE         0x00000008
#define MSTATUS_SPIE        0x00000020
#define MSTATUS_MPIE        0x00000080
#define MSTATUS_SPP         0x00000100
#define MSTATUS_MPP         0x00001800
#define MSTATUS_FS          0x00006000
#define MSTATUS_MPRV        0x00020000
#define MSTATUS_SUM         0x00040000
#define MSTATUS_MXR         0x00080000
#define MSTATUS_TVM         0x00100000
#define MSTATUS_TW          0x00200000
#define MSTATUS_TSR         0x00400000

#define SSTATUS_SIE         0x00000002
#define SSTATUS_SPIE        0x00000020
#define SSTATUS_SPP         0x00000100
#define SSTATUS_FS          0x00006000
#define SSTATUS_SUM         0x00040000
#define SSTATUS_MXR         0x00080000

/* mip / mie interrupt bit masks */
#define MIP_SSIP            (1 << 1)
#define MIP_MSIP            (1 << 3)
#define MIP_STIP            (1 << 5)
#define MIP_MTIP            (1 << 7)
#define MIP_SEIP            (1 << 9)
#define MIP_MEIP            (1 << 11)

/* Synchronous exception mcause codes */
#define CAUSE_MISALIGNED_FETCH      0x0
#define CAUSE_FETCH_ACCESS          0x1
#define CAUSE_ILLEGAL_INSTRUCTION   0x2
#define CAUSE_BREAKPOINT            0x3
#define CAUSE_MISALIGNED_LOAD       0x4
#define CAUSE_LOAD_ACCESS           0x5
#define CAUSE_MISALIGNED_STORE      0x6
#define CAUSE_STORE_ACCESS          0x7
#define CAUSE_USER_ECALL            0x8
#define CAUSE_SUPERVISOR_ECALL      0x9
#define CAUSE_MACHINE_ECALL         0xb

#define RVTEST_CODE_BEGIN                                               \
        .section .text.init, "ax", @progbits;                           \
        .option norelax;                                                \
        .align 2;                                                       \
        .weak mtvec_handler;                                            \
        .globl _start;                                                  \
_start:                                                                 \
        la   t0, mtvec_handler;                                         \
        beqz t0, 991f;                                                  \
        csrw mtvec, t0;                                                 \
        j    992f;                                                      \
991:    la   t0, _m3_default_trap;                                      \
        csrw mtvec, t0;                                                 \
992:    li   t0, 0;                                                     \
        li   TESTNUM, 0;

#define RVTEST_PASS                                                     \
        li   t0, MMIO_HALT;                                             \
        sw   zero, 0(t0);                                               \
        j    .

#define RVTEST_FAIL                                                     \
        andi t1, TESTNUM, 0xFF;                                         \
        bne  t1, zero, 998f;                                            \
        li   t1, 0xFF;                                                  \
998:    li   t0, MMIO_HALT;                                             \
        sw   t1, 0(t0);                                                 \
        j    .

#define RVTEST_CODE_END                                                 \
        .align 2;                                                       \
_m3_default_trap:                                                       \
        RVTEST_FAIL

#define RVTEST_DATA_BEGIN                                               \
        .data;                                                          \
        .align 4

#define RVTEST_DATA_END

#endif /* MYCOMPUTER_RISCV_TEST_M3_H */
