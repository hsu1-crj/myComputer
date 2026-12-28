/*
 * romfs.h - read-only resource filesystem mapped at ROMFS_BASE (0x81000000).
 * Layout (docs/memory_map.md section 6): header, file_count entries, padding
 * to 4 KB, then each file payload starting on a 4 KB boundary.
 * Entry offsets are relative to ROMFS_BASE.
 */
#ifndef COMMON_ROMFS_H
#define COMMON_ROMFS_H

#include <stdint.h>

#define ROMFS_MAGIC     0x30534652u /* little-endian "RFS0" */
#define ROMFS_VERSION   1u
#define ROMFS_ALIGN     4096u
#define ROMFS_NAME_MAX  32u         /* name[] size, including the NUL */

typedef struct {
    uint32_t magic;       /* ROMFS_MAGIC */
    uint32_t version;     /* ROMFS_VERSION */
    uint32_t file_count;  /* number of entries */
    uint32_t total_size;  /* valid RomFS bytes (4 KB aligned) */
} romfs_header_t;         /* 16 bytes */

typedef struct {
    char     name[32];    /* NUL-terminated ASCII name, e.g. "slides.elf" */
    uint32_t offset;      /* byte offset from ROMFS_BASE (4 KB aligned) */
    uint32_t size;        /* real file size in bytes */
} romfs_entry_t;          /* 40 bytes */

_Static_assert(sizeof(romfs_header_t) == 16, "romfs_header_t must be 16 bytes");
_Static_assert(sizeof(romfs_entry_t) == 40, "romfs_entry_t must be 40 bytes");

#endif /* COMMON_ROMFS_H */
