/*
 * bus.c - Physical memory, CLINT, framebuffer, RomFS, and MMIO bus with M/U
 *         privilege isolation (M3, pure C11).
 */
#include "bus.h"

#include <stdio.h>
#include <stdlib.h>

#include "mmio.h"

static inline uint32_t mem_read_le(const uint8_t *buf, uint32_t off, uint32_t size) {
    if (size == 1u) {
        return (uint32_t)buf[off];
    }
    if (size == 2u) {
        return (uint32_t)buf[off] | ((uint32_t)buf[off + 1u] << 8);
    }
    return (uint32_t)buf[off]
         | ((uint32_t)buf[off + 1u] << 8)
         | ((uint32_t)buf[off + 2u] << 16)
         | ((uint32_t)buf[off + 3u] << 24);
}

static inline void mem_write_le(uint8_t *buf, uint32_t off, uint32_t size,
                                uint32_t val) {
    buf[off] = (uint8_t)(val & 0xFFu);
    if (size >= 2u) {
        buf[off + 1u] = (uint8_t)((val >> 8) & 0xFFu);
    }
    if (size == 4u) {
        buf[off + 2u] = (uint8_t)((val >> 16) & 0xFFu);
        buf[off + 3u] = (uint8_t)((val >> 24) & 0xFFu);
    }
}

bool bus_init(Bus *bus, DevSdl *dev, uint64_t mtime_div) {
    bus->kram = (uint8_t *)calloc(1u, KERNEL_RAM_SIZE);
    if (bus->kram == NULL) {
        fprintf(stderr, "[emu] ERROR: failed to allocate %u bytes for Kernel RAM\n",
                (unsigned)KERNEL_RAM_SIZE);
        return false;
    }

    bus->uram = (uint8_t *)calloc(1u, USER_RAM_SIZE);
    if (bus->uram == NULL) {
        fprintf(stderr, "[emu] ERROR: failed to allocate %u bytes for User RAM\n",
                (unsigned)USER_RAM_SIZE);
        free(bus->kram);
        bus->kram = NULL;
        return false;
    }

    bus->fb = (uint8_t *)calloc(1u, FB_SIZE);
    if (bus->fb == NULL) {
        fprintf(stderr, "[emu] ERROR: failed to allocate %u bytes for Framebuffer\n",
                (unsigned)FB_SIZE);
        free(bus->uram);
        free(bus->kram);
        bus->uram = NULL;
        bus->kram = NULL;
        return false;
    }

    bus->romfs = NULL;
    bus->romfs_size = 0u;
    clint_init(&bus->clint, mtime_div);
    bus->dev = dev;
    bus->halted = false;
    bus->halt_code = 0;
    bus->quit = false;
    return true;
}

void bus_set_romfs(Bus *bus, uint8_t *data, uint32_t size) {
    free(bus->romfs);
    bus->romfs = data;
    bus->romfs_size = size;
}

void bus_destroy(Bus *bus) {
    free(bus->kram);
    free(bus->uram);
    free(bus->fb);
    free(bus->romfs);
    bus->kram = NULL;
    bus->uram = NULL;
    bus->fb = NULL;
    bus->romfs = NULL;
    bus->romfs_size = 0u;
    bus->dev = NULL;
    bus->halted = false;
    bus->halt_code = 0;
    bus->quit = false;
}

bool bus_fetch32(const Bus *bus, uint32_t priv, uint32_t addr,
                 uint32_t *insn_out, uint32_t *mcause_out) {
    /* Strict alignment checked BEFORE region/permission checks. */
    if ((addr & 3u) != 0u) {
        *mcause_out = CAUSE_INSN_MISALIGNED;
        return false;
    }

    /* Kernel RAM (0x8000_0000 .. 0x803F_FFFF): M-mode only. */
    uint32_t koff = addr - KERNEL_RAM_BASE;
    if (koff <= (KERNEL_RAM_SIZE - 4u)) {
        if (priv != PRIV_M) {
            *mcause_out = CAUSE_INSN_ACCESS_FAULT;
            return false;
        }
        *insn_out = mem_read_le(bus->kram, koff, 4u);
        return true;
    }

    /* User RAM (0x8040_0000 .. 0x80FF_FFFF): M and U modes. */
    uint32_t uoff = addr - USER_RAM_BASE;
    if (uoff <= (USER_RAM_SIZE - 4u)) {
        *insn_out = mem_read_le(bus->uram, uoff, 4u);
        return true;
    }

    /* All other regions (FB, RomFS, CLINT, MMIO, unmapped) are non-executable. */
    *mcause_out = CAUSE_INSN_ACCESS_FAULT;
    return false;
}

