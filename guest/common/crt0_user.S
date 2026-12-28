/*
 * crt0_user.S - U-mode application entry point (ELF entry = 0x8040_0000).
 *
 * 1. sp = __user_stack_top (0x8100_0000, top of user RAM); s0 = 0
 * 2. zero .bss word by word (belt-and-braces with the kernel ELF loader)
 * 3. call main()
 * 4. a0 already holds main()'s return value: a7 = SYS_EXIT, ecall
 * 5. SYS_EXIT never returns; spin forever just in case
 */
#include "syscall_nums.h"

    .section .text.init, "ax", @progbits
    .option norelax
    .global _start
    .type   _start, @function
_start:
    lla     sp, __user_stack_top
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

    li      a7, SYS_EXIT            /* a0 = exit code from main() */
    ecall
3:
    j       3b
    .size   _start, . - _start
