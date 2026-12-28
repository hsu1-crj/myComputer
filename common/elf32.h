/*
 * elf32.h - minimal ELF32 definitions (little-endian RISC-V executables).
 * Shared by emu/loader.c and the guest kernel ELF loader. Only PT_LOAD
 * segments are consumed.
 */
#ifndef COMMON_ELF32_H
#define COMMON_ELF32_H

#include <stdint.h>

#define EI_NIDENT   16

/* e_ident indices */
#define EI_MAG0     0
#define EI_MAG1     1
#define EI_MAG2     2
#define EI_MAG3     3
#define EI_CLASS    4
#define EI_DATA     5
#define EI_VERSION  6

#define ELFMAG0     0x7F
#define ELFMAG1     'E'
#define ELFMAG2     'L'
#define ELFMAG3     'F'
/* First 4 bytes of a file read as a little-endian uint32_t. */
#define ELF_MAGIC   0x464C457Fu

#define ELFCLASS32  1
#define ELFDATA2LSB 1
#define EV_CURRENT  1
#define ET_EXEC     2
#define EM_RISCV    243

#define PT_NULL     0
#define PT_LOAD     1

#define PF_X        0x1
#define PF_W        0x2
#define PF_R        0x4

typedef struct {
    uint8_t  e_ident[EI_NIDENT];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} Elf32_Ehdr;

typedef struct {
    uint32_t p_type;
    uint32_t p_offset;
    uint32_t p_vaddr;
    uint32_t p_paddr;
    uint32_t p_filesz;
    uint32_t p_memsz;
    uint32_t p_flags;
    uint32_t p_align;
} Elf32_Phdr;

_Static_assert(sizeof(Elf32_Ehdr) == 52, "Elf32_Ehdr must be 52 bytes");
_Static_assert(sizeof(Elf32_Phdr) == 32, "Elf32_Phdr must be 32 bytes");

#endif /* COMMON_ELF32_H */
