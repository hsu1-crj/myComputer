/* Store access fault past Kernel RAM (0x8040_0000) -> mcause = 7 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    li   t0, KERNEL_RAM_END
    sw   zero, 0(t0)
    li   t0, MMIO_HALT
    sw   zero, 0(t0)
    j    .
