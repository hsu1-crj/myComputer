/*
 * stats.h - M4 real-time telemetry sidebar for the MyComputer SDL2 window
 *           (pure C11, zero SDL2_ttf; text via common/font8x16.h).
 *
 * The sidebar is rendered by the host emulator into an RGBA buffer in the
 * same 0xAABBGGRR byte order the guest framebuffer uses, so it can be
 * uploaded straight into an SDL texture (SDL_PIXELFORMAT_ABGR8888).
 */
#ifndef EMU_STATS_H
#define EMU_STATS_H

#include <stdbool.h>
#include <stdint.h>

#define SIDEBAR_WIDTH  320
#define SIDEBAR_HEIGHT 540

#define SIDEBAR_BUF_SIZE (SIDEBAR_WIDTH * SIDEBAR_HEIGHT * 4u)

typedef struct {
    uint32_t pc;         /* current guest PC                            */
    uint32_t priv;       /* current privilege level (0 = U, 3 = M)      */
    uint64_t instret;    /* retired instructions                        */
    uint64_t mcycle;     /* mcycle CSR value (estimated cycles)         */
    uint64_t syscalls;   /* ECALL from U-mode count                     */
    uint64_t timer_irqs; /* M-mode timer interrupts taken               */
    uint64_t presents;   /* framebuffer presents                        */
    double   mips;       /* rolling MIPS estimate                       */
    uint64_t elapsed_us; /* wall-clock microseconds since cpu_run start */
} EmuStatsSnapshot;

/* Render the 320x540 telemetry panel into rgba_buf (SIDEBAR_BUF_SIZE bytes).
 * snap may be NULL (renders with zeroed values). */
void emu_stats_render_sidebar(uint8_t *rgba_buf, const EmuStatsSnapshot *snap);

#endif /* EMU_STATS_H */
