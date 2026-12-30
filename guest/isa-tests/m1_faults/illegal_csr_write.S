/* Illegal instruction (write to read-only CSR mhartid 0xF14) -> mcause = 2 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    csrw mhartid, zero
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
