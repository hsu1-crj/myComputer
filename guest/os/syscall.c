/*
 * syscall.c - M3 system call dispatcher with strict user pointer validation.
 *
 * Implements docs/syscall_abi.md §2 & §3. Every user pointer is validated
 * against wraparound, alignment, and privilege boundaries before dereferencing.
 */
#include "kernel.h"

int32_t check_user_rw(uint32_t addr, uint32_t len, uint32_t align) {
    if (align > 1u && (addr & (align - 1u)) != 0u) {
        return -EFAULT;
    }
    if (addr < USER_RAM_BASE || addr >= USER_RAM_END) {
        return -EFAULT;
    }
    if (len > USER_RAM_END - addr) {
        return -EFAULT;
    }
    return SYS_OK;
}

int32_t check_user_ro(uint32_t addr, uint32_t len) {
    if (addr >= USER_RAM_BASE && addr < USER_RAM_END) {
        if (len <= USER_RAM_END - addr) {
            return SYS_OK;
        }
        return -EFAULT;
    }
    uint32_t rsize = romfs_valid_size();
    if (rsize > 0u) {
        uint32_t romfs_end = ROMFS_BASE + rsize;
        if (addr >= ROMFS_BASE && addr < romfs_end) {
            if (len <= romfs_end - addr) {
                return SYS_OK;
            }
            return -EFAULT;
        }
    }
    return -EFAULT;
}

int32_t check_user_cstr(uint32_t addr, uint32_t max_len) {
    for (uint32_t i = 0u; i <= max_len; i++) {
        if (check_user_ro(addr, i + 1u) != SYS_OK) {
            return -EFAULT;
        }
        char c = *(const volatile char *)(uintptr_t)(addr + i);
        if (c == '\0') {
            return (i == 0u) ? -EINVAL : SYS_OK;
        }
    }
    return -EINVAL;
}

static void read_host_time_u64(uint32_t *out_lo, uint32_t *out_hi) {
    volatile uint32_t *lo = (volatile uint32_t *)(uintptr_t)MMIO_HOST_TIME_LO;
    volatile uint32_t *hi = (volatile uint32_t *)(uintptr_t)MMIO_HOST_TIME_HI;
    uint32_t h1, l, h2;
    do {
        h1 = *hi;
        l = *lo;
        h2 = *hi;
    } while (h1 != h2);
    *out_lo = l;
    *out_hi = h1;
}

static void read_minstret_u64(uint32_t *out_lo, uint32_t *out_hi) {
    uint32_t h1, l, h2;
    do {
        h1 = csr_read_minstreth();
        l = csr_read_minstret();
        h2 = csr_read_minstreth();
    } while (h1 != h2);
    *out_lo = l;
    *out_hi = h1;
}

static void read_mcount_u64(uint32_t lo_csr, uint32_t hi_csr,
                            uint32_t *out_lo, uint32_t *out_hi) {
    uint32_t h1, l, h2;
    do {
        h1 = csr_read_u32(hi_csr);
        l = csr_read_u32(lo_csr);
        h2 = csr_read_u32(hi_csr);
    } while (h1 != h2);
    *out_lo = l;
    *out_hi = h1;
}

static void read_mcycle_u64(uint32_t *out_lo, uint32_t *out_hi) {
    uint32_t h1, l, h2;
    do {
        h1 = csr_read_mcycleh();
        l = csr_read_mcycle();
        h2 = csr_read_mcycleh();
    } while (h1 != h2);
    *out_lo = l;
    *out_hi = h1;
}

