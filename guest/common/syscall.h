/*
 * syscall.h - U-mode system call wrappers (RV32IM + Zicsr, RISC-V Linux ABI).
 *
 * Single source of truth: docs/syscall_abi.md & common/syscall_nums.h.
 * Convention: a7 = syscall number, a0..a5 = args, a0 = return value (<0 = -errno).
 */
#ifndef GUEST_COMMON_SYSCALL_H
#define GUEST_COMMON_SYSCALL_H

#include <stdint.h>

#include "syscall_nums.h"

static inline int32_t __sys_ecall0(uint32_t num) {
    register uint32_t a7 __asm__("a7") = num;
    register int32_t  a0 __asm__("a0");
    __asm__ volatile("ecall"
                     : "=r"(a0)
                     : "r"(a7)
                     : "memory");
    return a0;
}

static inline int32_t __sys_ecall1(uint32_t num, uint32_t arg0) {
    register uint32_t a7 __asm__("a7") = num;
    register uint32_t a0 __asm__("a0") = arg0;
    __asm__ volatile("ecall"
                     : "+r"(a0)
                     : "r"(a7)
                     : "memory");
    return (int32_t)a0;
}

static inline int32_t __sys_ecall2(uint32_t num, uint32_t arg0, uint32_t arg1) {
    register uint32_t a7 __asm__("a7") = num;
    register uint32_t a0 __asm__("a0") = arg0;
    register uint32_t a1 __asm__("a1") = arg1;
    __asm__ volatile("ecall"
                     : "+r"(a0)
                     : "r"(a1), "r"(a7)
                     : "memory");
    return (int32_t)a0;
}

static inline int32_t __sys_ecall3(uint32_t num, uint32_t arg0, uint32_t arg1, uint32_t arg2) {
    register uint32_t a7 __asm__("a7") = num;
    register uint32_t a0 __asm__("a0") = arg0;
    register uint32_t a1 __asm__("a1") = arg1;
    register uint32_t a2 __asm__("a2") = arg2;
    __asm__ volatile("ecall"
                     : "+r"(a0)
                     : "r"(a1), "r"(a2), "r"(a7)
                     : "memory");
    return (int32_t)a0;
}

static inline int32_t sys_write(int fd, const void *buf, uint32_t len) {
    return __sys_ecall3(SYS_WRITE, (uint32_t)fd, (uint32_t)(uintptr_t)buf, len);
}

static inline __attribute__((noreturn)) void sys_exit(int code) {
    register uint32_t a7 __asm__("a7") = SYS_EXIT;
    register uint32_t a0 __asm__("a0") = (uint32_t)code;
    __asm__ volatile("ecall"
                     :
                     : "r"(a0), "r"(a7)
                     : "memory");
    for (;;) {
    }
}

static inline int32_t sys_fb_flush(void) {
    return __sys_ecall0(SYS_FB_FLUSH);
}

static inline uint32_t sys_read_key(void) {
    return (uint32_t)__sys_ecall0(SYS_READ_KEY);
}

static inline int32_t sys_read_mouse(uint32_t *out_xy, uint32_t *out_btn) {
    return __sys_ecall2(SYS_READ_MOUSE,
                        (uint32_t)(uintptr_t)out_xy,
                        (uint32_t)(uintptr_t)out_btn);
}

static inline int32_t sys_get_time(uint64_t *out_us) {
    return __sys_ecall1(SYS_GET_TIME, (uint32_t)(uintptr_t)out_us);
}

static inline int32_t sys_get_perf(perf_counters_t *out) {
    return __sys_ecall1(SYS_GET_PERF, (uint32_t)(uintptr_t)out);
}

static inline int32_t sys_res_find(const char *name, uint32_t *out_addr, uint32_t *out_size) {
    return __sys_ecall3(SYS_RES_FIND,
                        (uint32_t)(uintptr_t)name,
                        (uint32_t)(uintptr_t)out_addr,
                        (uint32_t)(uintptr_t)out_size);
}

#endif /* GUEST_COMMON_SYSCALL_H */
