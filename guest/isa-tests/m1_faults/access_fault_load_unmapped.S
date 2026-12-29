/* Load access fault on unmapped address 0x0000_0000 -> mcause = 5 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    lw   t1, 0(zero)
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
