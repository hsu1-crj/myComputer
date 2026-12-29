/*
 * bus.h - Physical memory, framebuffer, and MMIO bus for MyComputer (M2).
 *
 * Address map (docs/memory_map.md):
 *   0x8000_0000 .. 0x803F_FFFF  Kernel RAM (4 MB, little-endian, R/W/X)
 *   0x2000_0000 .. 0x203F_FFFF  Framebuffer (4 MB, little-endian, R/W, no X)
 *   0x1000_0000 .. 0x1FFF_FFFF  MMIO peripherals (4-byte aligned R/W only, no X)
 *     0x1000_0000  MMIO_UART_TX      (W: low byte -> host stdout; R: 0)
 *     0x1000_0004  MMIO_HALT         (W: halt with exit code val & 0xFF; R: 0)
 *     0x1000_0008  MMIO_HOST_TIME_LO (R: host monotonic us low 32b; W: ignored)
 *     0x1000_000C  MMIO_HOST_TIME_HI (R: host monotonic us high 32b; W: ignored)
 *     0x1000_0010  MMIO_KBD_EVENT    (R: kbd FIFO pop, 0=empty; W: ignored)
 *     0x1000_0020  MMIO_FB_CTRL      (W: 1 -> present framebuffer; R: 0)
 *     0x1000_0024  MMIO_FB_INFO      (R: (FB_HEIGHT<<16)|FB_WIDTH; W: ignored)
 *
 * Alignment is strictly checked BEFORE region/permission checks:
 *   fetch (4B) -> mcause 0 (Instruction Address Misaligned)
 *   load  (2/4B) -> mcause 4 (Load Address Misaligned)
 *   store (2/4B) -> mcause 6 (Store/AMO Address Misaligned)
 *
 * Unmapped regions, fetch outside Kernel RAM, non-4B MMIO, or undefined MMIO
 * offsets raise Access Fault (mcause 1 fetch, 5 load, 7 store).
 */
#ifndef EMU_BUS_H
#define EMU_BUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "dev_sdl.h"

/* Standard RISC-V synchronous exception mcause values. */
#define CAUSE_INSN_MISALIGNED    0u
#define CAUSE_INSN_ACCESS_FAULT  1u
#define CAUSE_ILLEGAL_INSN       2u
#define CAUSE_BREAKPOINT         3u
#define CAUSE_LOAD_MISALIGNED    4u
#define CAUSE_LOAD_ACCESS_FAULT  5u
#define CAUSE_STORE_MISALIGNED   6u
#define CAUSE_STORE_ACCESS_FAULT 7u
#define CAUSE_ECALL_M            11u

typedef struct {
    uint8_t *ram;       /* Kernel RAM backing store (KERNEL_RAM_SIZE bytes) */
    uint8_t *fb;        /* Framebuffer backing store (FB_SIZE bytes) */
    DevSdl  *dev;       /* Host SDL2/headless display, keyboard, timer backend */
    bool     halted;    /* Set when guest writes to MMIO_HALT */
    int      halt_code; /* val & 0xFF from MMIO_HALT */
    bool     quit;      /* Set when host requests window close (SDL_QUIT) */
} Bus;

bool bus_init(Bus *bus, DevSdl *dev);
void bus_destroy(Bus *bus);

/* Instruction fetch (4-byte aligned, Kernel RAM only). */
bool bus_fetch32(const Bus *bus, uint32_t addr, uint32_t *insn_out,
                 uint32_t *mcause_out);

/* Data load (size must be 1, 2, or 4). Result is zero-extended to uint32_t. */
bool bus_load(Bus *bus, uint32_t addr, uint32_t size, uint32_t *val_out,
              uint32_t *mcause_out);

/* Data store (size must be 1, 2, or 4). */
bool bus_store(Bus *bus, uint32_t addr, uint32_t size, uint32_t val,
               uint32_t *mcause_out);

#endif /* EMU_BUS_H */