bool bus_load(Bus *bus, uint32_t priv, uint32_t addr, uint32_t size,
              uint32_t *val_out, uint32_t *mcause_out) {
    /* Strict alignment checked BEFORE region/permission checks. */
    if ((addr & (size - 1u)) != 0u) {
        *mcause_out = CAUSE_LOAD_MISALIGNED;
        return false;
    }

    /* Kernel RAM (0x8000_0000 .. 0x803F_FFFF): M-mode only. */
    uint32_t koff = addr - KERNEL_RAM_BASE;
    if (koff <= (KERNEL_RAM_SIZE - size)) {
        if (priv != PRIV_M) {
            *mcause_out = CAUSE_LOAD_ACCESS_FAULT;
            return false;
        }
        *val_out = mem_read_le(bus->kram, koff, size);
        return true;
    }

    /* User RAM (0x8040_0000 .. 0x80FF_FFFF): M and U modes. */
    uint32_t uoff = addr - USER_RAM_BASE;
    if (uoff <= (USER_RAM_SIZE - size)) {
        *val_out = mem_read_le(bus->uram, uoff, size);
        return true;
    }

    /* Framebuffer (0x2000_0000 .. 0x203F_FFFF): M and U modes, 1/2/4B R/W. */
    uint32_t fb_off = addr - FB_BASE;
    if (fb_off <= (FB_SIZE - size)) {
        *val_out = mem_read_le(bus->fb, fb_off, size);
        return true;
    }

    /* RomFS (0x8100_0000 .. 0x8100_0000 + romfs_size - 1): M and U modes, R only. */
    if (bus->romfs != NULL && bus->romfs_size >= size) {
        uint32_t roff = addr - ROMFS_BASE;
        if (roff <= (bus->romfs_size - size)) {
            *val_out = mem_read_le(bus->romfs, roff, size);
            return true;
        }
    }

    /* CLINT (0x0200_0000 .. 0x0200_FFFF): M-mode only, 4-byte word only. */
    uint32_t clint_off = addr - CLINT_BASE;
    if (clint_off < CLINT_SIZE) {
        if (priv != PRIV_M || size != 4u) {
            *mcause_out = CAUSE_LOAD_ACCESS_FAULT;
            return false;
        }
        if (!clint_read32(&bus->clint, clint_off, val_out)) {
            *mcause_out = CAUSE_LOAD_ACCESS_FAULT;
            return false;
        }
        return true;
    }

    /* MMIO region (0x1000_0000 .. 0x1FFF_FFFF): M-mode only, 4-byte word only. */
    if (addr >= MMIO_BASE && addr <= MMIO_END) {
        if (priv != PRIV_M || size != 4u) {
            *mcause_out = CAUSE_LOAD_ACCESS_FAULT;
            return false;
        }
        switch (addr) {
        case MMIO_UART_TX:
        case MMIO_HALT:
        case MMIO_FB_CTRL:
            /* Write-only registers return 0 on read per spec. */
            *val_out = 0u;
            return true;
        case MMIO_HOST_TIME_LO: {
            uint64_t t = (bus->dev != NULL) ? dev_sdl_time_us(bus->dev) : 0u;
            *val_out = (uint32_t)(t & 0xFFFFFFFFu);
            return true;
        }
        case MMIO_HOST_TIME_HI: {
            uint64_t t = (bus->dev != NULL) ? dev_sdl_time_us(bus->dev) : 0u;
            *val_out = (uint32_t)(t >> 32);
            return true;
        }
        case MMIO_KBD_EVENT:
            if (bus->dev != NULL) {
                dev_sdl_ensure_video(bus->dev);
                *val_out = dev_sdl_kbd_pop(bus->dev);
            } else {
                *val_out = 0u;
            }
            return true;
        case MMIO_MOUSE_XY:
            *val_out = (bus->dev != NULL) ? dev_sdl_mouse_xy(bus->dev) : 0u;
            return true;
        case MMIO_MOUSE_BTN:
            *val_out = (bus->dev != NULL) ? dev_sdl_mouse_btn(bus->dev) : 0u;
            return true;
        case MMIO_FB_INFO:
            if (bus->dev != NULL) {
                dev_sdl_ensure_video(bus->dev);
            }
            *val_out = ((uint32_t)FB_HEIGHT << 16) | (uint32_t)FB_WIDTH;
            return true;
        default:
            *mcause_out = CAUSE_LOAD_ACCESS_FAULT;
            return false;
        }
    }

    *mcause_out = CAUSE_LOAD_ACCESS_FAULT;
    return false;
}

