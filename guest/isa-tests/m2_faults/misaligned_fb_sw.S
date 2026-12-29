/* Misaligned word store inside the framebuffer (sw at FB_BASE+2) -> mcause = 6 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    li   t0, FB_BASE
    li   t1, 0x12345678
    sw   t1, 2(t0)
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
