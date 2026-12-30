/* Illegal instruction (unimplemented CSR 0x302 medeleg read) -> mcause = 2 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    csrr t0, 0x302
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
