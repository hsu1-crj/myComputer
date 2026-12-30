/*
 * elf_load.c - Minimal, strictly validated ELF32 loader for U-mode apps.
 *
 * Reuses common/elf32.h. Validates ELF header, program headers, segment
 * bounds/overlap (strictly within User RAM [0x8040_0000, 0x8100_0000)), and
 * entry point before writing anything into User RAM.
 */
#include "kernel.h"

#include "elf32.h"
#include "libc.h"

int elf32_load_user(const uint8_t *image, uint32_t image_size, uint32_t *out_entry) {
    if (image == NULL || out_entry == NULL || image_size < (uint32_t)sizeof(Elf32_Ehdr)) {
        printf("[kernel] elf_load: image too small (%u B)\n", (unsigned)image_size);
        return -EINVAL;
    }

    Elf32_Ehdr ehdr;
    memcpy(&ehdr, image, sizeof(ehdr));

    if (ehdr.e_ident[EI_MAG0] != ELFMAG0 ||
        ehdr.e_ident[EI_MAG1] != ELFMAG1 ||
        ehdr.e_ident[EI_MAG2] != ELFMAG2 ||
        ehdr.e_ident[EI_MAG3] != ELFMAG3 ||
        ehdr.e_ident[EI_CLASS] != ELFCLASS32 ||
        ehdr.e_ident[EI_DATA] != ELFDATA2LSB ||
        ehdr.e_ident[EI_VERSION] != EV_CURRENT ||
        ehdr.e_type != ET_EXEC ||
        ehdr.e_machine != EM_RISCV ||
        ehdr.e_version != EV_CURRENT) {
        printf("[kernel] elf_load: invalid ELF32 RV32 executable header\n");
        return -EINVAL;
    }

    if (ehdr.e_phnum == 0u || ehdr.e_phentsize != (uint16_t)sizeof(Elf32_Phdr)) {
        printf("[kernel] elf_load: invalid program header table\n");
        return -EINVAL;
    }

    uint32_t pht_size = (uint32_t)ehdr.e_phnum * (uint32_t)sizeof(Elf32_Phdr);
    if (ehdr.e_phoff > image_size || pht_size > image_size - ehdr.e_phoff) {
        printf("[kernel] elf_load: program headers out of file bounds\n");
        return -EINVAL;
    }

    if ((ehdr.e_entry & 3u) != 0u ||
        ehdr.e_entry < USER_RAM_BASE ||
        ehdr.e_entry >= USER_RAM_END) {
        printf("[kernel] elf_load: invalid entry 0x%08x\n", (unsigned)ehdr.e_entry);
        return -EFAULT;
    }

    /* Pass 1: validate all PT_LOAD segments before touching User RAM. */
    uint32_t load_count = 0u;
    int entry_valid = 0;

    for (uint32_t i = 0u; i < (uint32_t)ehdr.e_phnum; i++) {
        Elf32_Phdr ph;
        memcpy(&ph, image + ehdr.e_phoff + i * (uint32_t)sizeof(Elf32_Phdr), sizeof(ph));
        if (ph.p_type != PT_LOAD) {
            continue;
        }
        load_count++;

        if (ph.p_filesz > ph.p_memsz) {
            printf("[kernel] elf_load: segment %u filesz > memsz\n", (unsigned)i);
            return -EINVAL;
        }
        if (ph.p_offset > image_size || ph.p_filesz > image_size - ph.p_offset) {
            printf("[kernel] elf_load: segment %u exceeds file bounds\n", (unsigned)i);
            return -EINVAL;
        }
        if (ph.p_vaddr < USER_RAM_BASE ||
            ph.p_vaddr >= USER_RAM_END ||
            ph.p_memsz > USER_RAM_END - ph.p_vaddr) {
            printf("[kernel] elf_load: segment %u [0x%08x +%u] outside User RAM\n",
                   (unsigned)i, (unsigned)ph.p_vaddr, (unsigned)ph.p_memsz);
            return -EFAULT;
        }

        /* Check against earlier PT_LOAD segments for virtual-address overlap. */
        if (ph.p_memsz > 0u) {
            uint32_t a0 = ph.p_vaddr;
            uint32_t a1 = ph.p_vaddr + ph.p_memsz;
            for (uint32_t j = 0u; j < i; j++) {
                Elf32_Phdr prev;
                memcpy(&prev, image + ehdr.e_phoff + j * (uint32_t)sizeof(Elf32_Phdr),
                       sizeof(prev));
                if (prev.p_type != PT_LOAD || prev.p_memsz == 0u) {
                    continue;
                }
                uint32_t b0 = prev.p_vaddr;
                uint32_t b1 = prev.p_vaddr + prev.p_memsz;
                if (a0 < b1 && b0 < a1) {
                    printf("[kernel] elf_load: overlapping PT_LOAD segments %u and %u\n",
                           (unsigned)j, (unsigned)i);
                    return -EINVAL;
                }
            }
        }

        if (ehdr.e_entry >= ph.p_vaddr &&
            ph.p_memsz >= 4u &&
            (ehdr.e_entry - ph.p_vaddr) <= ph.p_memsz - 4u) {
            entry_valid = 1;
        }
    }

    if (load_count == 0u || !entry_valid) {
        printf("[kernel] elf_load: no valid PT_LOAD covering entry 0x%08x\n",
               (unsigned)ehdr.e_entry);
        return -EINVAL;
    }

    /* Pass 2: copy initialized bytes and zero BSS tail [filesz, memsz). */
    for (uint32_t i = 0u; i < (uint32_t)ehdr.e_phnum; i++) {
        Elf32_Phdr ph;
        memcpy(&ph, image + ehdr.e_phoff + i * (uint32_t)sizeof(Elf32_Phdr), sizeof(ph));
        if (ph.p_type != PT_LOAD || ph.p_memsz == 0u) {
            continue;
        }
        if (ph.p_filesz > 0u) {
            memcpy((void *)(uintptr_t)ph.p_vaddr, image + ph.p_offset, ph.p_filesz);
        }
        if (ph.p_memsz > ph.p_filesz) {
            memset((void *)(uintptr_t)(ph.p_vaddr + ph.p_filesz), 0, ph.p_memsz - ph.p_filesz);
        }
    }

    *out_entry = ehdr.e_entry;
    return SYS_OK;
}
