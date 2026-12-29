/*
 * bus.c - Physical memory, framebuffer, and MMIO bus implementation (pure C11).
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

bool bus_init(Bus *bus, DevSdl *dev) {
    bus->ram = (uint8_t *)calloc(1u, KERNEL_RAM_SIZE);
    if (bus->ram == NULL) {
        fprintf(stderr, "[emu] ERROR: failed to allocate %u bytes for Kernel RAM\n",
                (unsigned)KERNEL_RAM_SIZE);
        return false;
    }

    bus->fb = (uint8_t *)calloc(1u, FB_SIZE);
    if (bus->fb == NULL) {
        fprintf(stderr, "[emu] ERROR: failed to allocate %u bytes for Framebuffer\n",
                (unsigned)FB_SIZE);
        free(bus->ram);
        bus->ram = NULL;
        return false;
    }

    bus->dev = dev;
    bus->halted = false;
    bus->halt_code = 0;
    bus->quit = false;
    return true;
}

void bus_destroy(Bus *bus) {
    free(bus->ram);
    free(bus->fb);
    bus->ram = NULL;
    bus->fb = NULL;
    bus->dev = NULL;
    bus->halted = false;
    bus->halt_code = 0;
    bus->quit = false;
}

bool bus_fetch32(const Bus *bus, uint32_t addr, uint32_t *insn_out,
                 uint32_t *mcause_out) {
    /* Strict alignment checked before address/permission checks. */
    if ((addr & 3u) != 0u) {
        *mcause_out = CAUSE_INSN_MISALIGNED;
        return false;
    }

    /* Fetch is permitted ONLY inside Kernel RAM (fetching FB raises mcause=1). */
    uint32_t off = addr - KERNEL_RAM_BASE;
    if (off > (KERNEL_RAM_SIZE - 4u)) {
        *mcause_out = CAUSE_INSN_ACCESS_FAULT;
        return false;
    }

    *insn_out = mem_read_le(bus->ram, off, 4u);
    return true;
}

bool bus_load(Bus *bus, uint32_t addr, uint32_t size, uint32_t *val_out,
              uint32_t *mcause_out) {
    /* Strict alignment checked before address/permission checks. */
    if ((addr & (size - 1u)) != 0u) {
        *mcause_out = CAUSE_LOAD_MISALIGNED;
        return false;
    }

    /* Kernel RAM (0x8000_0000 .. 0x803F_FFFF). */
    uint32_t ram_off = addr - KERNEL_RAM_BASE;
    if (ram_off <= (KERNEL_RAM_SIZE - size)) {
        *val_out = mem_read_le(bus->ram, ram_off, size);
        return true;
    }

    /* Framebuffer (0x2000_0000 .. 0x203F_FFFF): 1/2/4-byte little-endian R/W. */
    uint32_t fb_off = addr - FB_BASE;
    if (fb_off <= (FB_SIZE - size)) {
        *val_out = mem_read_le(bus->fb, fb_off, size);
        return true;
    }

    /* MMIO region (0x1000_0000 .. 0x1FFF_FFFF): 4-byte aligned word only. */
    if (addr >= MMIO_BASE && addr <= MMIO_END) {
        if (size != 4u) {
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

bool bus_store(Bus *bus, uint32_t addr, uint32_t size, uint32_t val,
               uint32_t *mcause_out) {
    /* Strict alignment checked before address/permission checks. */
    if ((addr & (size - 1u)) != 0u) {
        *mcause_out = CAUSE_STORE_MISALIGNED;
        return false;
    }

    /* Kernel RAM (0x8000_0000 .. 0x803F_FFFF). */
    uint32_t ram_off = addr - KERNEL_RAM_BASE;
    if (ram_off <= (KERNEL_RAM_SIZE - size)) {
        mem_write_le(bus->ram, ram_off, size, val);
        return true;
    }

    /* Framebuffer (0x2000_0000 .. 0x203F_FFFF): 1/2/4-byte little-endian R/W. */
    uint32_t fb_off = addr - FB_BASE;
    if (fb_off <= (FB_SIZE - size)) {
        mem_write_le(bus->fb, fb_off, size, val);
        return true;
    }

    /* MMIO region (0x1000_0000 .. 0x1FFF_FFFF): 4-byte aligned word only. */
    if (addr >= MMIO_BASE && addr <= MMIO_END) {
        if (size != 4u) {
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

    *mcause_out = CAUSE_STORE_ACCESS_FAULT;
    return false;
}
