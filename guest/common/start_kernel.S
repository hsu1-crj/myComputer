/*
 * start_kernel.S - M-mode kernel entry point (reset PC = 0x8000_0000).
 *
 * 1. sp = __kernel_stack_top (0x8040_0000, top of kernel RAM)
 * 2. zero .bss word by word (__bss_start/__bss_end are 4-byte aligned)
 * 3. call main()
 * 4. write main()'s return value to MMIO HALT (exit code = val & 0xFF)
 * 5. spin forever in case HALT is not honoured
 */
#include "mmio.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .global _start
    .type   _start, @function
_start:
    lla     sp, __kernel_stack_top
    mv      s0, zero                /* clear frame pointer */

    lla     t0, __bss_start
    lla     t1, __bss_end
1:
    bgeu    t0, t1, 2f              /* also handles an empty .bss */
    sw      zero, 0(t0)
    addi    t0, t0, 4
    j       1b
2:
    call    main

    li      t0, MMIO_HALT
    sw      a0, 0(t0)
3:
    j       3b
    .size   _start, . - _start
