/*
 * mmio.h - MyComputer physical memory map, MMIO registers, keycodes.
 *
 * Single source of truth: docs/memory_map.md. Safe to include from both C11
 * and RISC-V assembly (.S): unsigned suffixes are omitted under __ASSEMBLER__.
 */
#ifndef COMMON_MMIO_H
#define COMMON_MMIO_H

#ifdef __ASSEMBLER__
#define MMIO_U(x) x
#else
#define MMIO_U(x) x##u
#endif

/* ---- CLINT (M-mode only, 64 KB) ---- */
#define CLINT_BASE          MMIO_U(0x02000000)
#define CLINT_SIZE          MMIO_U(0x00010000)
#define CLINT_MTIMECMP_LO   MMIO_U(0x02004000)
#define CLINT_MTIMECMP_HI   MMIO_U(0x02004004)
#define CLINT_MTIME_LO      MMIO_U(0x0200BFF8)
#define CLINT_MTIME_HI      MMIO_U(0x0200BFFC)

/* ---- MMIO peripherals (M-mode only, 4-byte aligned lw/sw) ---- */
#define MMIO_BASE           MMIO_U(0x10000000)
#define MMIO_END            MMIO_U(0x1FFFFFFF)
#define MMIO_UART_TX        MMIO_U(0x10000000) /* W : low 8 bits -> host stdout */
#define MMIO_HALT           MMIO_U(0x10000004) /* W : exit code = val & 0xFF    */
#define MMIO_HOST_TIME_LO   MMIO_U(0x10000008) /* R : host microseconds, low    */
#define MMIO_HOST_TIME_HI   MMIO_U(0x1000000C) /* R : host microseconds, high   */
#define MMIO_KBD_EVENT      MMIO_U(0x10000010) /* R : FIFO pop, 0 = empty       */
#define MMIO_MOUSE_XY       MMIO_U(0x10000014) /* R : [15:0]=x, [31:16]=y       */
#define MMIO_MOUSE_BTN      MMIO_U(0x10000018) /* R : bit0 L, bit1 R, bit2 M    */
#define MMIO_FB_CTRL        MMIO_U(0x10000020) /* W : 1 = present framebuffer   */
#define MMIO_FB_INFO        MMIO_U(0x10000024) /* R : [15:0]=960, [31:16]=540   */

/* ---- Framebuffer (M/U R/W). Pixel bytes in memory: R,G,B,A (0xAABBGGRR) ---- */
#define FB_BASE             MMIO_U(0x20000000)
#define FB_SIZE             MMIO_U(0x00400000)
#define FB_WIDTH            960
#define FB_HEIGHT           540

/* ---- Kernel RAM (M-mode only) ---- */
#define KERNEL_RAM_BASE     MMIO_U(0x80000000)
#define KERNEL_RAM_SIZE     MMIO_U(0x00400000)
#define KERNEL_RAM_END      MMIO_U(0x80400000)
#define KERNEL_STACK_TOP    MMIO_U(0x80400000)

/* ---- User RAM (M/U R/W/X) ---- */
#define USER_RAM_BASE       MMIO_U(0x80400000)
#define USER_RAM_SIZE       MMIO_U(0x00C00000)
#define USER_RAM_END        MMIO_U(0x81000000)
#define USER_STACK_TOP      MMIO_U(0x81000000)

/* ---- RomFS read-only resource window (M/U read-only) ---- */
#define ROMFS_BASE          MMIO_U(0x81000000)
#define ROMFS_MAX_SIZE      MMIO_U(0x04000000)

/* ---- KBD_EVENT encoding: 0 = empty; bit31 = down(1)/up(0); [15:0] = keycode (>=1) ---- */
#define KEY_DOWN_MASK       MMIO_U(0x80000000)
#define KEY_CODE_MASK       MMIO_U(0x0000FFFF)
#define KEY_NONE            0
#define KEY_BACKSPACE       0x08
#define KEY_TAB             0x09
#define KEY_ENTER           0x0D
#define KEY_ESC             0x1B
#define KEY_SPACE           0x20 /* printable ASCII 0x20..0x7E use their ASCII value */
#define KEY_UP              0x100
#define KEY_DOWN            0x101
#define KEY_LEFT            0x102
#define KEY_RIGHT           0x103
#define KEY_PAGEUP          0x104
#define KEY_PAGEDOWN        0x105
#define KEY_HOME            0x106
#define KEY_END             0x107

/* ---- MOUSE_BTN bit masks ---- */
#define MOUSE_BTN_LEFT      0x1
#define MOUSE_BTN_RIGHT     0x2
#define MOUSE_BTN_MIDDLE    0x4

#endif /* COMMON_MMIO_H */
