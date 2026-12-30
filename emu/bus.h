/*
 * bus.h - Physical memory, CLINT, framebuffer, RomFS, and MMIO bus with M/U
 *         R/W/X privilege isolation for MyComputer (M3, pure C11).
 *
 * Address map (docs/memory_map.md section 1):
 *   0x0200_0000 .. 0x0200_FFFF  CLINT       (64 KB, M R/W 4B only, U none)
 *   0x1000_0000 .. 0x1FFF_FFFF  MMIO        (M R/W 4B only, U none)
 *   0x2000_0000 .. 0x203F_FFFF  Framebuffer (4 MB, M/U R/W, no X)
 *   0x8000_0000 .. 0x803F_FFFF  Kernel RAM  (4 MB, M R/W/X, U none)
 *   0x8040_0000 .. 0x80FF_FFFF  User RAM    (12 MB, M/U R/W/X)
 *   0x8100_0000 .. +romfs_size  RomFS       (<= 64 MB, M/U R only, no W/X)
 *   Everything else             Unmapped    (Access Fault 1/5/7)
 *
 * Alignment is strictly checked BEFORE region/permission checks:
 *   fetch (4B)   -> mcause 0 (Instruction Address Misaligned)
 *   load  (2/4B) -> mcause 4 (Load Address Misaligned)
 *   store (2/4B) -> mcause 6 (Store/AMO Address Misaligned)
 */
#ifndef EMU_BUS_H
#define EMU_BUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "clint.h"
#include "csr.h"
#include "dev_sdl.h"

typedef struct {
    uint8_t *kram;       /* Kernel RAM backing store (KERNEL_RAM_SIZE = 4 MB) */
    uint8_t *uram;       /* User RAM backing store (USER_RAM_SIZE = 12 MB) */
    uint8_t *fb;         /* Framebuffer backing store (FB_SIZE = 4 MB) */
    uint8_t *romfs;      /* Dynamically allocated RomFS image (romfs_size bytes) */
    uint32_t romfs_size; /* Valid RomFS bytes (4 KB aligned, <= ROMFS_MAX_SIZE) */

    Clint    clint;      /* CLINT timer mapped at 0x0200_0000 */
    DevSdl  *dev;        /* Host SDL2/headless display, kbd, mouse, timer backend */

    bool     halted;     /* Set when guest writes to MMIO_HALT */
    int      halt_code;  /* val & 0xFF from MMIO_HALT */
    bool     quit;       /* Set when host requests window close (SDL_QUIT) */
} Bus;

bool bus_init(Bus *bus, DevSdl *dev, uint64_t mtime_div);
void bus_destroy(Bus *bus);

/* Transfer ownership of a dynamically allocated RomFS buffer to the bus. */
void bus_set_romfs(Bus *bus, uint8_t *data, uint32_t size);

/* Instruction fetch (4-byte aligned, M: Kernel+User RAM, U: User RAM only). */
bool bus_fetch32(const Bus *bus, uint32_t priv, uint32_t addr,
                 uint32_t *insn_out, uint32_t *mcause_out);

/* Data load (size must be 1, 2, or 4). Result is zero-extended to uint32_t. */
bool bus_load(Bus *bus, uint32_t priv, uint32_t addr, uint32_t size,
              uint32_t *val_out, uint32_t *mcause_out);

/* Data store (size must be 1, 2, or 4). */
bool bus_store(Bus *bus, uint32_t priv, uint32_t addr, uint32_t size,
               uint32_t val, uint32_t *mcause_out);

#endif /* EMU_BUS_H */
