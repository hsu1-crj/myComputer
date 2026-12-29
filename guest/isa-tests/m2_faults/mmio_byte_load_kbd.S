/* Byte load from MMIO (lbu at MMIO_KBD_EVENT; MMIO is lw/sw only) -> mcause = 5 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    li   t0, MMIO_KBD_EVENT
    lbu  t1, 0(t0)
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
