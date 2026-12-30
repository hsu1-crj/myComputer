/*
 * loader.h - ELF32 image loader and dynamic RomFS assembler for MyComputer (M3).
 */
#ifndef EMU_LOADER_H
#define EMU_LOADER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bus.h"

/*
 * Load a little-endian RV32 ET_EXEC ELF32 file into Kernel RAM or User RAM.
 * Validates headers, program header bounds, PT_LOAD ranges, and entry point.
 * On success, stores the validated entry PC in *entry_out and returns true.
 */
bool loader_load_elf(Bus *bus, const char *path, uint32_t *entry_out);

/*
 * Assemble a 4 KB-aligned RomFS image (common/romfs.h) from CLI -r specs
 * ("<path>" or "<name>=<path>") and attach it to bus at ROMFS_BASE (0x8100_0000).
 * When count == 0, allocates a valid 4 KB empty RomFS image (file_count = 0).
 * Dynamically allocates exact total_size bytes (<= ROMFS_MAX_SIZE).
 */
bool loader_build_romfs(Bus *bus, const char *const *specs, size_t count);

#endif /* EMU_LOADER_H */
