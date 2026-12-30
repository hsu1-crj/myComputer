/*
 * clint.c - Core-Local Interruptor (CLINT) implementation (M3, pure C11).
 */
#include "clint.h"

void clint_init(Clint *clint, uint64_t mtime_div) {
    clint->mtime = 0u;
    clint->mtimecmp = UINT64_MAX;
    clint->mtime_div = (mtime_div >= 1u) ? mtime_div : 1u;
    clint->sub_count = 0u;
}

bool clint_read32(const Clint *clint, uint32_t offset, uint32_t *val_out) {
    switch (offset) {
    case CLINT_OFF_MTIMECMP_LO:
        *val_out = (uint32_t)(clint->mtimecmp & 0xFFFFFFFFu);
        return true;
    case CLINT_OFF_MTIMECMP_HI:
        *val_out = (uint32_t)(clint->mtimecmp >> 32);
        return true;
    case CLINT_OFF_MTIME_LO:
        *val_out = (uint32_t)(clint->mtime & 0xFFFFFFFFu);
        return true;
    case CLINT_OFF_MTIME_HI:
        *val_out = (uint32_t)(clint->mtime >> 32);
        return true;
    default:
        return false;
    }
}

bool clint_write32(Clint *clint, uint32_t offset, uint32_t val) {
    switch (offset) {
    case CLINT_OFF_MTIMECMP_LO:
        clint->mtimecmp = (clint->mtimecmp & 0xFFFFFFFF00000000ull) | (uint64_t)val;
        return true;
    case CLINT_OFF_MTIMECMP_HI:
        clint->mtimecmp = (clint->mtimecmp & 0x00000000FFFFFFFFull) | ((uint64_t)val << 32);
        return true;
    case CLINT_OFF_MTIME_LO:
    case CLINT_OFF_MTIME_HI:
        /* Read-only counter registers: writes silently ignored per spec. */
        return true;
    default:
        return false;
    }
}
