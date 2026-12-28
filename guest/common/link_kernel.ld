/*
 * link_kernel.ld - MyComputer M-mode kernel image layout.
 *
 * Kernel RAM: 0x8000_0000 .. 0x803F_FFFF (4 MB, M-mode R/W/X only).
 * Reset PC is 0x8000_0000, so _start (.text.init) must be placed first.
 * The kernel stack grows down from the top of kernel RAM (0x8040_0000).
 *
 * Small-data sections (.sdata/.sbss/.srodata) are folded into the normal
 * sections; with -mno-relax no gp-relative addressing is ever generated,
 * and __global_pointer$ is intentionally NOT defined.
 */
OUTPUT_ARCH(riscv)
ENTRY(_start)

MEMORY
{
    RAM (rwx) : ORIGIN = 0x80000000, LENGTH = 4M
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

    __kernel_stack_top = ORIGIN(RAM) + LENGTH(RAM);   /* 0x80400000 */

    /DISCARD/ :
    {
        *(.comment)
        *(.note .note.*)
        *(.eh_frame .eh_frame.*)
        *(.eh_frame_hdr)
        *(.riscv.attributes)
    }
}
