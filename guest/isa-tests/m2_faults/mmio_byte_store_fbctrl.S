/* Byte store to MMIO (sb at MMIO_FB_CTRL; MMIO is lw/sw only) -> mcause = 7 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    li   t0, MMIO_FB_CTRL
    li   t1, 1
    sb   t1, 0(t0)
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
