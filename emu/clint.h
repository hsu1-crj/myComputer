/*
 * clint.h - Core-Local Interruptor (CLINT) timer for MyComputer (M3, pure C11).
 *
 * Mapped at CLINT_BASE (0x0200_0000 .. 0x0200_FFFF), M-mode only, 4B aligned.
 *   +0x4000  MTIMECMP_LO (R/W)
 *   +0x4004  MTIMECMP_HI (R/W)
 *   +0xBFF8  MTIME_LO    (R; writes ignored)
 *   +0xBFFC  MTIME_HI    (R; writes ignored)
 *   All other offsets -> Access Fault.
 *
 * Reset: mtime = 0, mtimecmp = UINT64_MAX.
 * mtime increments by 1 every mtime_div retired instructions (default 1).
 * Live MTIP signal: mtime >= mtimecmp.
 */
#ifndef EMU_CLINT_H
#define EMU_CLINT_H

#include <stdbool.h>
#include <stdint.h>

#define CLINT_OFF_MTIMECMP_LO 0x4000u
#define CLINT_OFF_MTIMECMP_HI 0x4004u
#define CLINT_OFF_MTIME_LO    0xBFF8u
#define CLINT_OFF_MTIME_HI    0xBFFCu

typedef struct {
    uint64_t mtime;
    uint64_t mtimecmp;
    uint64_t mtime_div;
    uint64_t sub_count;
} Clint;

void clint_init(Clint *clint, uint64_t mtime_div);

/* 4-byte register read/write at offset relative to CLINT_BASE.
 * Returns false on undefined offsets (bus raises Access Fault). */
bool clint_read32(const Clint *clint, uint32_t offset, uint32_t *val_out);
bool clint_write32(Clint *clint, uint32_t offset, uint32_t val);

/* Live Machine Timer Interrupt Pending signal (drives mip.MTIP bit 7). */
static inline bool clint_mtip(const Clint *clint) {
    return clint->mtime >= clint->mtimecmp;
}

/* Advance CLINT by one retired instruction. */
static inline void clint_tick(Clint *clint) {
    if (clint->mtime_div <= 1u) {
        clint->mtime++;
    } else if (++clint->sub_count >= clint->mtime_div) {
        clint->sub_count = 0u;
        clint->mtime++;
    }
}

#endif /* EMU_CLINT_H */
