/*
 * putchar_uart.c - M-mode kernel character sink via MMIO UART_TX.
 *
 * Linked into M-mode kernel / bare-metal targets (docs/syscall_abi.md §6.2).
 * User-mode ELF targets link guest/common/putchar_sys.c instead.
 */
#include <stdint.h>

#include "libc.h"
#include "mmio.h"

void __libc_putchar(char c) {
    *(volatile uint32_t *)(uintptr_t)MMIO_UART_TX = (uint32_t)(uint8_t)c;
}
