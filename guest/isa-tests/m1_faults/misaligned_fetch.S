/* Misaligned instruction fetch (jalr to +2) -> mcause = 0 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    la   t0, target
    addi t0, t0, 2
    jalr zero, t0, 0
    .align 2
target:
    nop
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
