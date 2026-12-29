/* Illegal instruction (unimplemented CSR read in M1) -> mcause = 2 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    csrr t0, mstatus
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
