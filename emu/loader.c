/*
 * loader.c - Pure C11 ELF32 loader (common/elf32.h) and dynamic RomFS
 *            assembler (common/romfs.h).
 *
 * Zero POSIX-only APIs; all files opened in binary mode ("rb").
 */
#include "loader.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "elf32.h"
#include "mmio.h"
#include "romfs.h"

static uint16_t decode_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t decode_u32_le(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static void encode_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint64_t align_up_u64(uint64_t val, uint64_t align) {
    uint64_t rem = val % align;
    return (rem == 0u) ? val : (val + (align - rem));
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

    const uint64_t kram_start = (uint64_t)KERNEL_RAM_BASE;
    const uint64_t kram_end   = kram_start + (uint64_t)KERNEL_RAM_SIZE;
    const uint64_t uram_start = (uint64_t)USER_RAM_BASE;
    const uint64_t uram_end   = uram_start + (uint64_t)USER_RAM_SIZE;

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
        uint8_t *dst_buf = NULL;
        size_t   dst_off = 0u;

        if (seg_start >= kram_start && seg_end <= kram_end) {
            dst_buf = bus->kram;
            dst_off = (size_t)(seg_start - kram_start);
        } else if (seg_start >= uram_start && seg_end <= uram_end) {
            dst_buf = bus->uram;
            dst_off = (size_t)(seg_start - uram_start);
        } else {
            fprintf(stderr, "[emu] ERROR: '%s' PT_LOAD[%u] [0x%08" PRIx64
                    ", 0x%08" PRIx64 ") outside Kernel/User RAM\n",
                    path, (unsigned)i, seg_start, seg_end);
            fclose(fp);
            return false;
        }

        if (ph.p_filesz > 0u) {
            if (fseek(fp, (long)ph.p_offset, SEEK_SET) != 0 ||
                fread(dst_buf + dst_off, 1u, ph.p_filesz, fp) != ph.p_filesz) {
                fprintf(stderr, "[emu] ERROR: failed to load PT_LOAD[%u] from '%s'\n",
                        (unsigned)i, path);
                fclose(fp);
                return false;
            }
        }
        if (ph.p_memsz > ph.p_filesz) {
            memset(dst_buf + dst_off + ph.p_filesz, 0,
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
    bool entry_in_kram = (entry64 >= kram_start && entry64 + 4u <= kram_end);
    bool entry_in_uram = (entry64 >= uram_start && entry64 + 4u <= uram_end);
    if (!entry_in_kram && !entry_in_uram) {
        fprintf(stderr, "[emu] ERROR: '%s' entry point 0x%08" PRIx32
                " is outside Kernel/User RAM\n", path, ehdr.e_entry);
        return false;
    }

    *entry_out = ehdr.e_entry;
    return true;
}

/* ------------------------------------------------------------------ */
/* Dynamic RomFS assembly                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    char        name[ROMFS_NAME_MAX];
    const char *path;
    uint32_t    offset;
    uint32_t    size;
} RomfsItem;

static bool parse_romfs_spec(const char *spec, RomfsItem *item) {
    if (spec == NULL || spec[0] == '\0') {
        fprintf(stderr, "[emu] ERROR: empty -r RomFS specification\n");
        return false;
    }

    const char *eq = strchr(spec, '=');
    const char *name_begin = NULL;
    size_t name_len = 0u;
    const char *path = NULL;

    if (eq != NULL) {
        name_begin = spec;
        name_len = (size_t)(eq - spec);
        path = eq + 1;
        if (path[0] == '\0') {
            fprintf(stderr, "[emu] ERROR: missing path in -r '%s'\n", spec);
            return false;
        }
    } else {
        path = spec;
        /* Derive basename recognizing both POSIX '/' and Windows '\\'. */
        const char *base = path;
        for (const char *p = path; *p != '\0'; p++) {
            if (*p == '/' || *p == '\\') {
                base = p + 1;
            }
        }
        name_begin = base;
        name_len = strlen(base);
    }

    if (name_len == 0u) {
        fprintf(stderr, "[emu] ERROR: empty RomFS entry name in -r '%s'\n", spec);
        return false;
    }
    if (name_len >= ROMFS_NAME_MAX) {
        fprintf(stderr, "[emu] ERROR: RomFS entry name '%.*s' exceeds %u chars\n",
                (int)name_len, name_begin, (unsigned)(ROMFS_NAME_MAX - 1u));
        return false;
    }

    memset(item->name, 0, sizeof(item->name));
    memcpy(item->name, name_begin, name_len);
    item->path = path;
    item->offset = 0u;
    item->size = 0u;
    return true;
}

bool loader_build_romfs(Bus *bus, const char *const *specs, size_t count) {
    RomfsItem *items = NULL;
    if (count > 0u) {
        items = (RomfsItem *)calloc(count, sizeof(RomfsItem));
        if (items == NULL) {
            fprintf(stderr, "[emu] ERROR: out of memory preparing RomFS table\n");
            return false;
        }
    }

    /* Phase 1: parse specs, validate names/uniqueness, measure file sizes. */
    uint64_t table_bytes = (uint64_t)sizeof(romfs_header_t) +
                           (uint64_t)count * (uint64_t)sizeof(romfs_entry_t);
    uint64_t cur_off = align_up_u64(table_bytes, ROMFS_ALIGN);
    if (cur_off > (uint64_t)ROMFS_MAX_SIZE) {
        fprintf(stderr, "[emu] ERROR: RomFS directory table exceeds %u bytes\n",
                (unsigned)ROMFS_MAX_SIZE);
        free(items);
        return false;
    }

    for (size_t i = 0u; i < count; i++) {
        if (!parse_romfs_spec(specs[i], &items[i])) {
            free(items);
            return false;
        }
        for (size_t j = 0u; j < i; j++) {
            if (strcmp(items[i].name, items[j].name) == 0) {
                fprintf(stderr, "[emu] ERROR: duplicate RomFS entry name '%s'\n",
                        items[i].name);
                free(items);
                return false;
            }
        }

        FILE *fp = fopen(items[i].path, "rb");
        if (fp == NULL) {
            fprintf(stderr, "[emu] ERROR: cannot open RomFS file '%s'\n",
                    items[i].path);
            free(items);
            return false;
        }
        if (fseek(fp, 0, SEEK_END) != 0) {
            fprintf(stderr, "[emu] ERROR: cannot seek RomFS file '%s'\n",
                    items[i].path);
            fclose(fp);
            free(items);
            return false;
        }
        long raw_sz = ftell(fp);
        fclose(fp);
        if (raw_sz < 0) {
            fprintf(stderr, "[emu] ERROR: cannot determine size of RomFS file '%s'\n",
                    items[i].path);
            free(items);
            return false;
        }

        uint64_t fsz = (uint64_t)raw_sz;
        if (fsz > (uint64_t)ROMFS_MAX_SIZE ||
            cur_off + fsz > (uint64_t)ROMFS_MAX_SIZE) {
            fprintf(stderr, "[emu] ERROR: RomFS exceeds max size (%u bytes) adding '%s'\n",
                    (unsigned)ROMFS_MAX_SIZE, items[i].path);
            free(items);
            return false;
        }

        items[i].offset = (uint32_t)cur_off;
        items[i].size = (uint32_t)fsz;
        cur_off = align_up_u64(cur_off + fsz, ROMFS_ALIGN);
        if (cur_off > (uint64_t)ROMFS_MAX_SIZE) {
            fprintf(stderr, "[emu] ERROR: aligned RomFS exceeds max size (%u bytes)\n",
                    (unsigned)ROMFS_MAX_SIZE);
            free(items);
            return false;
        }
    }

    uint32_t total_size = (uint32_t)cur_off;
    uint8_t *buf = (uint8_t *)calloc(1u, (size_t)total_size);
    if (buf == NULL) {
        fprintf(stderr, "[emu] ERROR: failed to allocate %" PRIu32 " bytes for RomFS\n",
                total_size);
        free(items);
        return false;
    }

    /* Phase 2: serialize header and entries (little-endian). */
    encode_u32_le(buf + 0,  ROMFS_MAGIC);
    encode_u32_le(buf + 4,  ROMFS_VERSION);
    encode_u32_le(buf + 8,  (uint32_t)count);
    encode_u32_le(buf + 12, total_size);

    for (size_t i = 0u; i < count; i++) {
        uint8_t *ent = buf + sizeof(romfs_header_t) + i * sizeof(romfs_entry_t);
        memcpy(ent, items[i].name, ROMFS_NAME_MAX);
        encode_u32_le(ent + 32, items[i].offset);
        encode_u32_le(ent + 36, items[i].size);

        if (items[i].size > 0u) {
            FILE *fp = fopen(items[i].path, "rb");
            if (fp == NULL) {
                fprintf(stderr, "[emu] ERROR: cannot reopen RomFS file '%s'\n",
                        items[i].path);
                free(buf);
                free(items);
                return false;
            }
            size_t nread = fread(buf + items[i].offset, 1u, items[i].size, fp);
            fclose(fp);
            if (nread != (size_t)items[i].size) {
                fprintf(stderr, "[emu] ERROR: short read loading RomFS file '%s'\n",
                        items[i].path);
                free(buf);
                free(items);
                return false;
            }
        }
    }

    free(items);
    bus_set_romfs(bus, buf, total_size);
    return true;
}
