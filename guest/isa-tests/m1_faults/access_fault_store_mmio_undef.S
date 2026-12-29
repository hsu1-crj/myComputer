/* Store access fault on undefined MMIO offset (0x1000_00FC) -> mcause = 7 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    li   t0, 0x100000FC
    sw   zero, 0(t0)
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
