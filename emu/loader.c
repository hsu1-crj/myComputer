/*
 * loader.c - Pure C11 ELF32 loader reusing common/elf32.h.
 */
#include "loader.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "elf32.h"
#include "mmio.h"

static uint16_t decode_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t decode_u32_le(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static void decode_ehdr(const uint8_t raw[sizeof(Elf32_Ehdr)], Elf32_Ehdr *out) {
    memcpy(out->e_ident, raw, EI_NIDENT);
    out->e_type      = decode_u16_le(raw + 16);
    out->e_machine   = decode_u16_le(raw + 18);
    out->e_version   = decode_u32_le(raw + 20);
    out->e_entry     = decode_u32_le(raw + 24);
    out->e_phoff     = decode_u32_le(raw + 28);
    out->e_shoff     = decode_u32_le(raw + 32);
    out->e_flags     = decode_u32_le(raw + 36);
    out->e_ehsize    = decode_u16_le(raw + 40);
    out->e_phentsize = decode_u16_le(raw + 42);
    out->e_phnum     = decode_u16_le(raw + 44);
    out->e_shentsize = decode_u16_le(raw + 46);
    out->e_shnum     = decode_u16_le(raw + 48);
    out->e_shstrndx  = decode_u16_le(raw + 50);
}

static void decode_phdr(const uint8_t raw[sizeof(Elf32_Phdr)], Elf32_Phdr *out) {
    out->p_type   = decode_u32_le(raw + 0);
    out->p_offset = decode_u32_le(raw + 4);
    out->p_vaddr  = decode_u32_le(raw + 8);
    out->p_paddr  = decode_u32_le(raw + 12);
    out->p_filesz = decode_u32_le(raw + 16);
    out->p_memsz  = decode_u32_le(raw + 20);
    out->p_flags  = decode_u32_le(raw + 24);
    out->p_align  = decode_u32_le(raw + 28);
}

bool loader_load_elf(Bus *bus, const char *path, uint32_t *entry_out) {
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        fprintf(stderr, "[emu] ERROR: cannot open ELF file '%s'\n", path);
        return false;
    }

    if (fseek(fp, 0, SEEK_END) != 0) {
        fprintf(stderr, "[emu] ERROR: cannot seek ELF file '%s'\n", path);
        fclose(fp);
        return false;
    }
    long raw_size = ftell(fp);
    if (raw_size < (long)sizeof(Elf32_Ehdr)) {
        fprintf(stderr, "[emu] ERROR: ELF file '%s' is truncated or unreadable\n", path);
        fclose(fp);
        return false;
    }
    uint64_t file_size = (uint64_t)raw_size;
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fprintf(stderr, "[emu] ERROR: cannot rewind ELF file '%s'\n", path);
        fclose(fp);
        return false;
    }

    uint8_t ehdr_raw[sizeof(Elf32_Ehdr)];
    if (fread(ehdr_raw, 1u, sizeof(ehdr_raw), fp) != sizeof(ehdr_raw)) {
        fprintf(stderr, "[emu] ERROR: failed to read ELF header from '%s'\n", path);
        fclose(fp);
        return false;
    }

    Elf32_Ehdr ehdr;
    decode_ehdr(ehdr_raw, &ehdr);

    if (ehdr.e_ident[EI_MAG0] != ELFMAG0 ||
        ehdr.e_ident[EI_MAG1] != ELFMAG1 ||
        ehdr.e_ident[EI_MAG2] != ELFMAG2 ||
        ehdr.e_ident[EI_MAG3] != ELFMAG3) {
        fprintf(stderr, "[emu] ERROR: '%s' is not an ELF file (bad magic)\n", path);
        fclose(fp);
        return false;
    }
    if (ehdr.e_ident[EI_CLASS] != ELFCLASS32) {
        fprintf(stderr, "[emu] ERROR: '%s' is not ELF32 (class=%u)\n",
                path, (unsigned)ehdr.e_ident[EI_CLASS]);
        fclose(fp);
        return false;
    }
    if (ehdr.e_ident[EI_DATA] != ELFDATA2LSB) {
        fprintf(stderr, "[emu] ERROR: '%s' is not little-endian ELF (data=%u)\n",
                path, (unsigned)ehdr.e_ident[EI_DATA]);
        fclose(fp);
        return false;
    }
    if (ehdr.e_ident[EI_VERSION] != EV_CURRENT || ehdr.e_version != EV_CURRENT) {
        fprintf(stderr, "[emu] ERROR: '%s' has unsupported ELF version\n", path);
        fclose(fp);
        return false;
    }
    if (ehdr.e_type != ET_EXEC) {
        fprintf(stderr, "[emu] ERROR: '%s' is not ET_EXEC (type=%u)\n",
                path, (unsigned)ehdr.e_type);
        fclose(fp);
        return false;
    }
    if (ehdr.e_machine != EM_RISCV) {
        fprintf(stderr, "[emu] ERROR: '%s' is not EM_RISCV (machine=%u)\n",
                path, (unsigned)ehdr.e_machine);
        fclose(fp);
        return false;
    }
    if (ehdr.e_ehsize != sizeof(Elf32_Ehdr)) {
        fprintf(stderr, "[emu] ERROR: '%s' has unexpected e_ehsize=%u\n",
                path, (unsigned)ehdr.e_ehsize);
        fclose(fp);
        return false;
    }
    if (ehdr.e_phnum == 0u || ehdr.e_phentsize != sizeof(Elf32_Phdr)) {
        fprintf(stderr, "[emu] ERROR: '%s' has invalid program header table "
                "(phnum=%u, phentsize=%u)\n",
                path, (unsigned)ehdr.e_phnum, (unsigned)ehdr.e_phentsize);
        fclose(fp);
        return false;
    }

    uint64_t ph_table_end = (uint64_t)ehdr.e_phoff +
                            (uint64_t)ehdr.e_phnum * (uint64_t)ehdr.e_phentsize;
    if (ph_table_end > file_size) {
        fprintf(stderr, "[emu] ERROR: '%s' program header table exceeds file size\n",
                path);
        fclose(fp);
        return false;
    }

    const uint64_t ram_start = (uint64_t)KERNEL_RAM_BASE;
    const uint64_t ram_end   = ram_start + (uint64_t)KERNEL_RAM_SIZE;

    uint32_t loaded_segments = 0u;
    for (uint16_t i = 0u; i < ehdr.e_phnum; i++) {
        uint64_t ph_pos = (uint64_t)ehdr.e_phoff +
                          (uint64_t)i * (uint64_t)ehdr.e_phentsize;
        if (fseek(fp, (long)ph_pos, SEEK_SET) != 0) {
            fprintf(stderr, "[emu] ERROR: failed to seek to phdr %u in '%s'\n",
                    (unsigned)i, path);
            fclose(fp);
            return false;
        }
        uint8_t phdr_raw[sizeof(Elf32_Phdr)];
        if (fread(phdr_raw, 1u, sizeof(phdr_raw), fp) != sizeof(phdr_raw)) {
            fprintf(stderr, "[emu] ERROR: failed to read phdr %u in '%s'\n",
                    (unsigned)i, path);
            fclose(fp);
            return false;
        }

        Elf32_Phdr ph;
        decode_phdr(phdr_raw, &ph);
        if (ph.p_type != PT_LOAD) {
            continue;
        }
        if (ph.p_filesz > ph.p_memsz) {
            fprintf(stderr, "[emu] ERROR: '%s' PT_LOAD[%u] has p_filesz (%" PRIu32
                    ") > p_memsz (%" PRIu32 ")\n",
                    path, (unsigned)i, ph.p_filesz, ph.p_memsz);
            fclose(fp);
            return false;
        }
        if (ph.p_memsz == 0u) {
            continue;
        }

        uint64_t seg_file_end = (uint64_t)ph.p_offset + (uint64_t)ph.p_filesz;
        if (seg_file_end > file_size) {
            fprintf(stderr, "[emu] ERROR: '%s' PT_LOAD[%u] exceeds file bounds\n",
                    path, (unsigned)i);
            fclose(fp);
            return false;
        }

        uint64_t seg_start = (uint64_t)ph.p_paddr;
        uint64_t seg_end   = seg_start + (uint64_t)ph.p_memsz;
        if (seg_start < ram_start || seg_end > ram_end) {
            fprintf(stderr, "[emu] ERROR: '%s' PT_LOAD[%u] [0x%08" PRIx64
                    ", 0x%08" PRIx64 ") outside Kernel RAM [0x%08" PRIx64
                    ", 0x%08" PRIx64 ")\n",
                    path, (unsigned)i, seg_start, seg_end, ram_start, ram_end);
            fclose(fp);
            return false;
        }

        size_t ram_off = (size_t)(seg_start - ram_start);
        if (ph.p_filesz > 0u) {
            if (fseek(fp, (long)ph.p_offset, SEEK_SET) != 0 ||
                fread(bus->ram + ram_off, 1u, ph.p_filesz, fp) != ph.p_filesz) {
                fprintf(stderr, "[emu] ERROR: failed to load PT_LOAD[%u] from '%s'\n",
                        (unsigned)i, path);
                fclose(fp);
                return false;
            }
        }
        if (ph.p_memsz > ph.p_filesz) {
            memset(bus->ram + ram_off + ph.p_filesz, 0,
                   (size_t)(ph.p_memsz - ph.p_filesz));
        }
        loaded_segments++;
    }

    fclose(fp);

    if (loaded_segments == 0u) {
        fprintf(stderr, "[emu] ERROR: '%s' contains no loadable PT_LOAD segments\n",
                path);
        return false;
    }

    if ((ehdr.e_entry & 3u) != 0u) {
        fprintf(stderr, "[emu] ERROR: '%s' entry point 0x%08" PRIx32
                " is not 4-byte aligned\n", path, ehdr.e_entry);
        return false;
    }
    uint64_t entry64 = (uint64_t)ehdr.e_entry;
    if (entry64 < ram_start || entry64 + 4u > ram_end) {
        fprintf(stderr, "[emu] ERROR: '%s' entry point 0x%08" PRIx32
                " is outside Kernel RAM\n", path, ehdr.e_entry);
        return false;
    }

    *entry_out = ehdr.e_entry;
    return true;
}