int32_t syscall_dispatch(TrapFrame *tf) {
    switch (tf->a7) {
    case SYS_WRITE: {
        int32_t  fd = (int32_t)tf->a0;
        uint32_t buf = tf->a1;
        uint32_t len = tf->a2;
        if (fd != 1 && fd != 2) {
            return -EINVAL;
        }
        int32_t rc = check_user_ro(buf, len);
        if (rc != SYS_OK) {
            return rc;
        }
        const uint8_t *p = (const uint8_t *)(uintptr_t)buf;
        volatile uint32_t *uart = (volatile uint32_t *)(uintptr_t)MMIO_UART_TX;
        for (uint32_t i = 0u; i < len; i++) {
            *uart = (uint32_t)p[i];
        }
        return (int32_t)len;
    }

    case SYS_FB_FLUSH:
        *(volatile uint32_t *)(uintptr_t)MMIO_FB_CTRL = 1u;
        return SYS_OK;

    case SYS_READ_KEY:
        return (int32_t)(*(volatile uint32_t *)(uintptr_t)MMIO_KBD_EVENT);

    case SYS_READ_MOUSE: {
        uint32_t out_xy = tf->a0;
        uint32_t out_btn = tf->a1;
        if (out_xy != 0u && check_user_rw(out_xy, 4u, 4u) != SYS_OK) {
            return -EFAULT;
        }
        if (out_btn != 0u && check_user_rw(out_btn, 4u, 4u) != SYS_OK) {
            return -EFAULT;
        }
        uint32_t xy = *(volatile uint32_t *)(uintptr_t)MMIO_MOUSE_XY;
        uint32_t btn = *(volatile uint32_t *)(uintptr_t)MMIO_MOUSE_BTN;
        if (out_xy != 0u) {
            *(uint32_t *)(uintptr_t)out_xy = xy;
        }
        if (out_btn != 0u) {
            *(uint32_t *)(uintptr_t)out_btn = btn;
        }
        return SYS_OK;
    }

    case SYS_GET_TIME: {
        uint32_t out_us = tf->a0;
        if (check_user_rw(out_us, 8u, 4u) != SYS_OK) {
            return -EFAULT;
        }
        uint32_t lo, hi;
        read_host_time_u64(&lo, &hi);
        uint32_t *dst = (uint32_t *)(uintptr_t)out_us;
        dst[0] = lo;
        dst[1] = hi;
        return SYS_OK;
    }

    case SYS_GET_PERF: {
        uint32_t out = tf->a0;
        if (check_user_rw(out, 32u, 4u) != SYS_OK) {
            return -EFAULT;
        }
        uint32_t inst_lo, inst_hi, cyc_lo, cyc_hi;
        uint32_t ld_lo, ld_hi, st_lo, st_hi;
        read_minstret_u64(&inst_lo, &inst_hi);
        read_mcycle_u64(&cyc_lo, &cyc_hi);
        read_mcount_u64(CSR_MLOADS, CSR_MLOADSH, &ld_lo, &ld_hi);
        read_mcount_u64(CSR_MSTORES, CSR_MSTORESH, &st_lo, &st_hi);
        uint32_t *dst = (uint32_t *)(uintptr_t)out;
        dst[0] = inst_lo;
        dst[1] = inst_hi;
        dst[2] = cyc_lo;
        dst[3] = cyc_hi;
        dst[4] = ld_lo;
        dst[5] = ld_hi;
        dst[6] = st_lo;
        dst[7] = st_hi;
        return SYS_OK;
    }

    case SYS_RES_FIND: {
        uint32_t name_ptr = tf->a0;
        uint32_t out_addr = tf->a1;
        uint32_t out_size = tf->a2;
        int32_t rc = check_user_cstr(name_ptr, ROMFS_NAME_MAX - 1u);
        if (rc != SYS_OK) {
            return rc;
        }
        if (out_addr != 0u && check_user_rw(out_addr, 4u, 4u) != SYS_OK) {
            return -EFAULT;
        }
        if (out_size != 0u && check_user_rw(out_size, 4u, 4u) != SYS_OK) {
            return -EFAULT;
        }
        uint32_t addr = 0u;
        uint32_t size = 0u;
        if (!romfs_find((const char *)(uintptr_t)name_ptr, &addr, &size)) {
            return -ENOENT;
        }
        if (out_addr != 0u) {
            *(uint32_t *)(uintptr_t)out_addr = addr;
        }
        if (out_size != 0u) {
            *(uint32_t *)(uintptr_t)out_size = size;
        }
        return SYS_OK;
    }

    default:
        return -ENOSYS;
    }
}
