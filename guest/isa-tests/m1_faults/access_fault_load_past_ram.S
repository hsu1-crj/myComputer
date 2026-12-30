/* Load access fault past mapped RAM/RomFS window (0x8500_0000) -> mcause = 5 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    li   t0, 0x85000000
    lw   t1, 0(t0)
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
