/* Misaligned halfword load (lh at odd address) -> mcause = 4 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    la   t0, buf
    lh   t1, 1(t0)
    /* Should not reach here; exit 0 so fault test fails if no trap occurred. */
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .

    .data
    .align 2
buf:
    .word 0x11223344
