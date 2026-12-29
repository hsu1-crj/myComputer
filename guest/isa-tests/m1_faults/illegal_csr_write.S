/* Illegal instruction (unimplemented CSR write in M1) -> mcause = 2 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    csrw mstatus, zero
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
