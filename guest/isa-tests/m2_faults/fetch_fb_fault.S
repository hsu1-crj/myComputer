/* Instruction fetch from the framebuffer (FB_BASE is R/W, never X) -> mcause = 1 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    li   t0, FB_BASE
    jalr zero, t0, 0
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