bool bus_store(Bus *bus, uint32_t priv, uint32_t addr, uint32_t size,
               uint32_t val, uint32_t *mcause_out) {
    /* Strict alignment checked BEFORE region/permission checks. */
    if ((addr & (size - 1u)) != 0u) {
        *mcause_out = CAUSE_STORE_MISALIGNED;
        return false;
    }

    /* Kernel RAM (0x8000_0000 .. 0x803F_FFFF): M-mode only. */
    uint32_t koff = addr - KERNEL_RAM_BASE;
    if (koff <= (KERNEL_RAM_SIZE - size)) {
        if (priv != PRIV_M) {
            *mcause_out = CAUSE_STORE_ACCESS_FAULT;
            return false;
        }
        mem_write_le(bus->kram, koff, size, val);
        return true;
    }

    /* User RAM (0x8040_0000 .. 0x80FF_FFFF): M and U modes. */
    uint32_t uoff = addr - USER_RAM_BASE;
    if (uoff <= (USER_RAM_SIZE - size)) {
        mem_write_le(bus->uram, uoff, size, val);
        return true;
    }

    /* Framebuffer (0x2000_0000 .. 0x203F_FFFF): M and U modes, 1/2/4B R/W. */
    uint32_t fb_off = addr - FB_BASE;
    if (fb_off <= (FB_SIZE - size)) {
        mem_write_le(bus->fb, fb_off, size, val);
        return true;
    }

    /* CLINT (0x0200_0000 .. 0x0200_FFFF): M-mode only, 4-byte word only. */
    uint32_t clint_off = addr - CLINT_BASE;
    if (clint_off < CLINT_SIZE) {
        if (priv != PRIV_M || size != 4u) {
            *mcause_out = CAUSE_STORE_ACCESS_FAULT;
            return false;
        }
        if (!clint_write32(&bus->clint, clint_off, val)) {
            *mcause_out = CAUSE_STORE_ACCESS_FAULT;
            return false;
        }
        return true;
    }

    /* MMIO region (0x1000_0000 .. 0x1FFF_FFFF): M-mode only, 4-byte word only. */
    if (addr >= MMIO_BASE && addr <= MMIO_END) {
        if (priv != PRIV_M || size != 4u) {
            *mcause_out = CAUSE_STORE_ACCESS_FAULT;
            return false;
        }
        switch (addr) {
        case MMIO_UART_TX: {
            int ch = (int)(val & 0xFFu);
            fputc(ch, stdout);
            fflush(stdout);
            return true;
        }
        case MMIO_HALT:
            bus->halted = true;
            bus->halt_code = (int)(val & 0xFFu);
            return true;
        case MMIO_HOST_TIME_LO:
        case MMIO_HOST_TIME_HI:
        case MMIO_KBD_EVENT:
        case MMIO_MOUSE_XY:
        case MMIO_MOUSE_BTN:
        case MMIO_FB_INFO:
            /* Read-only registers silently ignore writes per spec. */
            return true;
        case MMIO_FB_CTRL:
            if (val == 1u && bus->dev != NULL) {
                dev_sdl_present(bus->dev, bus->fb);
                if (dev_sdl_poll_events(bus->dev)) {
                    bus->quit = true;
                }
            }
            return true;
        default:
            *mcause_out = CAUSE_STORE_ACCESS_FAULT;
            return false;
        }
    }

    /* RomFS and unmapped regions are never writable -> Store Access Fault. */
    *mcause_out = CAUSE_STORE_ACCESS_FAULT;
    return false;
}
