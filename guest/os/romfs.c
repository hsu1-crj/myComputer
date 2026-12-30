/*
 * romfs.c - Read-only resource filesystem parser at ROMFS_BASE (0x8100_0000).
 *
 * Strictly validates header, bounds, 4 KB alignment, and entry metadata.
 * Uses kernel_safe_read32() to probe ROMFS_BASE so the kernel boots cleanly
 * even if 0x8100_0000 is unmapped.
 */
#include "kernel.h"

#include "libc.h"

static int                  g_romfs_valid = 0;
static uint32_t             g_romfs_count = 0u;
static uint32_t             g_romfs_total_size = 0u;
static const romfs_entry_t *g_romfs_entries = NULL;

int romfs_init(void) {
    g_romfs_valid = 0;
    g_romfs_count = 0u;
    g_romfs_total_size = 0u;
    g_romfs_entries = NULL;

    uint32_t magic = 0u, version = 0u, file_count = 0u, total_size = 0u;
    if (!kernel_safe_read32(ROMFS_BASE + 0u, &magic) ||
        !kernel_safe_read32(ROMFS_BASE + 4u, &version) ||
        !kernel_safe_read32(ROMFS_BASE + 8u, &file_count) ||
        !kernel_safe_read32(ROMFS_BASE + 12u, &total_size)) {
        return 0;
    }

    if (magic != ROMFS_MAGIC || version != ROMFS_VERSION) {
        return 0;
    }
    if (total_size < ROMFS_ALIGN ||
        total_size > ROMFS_MAX_SIZE ||
        (total_size & (ROMFS_ALIGN - 1u)) != 0u) {
        return 0;
    }

    uint32_t max_entries =
        (total_size - (uint32_t)sizeof(romfs_header_t)) / (uint32_t)sizeof(romfs_entry_t);
    if (file_count > max_entries) {
        return 0;
    }

    /* Probe the last word of the claimed RomFS image to verify mapping. */
    uint32_t tail_word = 0u;
    if (!kernel_safe_read32(ROMFS_BASE + total_size - 4u, &tail_word)) {
        return 0;
    }

    uint32_t meta_bytes =
        (uint32_t)sizeof(romfs_header_t) + file_count * (uint32_t)sizeof(romfs_entry_t);
    uint32_t data_start = (meta_bytes + (ROMFS_ALIGN - 1u)) & ~(ROMFS_ALIGN - 1u);
    if (data_start > total_size) {
        return 0;
    }

    const romfs_entry_t *entries =
        (const romfs_entry_t *)(uintptr_t)(ROMFS_BASE + (uint32_t)sizeof(romfs_header_t));

    for (uint32_t i = 0u; i < file_count; i++) {
        const romfs_entry_t *e = &entries[i];
        /* Name must be non-empty and NUL-terminated within ROMFS_NAME_MAX. */
        int has_nul = 0;
        for (uint32_t k = 0u; k < ROMFS_NAME_MAX; k++) {
            if (e->name[k] == '\0') {
                has_nul = (k > 0u) ? 1 : 0;
                break;
            }
        }
        if (!has_nul) {
            return 0;
        }
        if ((e->offset & (ROMFS_ALIGN - 1u)) != 0u) {
            return 0;
        }
        if (e->offset < data_start || e->offset > total_size) {
            return 0;
        }
        if (e->size > total_size - e->offset) {
            return 0;
        }
    }

    g_romfs_valid = 1;
    g_romfs_count = file_count;
    g_romfs_total_size = total_size;
    g_romfs_entries = entries;
    return 1;
}

int romfs_is_valid(void) {
    return g_romfs_valid;
}

uint32_t romfs_valid_size(void) {
    return g_romfs_valid ? g_romfs_total_size : 0u;
}

uint32_t romfs_count(void) {
    return g_romfs_valid ? g_romfs_count : 0u;
}

const romfs_entry_t *romfs_entry(uint32_t idx) {
    if (!g_romfs_valid || idx >= g_romfs_count) {
        return NULL;
    }
    return &g_romfs_entries[idx];
}

int romfs_find(const char *name, uint32_t *out_addr, uint32_t *out_size) {
    if (!g_romfs_valid || name == NULL || name[0] == '\0') {
        return 0;
    }
    for (uint32_t i = 0u; i < g_romfs_count; i++) {
        const romfs_entry_t *e = &g_romfs_entries[i];
        if (strcmp(e->name, name) == 0) {
            if (out_addr != NULL) {
                *out_addr = ROMFS_BASE + e->offset;
            }
            if (out_size != NULL) {
                *out_size = e->size;
            }
            return 1;
        }
    }
    return 0;
}
