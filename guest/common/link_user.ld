/*
 * link_user.ld - MyComputer U-mode application image layout.
 *
 * User RAM: 0x8040_0000 .. 0x80FF_FFFF (12 MB, M/U R/W/X).
 * The ELF entry (_start from crt0_user.S, in .text.init) sits at exactly
 * 0x8040_0000. The user stack grows down from 0x8100_0000.
 *
 * Small-data sections are folded into the normal sections; with -mno-relax
 * no gp-relative addressing is generated and __global_pointer$ is NOT
 * defined (a user app must never depend on the kernel's gp).
 */
OUTPUT_ARCH(riscv)
ENTRY(_start)

MEMORY
{
    RAM (rwx) : ORIGIN = 0x80400000, LENGTH = 12M
}

SECTIONS
{
    .text : ALIGN(4)
    {
        KEEP(*(.text.init))
        *(.text .text.*)
    } > RAM

    .rodata : ALIGN(4)
    {
        *(.rodata .rodata.*)
        *(.srodata .srodata.*)
        . = ALIGN(4);
    } > RAM

    .data : ALIGN(4)
    {
        *(.data .data.*)
        *(.sdata .sdata.*)
        . = ALIGN(4);
    } > RAM

    .bss (NOLOAD) : ALIGN(4)
    {
        __bss_start = .;
        *(.sbss .sbss.*)
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > RAM

    __user_stack_top = ORIGIN(RAM) + LENGTH(RAM);     /* 0x81000000 */

    /DISCARD/ :
    {
        *(.comment)
        *(.note .note.*)
        *(.eh_frame .eh_frame.*)
        *(.eh_frame_hdr)
        *(.riscv.attributes)
    }
}
