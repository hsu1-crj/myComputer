/*
 * libc.h - Minimal freestanding C11 library for MyComputer Guest (M-mode & U-mode).
 *
 * Output layering (docs/syscall_abi.md Section 6.2):
 *   printf / vprintf route every character through __libc_putchar(char c):
 *   - Kernel targets link guest/os/putchar_uart.c (direct MMIO_UART_TX write)
 *   - User targets link guest/common/putchar_sys.c (ecall -> SYS_WRITE)
 */
#ifndef GUEST_COMMON_LIBC_H
#define GUEST_COMMON_LIBC_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

/* Memory & string primitives (guest/common/string.c, -mstrict-align safe) */
void  *memcpy(void *dst, const void *src, size_t n);
void  *memset(void *s, int c, size_t n);
void  *memmove(void *dst, const void *src, size_t n);
int    memcmp(const void *s1, const void *s2, size_t n);
size_t strlen(const char *s);
int    strcmp(const char *s1, const char *s2);

/* Low-level character sink provided by kernel or user runtime */
extern void __libc_putchar(char c);

/* Formatted output (guest/common/printf.c; strictly 32-bit, zero 64-bit div/mod) */
int printf(const char *fmt, ...);
int vprintf(const char *fmt, va_list ap);
int snprintf(char *buf, size_t size, const char *fmt, ...);
int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);

#endif /* GUEST_COMMON_LIBC_H */
