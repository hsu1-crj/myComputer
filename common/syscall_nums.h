/*
 * syscall_nums.h - system call numbers, error codes and shared structs.
 *
 * Single source of truth: docs/syscall_abi.md. Safe to include from both C11
 * and RISC-V assembly (.S). Convention: a7 = number, a0..a5 = args,
 * a0 = result (negative = -errno).
 */
#ifndef COMMON_SYSCALL_NUMS_H
#define COMMON_SYSCALL_NUMS_H

#define SYS_WRITE       1 /* (int fd, const void *buf, uint32_t len)          */
#define SYS_EXIT        2 /* (int code)                                       */
#define SYS_FB_FLUSH    3 /* (void)                                           */
#define SYS_READ_KEY    4 /* (void) -> KBD_EVENT value                        */
#define SYS_READ_MOUSE  5 /* (uint32_t *out_xy, uint32_t *out_btn)            */
#define SYS_GET_TIME    6 /* (uint64_t *out_us)                               */
#define SYS_GET_PERF    7 /* (perf_counters_t *out)                           */
#define SYS_RES_FIND    8 /* (const char *name, uint32_t *addr, uint32_t *sz) */

/* Error codes (returned as -errno in a0). */
#define SYS_OK          0
#define ENOSYS          1
#define EINVAL          2
#define EFAULT          3
#define ENOENT          4

#ifndef __ASSEMBLER__
#include <stdint.h>

typedef struct {
    uint64_t instret; /* retired instructions (minstret/minstreth) */
    uint64_t cycle;   /* estimated cycles (mcycle/mcycleh)         */
    uint64_t loads;   /* retired loads (mloads/mloadsh, M5)        */
    uint64_t stores;  /* retired stores (mstores/mstoresh, M5)     */
} perf_counters_t;

_Static_assert(sizeof(perf_counters_t) == 32, "perf_counters_t must be 32 bytes");
#endif /* __ASSEMBLER__ */

#endif /* COMMON_SYSCALL_NUMS_H */
