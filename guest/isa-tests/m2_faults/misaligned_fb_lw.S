/* Misaligned word load inside the framebuffer (lw at FB_BASE+2) -> mcause = 4 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    li   t0, FB_BASE
    lw   t1, 2(t0)
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
