/*
 * loader.h - ELF32 kernel image loader for MyComputer (M1).
 */
#ifndef EMU_LOADER_H
#define EMU_LOADER_H

#include <stdbool.h>
#include <stdint.h>

#include "bus.h"

/*
 * Load a little-endian RV32 ET_EXEC ELF32 file into Kernel RAM.
 * Validates headers, program header bounds, PT_LOAD ranges, and entry point.
 * On success, stores the validated entry PC in *entry_out and returns true.
 */
bool loader_load_elf(Bus *bus, const char *path, uint32_t *entry_out);

#endif /* EMU_LOADER_H */
