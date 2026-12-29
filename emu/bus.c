/*
 * bus.c - Physical memory and MMIO bus implementation (pure C11).
 */
#include "bus.h"

#include <stdio.h>
#include <stdlib.h>

#include "mmio.h"

static inline uint32_t ram_read_le(const uint8_t *ram, uint32_t off, uint32_t size) {
    if (size == 1u) {
        return (uint32_t)ram[off];
    }
    if (size == 2u) {
        return (uint32_t)ram[off] | ((uint32_t)ram[off + 1u] << 8);
    }
    return (uint32_t)ram[off]
         | ((uint32_t)ram[off + 1u] << 8)
         | ((uint32_t)ram[off + 2u] << 16)
         | ((uint32_t)ram[off + 3u] << 24);
}

static inline void ram_write_le(uint8_t *ram, uint32_t off, uint32_t size,
                                uint32_t val) {
    ram[off] = (uint8_t)(val & 0xFFu);
    if (size >= 2u) {
        ram[off + 1u] = (uint8_t)((val >> 8) & 0xFFu);
    }
    if (size == 4u) {
        ram[off + 2u] = (uint8_t)((val >> 16) & 0xFFu);
        ram[off + 3u] = (uint8_t)((val >> 24) & 0xFFu);
    }
}

bool bus_init(Bus *bus) {
    bus->ram = (uint8_t *)calloc(1u, KERNEL_RAM_SIZE);
    if (bus->ram == NULL) {
        fprintf(stderr, "[emu] ERROR: failed to allocate %u bytes for Kernel RAM\n",
                (unsigned)KERNEL_RAM_SIZE);
        return false;
    }
    bus->halted = false;
    bus->halt_code = 0;
    return true;
}

void bus_destroy(Bus *bus) {
    free(bus->ram);
    bus->ram = NULL;
    bus->halted = false;
    bus->halt_code = 0;
}

bool bus_fetch32(const Bus *bus, uint32_t addr, uint32_t *insn_out,
                 uint32_t *mcause_out) {
    /* Strict alignment checked before address/permission checks. */
    if ((addr & 3u) != 0u) {
        *mcause_out = CAUSE_INSN_MISALIGNED;
        return false;
    }

    /* Fetch is permitted ONLY inside Kernel RAM (M1). */
    uint32_t off = addr - KERNEL_RAM_BASE;
    if (off > (KERNEL_RAM_SIZE - 4u)) {
        *mcause_out = CAUSE_INSN_ACCESS_FAULT;
        return false;
    }

    *insn_out = ram_read_le(bus->ram, off, 4u);
    return true;
}

bool bus_load(const Bus *bus, uint32_t addr, uint32_t size, uint32_t *val_out,
              uint32_t *mcause_out) {
    /* Strict alignment checked before address/permission checks. */
    if ((addr & (size - 1u)) != 0u) {
        *mcause_out = CAUSE_LOAD_MISALIGNED;
        return false;
    }

    /* Kernel RAM (0x8000_0000 .. 0x803F_FFFF). */
    uint32_t ram_off = addr - KERNEL_RAM_BASE;
    if (ram_off <= (KERNEL_RAM_SIZE - size)) {
        *val_out = ram_read_le(bus->ram, ram_off, size);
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
            /* Write-only registers return 0 on read per spec. */
            *val_out = 0u;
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
        ram_write_le(bus->ram, ram_off, size, val);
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
        default:
            *mcause_out = CAUSE_STORE_ACCESS_FAULT;
            return false;
        }
    }

    *mcause_out = CAUSE_STORE_ACCESS_FAULT;
    return false;
}
