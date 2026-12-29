/* Misaligned word load (lw at +2) -> mcause = 4 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    la   t0, buf
    lw   t1, 2(t0)
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .

    .data
    .align 2
buf:
    .word 0x11223344
    .word 0x55667788
