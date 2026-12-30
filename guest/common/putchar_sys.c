/*
 * putchar_sys.c - U-mode character sink via SYS_WRITE(1, &c, 1).
 *
 * Linked into U-mode application ELFs (docs/syscall_abi.md §6.2).
 * Unbuffered so diagnostic output is never lost if a user app faults right
 * after calling printf().
 */
#include "libc.h"
#include "syscall.h"

void __libc_putchar(char c) {
    (void)sys_write(1, &c, 1u);
}
