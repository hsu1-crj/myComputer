/* Misaligned word store (sw at +2) -> mcause = 6 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    la   t0, buf
    li   t1, 0x12345678
    sw   t1, 2(t0)
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .

    .data
    .align 2
buf:
    .word 0
    .word 0
