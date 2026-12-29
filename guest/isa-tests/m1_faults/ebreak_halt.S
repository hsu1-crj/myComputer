/* EBREAK graceful halt in M1 -> exit code 0 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .align 2
    .globl _start
_start:
    ebreak
    /* Should not reach here; exit 1 if ebreak failed to halt. */
    li   t0, MMIO_HALT
    li   t1, 1
    sw   t1, 0(t0)
    j    .
