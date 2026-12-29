/* Illegal instruction (bad opcode 0xFFFFFFFF) -> mcause = 2 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    .word 0xFFFFFFFF
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
