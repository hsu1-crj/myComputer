/*
 * kernel.h - Internal definitions for the MyComputer M3 Micro-OS (M-mode).
 *
 * Shared between guest/os/trap.S (under __ASSEMBLER__) and guest/os C files so
 * TrapFrame and MenuCtx offsets stay strictly in sync.
 */
#ifndef GUEST_OS_KERNEL_H
#define GUEST_OS_KERNEL_H

#include "mmio.h"
#include "syscall_nums.h"

/* ---- TrapFrame byte offsets (144 bytes total, 16-byte aligned) ---- */
#define TF_RA       0
#define TF_SP       4
#define TF_GP       8
#define TF_TP       12
#define TF_T0       16
#define TF_T1       20
#define TF_T2       24
#define TF_S0       28
#define TF_S1       32
#define TF_A0       36
#define TF_A1       40
#define TF_A2       44
#define TF_A3       48
#define TF_A4       52
#define TF_A5       56
#define TF_A6       60
#define TF_A7       64
#define TF_S2       68
#define TF_S3       72
#define TF_S4       76
#define TF_S5       80
#define TF_S6       84
#define TF_S7       88
#define TF_S8       92
#define TF_S9       96
#define TF_S10      100
#define TF_S11      104
#define TF_T3       108
#define TF_T4       112
#define TF_T5       116
#define TF_T6       120
#define TF_MEPC     124
#define TF_MSTATUS  128
#define TF_MCAUSE   132
#define TF_MTVAL    136
#define TF_SIZE     144

/* ---- MenuCtx byte offsets (56 bytes: ra, sp, s0..s11) ---- */
#define MCTX_RA     0
#define MCTX_SP     4
#define MCTX_S0     8
#define MCTX_S1     12
#define MCTX_S2     16
#define MCTX_S3     20
#define MCTX_S4     24
#define MCTX_S5     28
#define MCTX_S6     32
#define MCTX_S7     36
#define MCTX_S8     40
#define MCTX_S9     44
#define MCTX_S10    48
#define MCTX_S11    52
#define MCTX_SIZE   56

/* ---- CSR bit masks ---- */
#define MSTATUS_MIE_BIT     (1 << 3)
#define MSTATUS_MPIE_BIT    (1 << 7)
#define MSTATUS_MPP_SHIFT   11
#define MSTATUS_MPP_MASK    (3 << 11)
#define MIE_MTIE_BIT        (1 << 7)

#ifndef __ASSEMBLER__

#include <stdint.h>

#include "romfs.h"

/* ---- Exception / interrupt cause codes ---- */
#define CAUSE_IRQ_FLAG              0x80000000u
#define CAUSE_MTIMER_IRQ            0x80000007u

#define CAUSE_INSN_MISALIGNED       0u
#define CAUSE_INSN_ACCESS_FAULT     1u
#define CAUSE_ILLEGAL_INSN          2u
#define CAUSE_BREAKPOINT            3u
#define CAUSE_LOAD_MISALIGNED       4u
#define CAUSE_LOAD_ACCESS_FAULT     5u
#define CAUSE_STORE_MISALIGNED      6u
#define CAUSE_STORE_ACCESS_FAULT    7u
#define CAUSE_ECALL_UMODE           8u
#define CAUSE_ECALL_MMODE           11u

/* CLINT timer tick interval (retired mtime ticks per interrupt). */
#define CLINT_TICK_INTERVAL         500000u

typedef struct {
    uint32_t ra;
    uint32_t sp;
    uint32_t gp;
    uint32_t tp;
    uint32_t t0;
    uint32_t t1;
    uint32_t t2;
    uint32_t s0;
    uint32_t s1;
    uint32_t a0;
    uint32_t a1;
    uint32_t a2;
    uint32_t a3;
    uint32_t a4;
    uint32_t a5;
    uint32_t a6;
    uint32_t a7;
    uint32_t s2;
    uint32_t s3;
    uint32_t s4;
    uint32_t s5;
    uint32_t s6;
    uint32_t s7;
    uint32_t s8;
    uint32_t s9;
    uint32_t s10;
    uint32_t s11;
    uint32_t t3;
    uint32_t t4;
    uint32_t t5;
    uint32_t t6;
    uint32_t mepc;
    uint32_t mstatus;
    uint32_t mcause;
    uint32_t mtval;
    uint32_t _pad;
} TrapFrame;

_Static_assert(sizeof(TrapFrame) == TF_SIZE, "TrapFrame size must be 144 bytes");

typedef struct {
    uint32_t ra;
    uint32_t sp;
    uint32_t s0;
    uint32_t s1;
    uint32_t s2;
    uint32_t s3;
    uint32_t s4;
    uint32_t s5;
    uint32_t s6;
    uint32_t s7;
    uint32_t s8;
    uint32_t s9;
    uint32_t s10;
    uint32_t s11;
} MenuCtx;

_Static_assert(sizeof(MenuCtx) == MCTX_SIZE, "MenuCtx size must be 56 bytes");

typedef struct {
    int      valid;
    int      faulted;
    int      load_failed;
    int      exit_code;
    uint32_t mcause;
    uint32_t mepc;
    uint32_t mtval;
    char     app_name[ROMFS_NAME_MAX];
} AppResult;

/* ---- Global kernel state ---- */
extern MenuCtx           g_menu_ctx;
extern volatile uint32_t g_timer_ticks;
extern volatile uint32_t g_mmode_probe_pc;
extern volatile uint32_t g_mmode_probe_faulted;
extern AppResult         g_last_app_result;

/* ---- CSR inline helpers ---- */
static inline uint32_t csr_read_misa(void) {
    uint32_t v;
    __asm__ volatile("csrr %0, misa" : "=r"(v));
    return v;
}

static inline uint32_t csr_read_mhartid(void) {
    uint32_t v;
    __asm__ volatile("csrr %0, mhartid" : "=r"(v));
    return v;
}

static inline uint32_t csr_read_mtvec(void) {
    uint32_t v;
    __asm__ volatile("csrr %0, mtvec" : "=r"(v));
    return v;
}

static inline void csr_write_mtvec(uint32_t v) {
    __asm__ volatile("csrw mtvec, %0" : : "r"(v) : "memory");
}

static inline void csr_write_mscratch(uint32_t v) {
    __asm__ volatile("csrw mscratch, %0" : : "r"(v) : "memory");
}

static inline void csr_set_mie(uint32_t bits) {
    __asm__ volatile("csrs mie, %0" : : "r"(bits) : "memory");
}

static inline void csr_set_mstatus(uint32_t bits) {
    __asm__ volatile("csrs mstatus, %0" : : "r"(bits) : "memory");
}

static inline void csr_clear_mstatus(uint32_t bits) {
    __asm__ volatile("csrc mstatus, %0" : : "r"(bits) : "memory");
}

static inline uint32_t csr_read_mcycle(void) {
    uint32_t v;
    __asm__ volatile("csrr %0, mcycle" : "=r"(v));
    return v;
}

static inline uint32_t csr_read_mcycleh(void) {
    uint32_t v;
    __asm__ volatile("csrr %0, mcycleh" : "=r"(v));
    return v;
}

/* M5 emulator-maintained read-only counters (see emu/csr.h). */
#define CSR_MLOADS    0xB04u
#define CSR_MSTORES   0xB05u
#define CSR_MLOADSH   0xB84u
#define CSR_MSTORESH  0xB85u

static inline uint32_t csr_read_u32(uint32_t addr) {
    uint32_t v;
    __asm__ volatile("csrr %0, %1" : "=r"(v) : "i"(addr));
    return v;
}

static inline uint32_t csr_read_minstret(void) {
    uint32_t v;
    __asm__ volatile("csrr %0, minstret" : "=r"(v));
    return v;
}

static inline uint32_t csr_read_minstreth(void) {
    uint32_t v;
    __asm__ volatile("csrr %0, minstreth" : "=r"(v));
    return v;
}

/* ---- Assembly entry points (guest/os/trap.S) ---- */
void trap_entry(void);
int  enter_user_app(uint32_t entry_pc);
__attribute__((noreturn)) void kernel_return_to_menu(int status);
int  kernel_safe_read32(uint32_t addr, uint32_t *out);

/* ---- Trap & CLINT (guest/os/trap.c) ---- */
void        trap_init(void);
void        clint_init(void);
uint64_t    clint_read_mtime(void);
void        clint_set_mtimecmp(uint64_t val);
const char *trap_cause_name(uint32_t mcause);
void        trap_dispatch(TrapFrame *tf);

/* ---- Syscalls & pointer checks (guest/os/syscall.c) ---- */
int32_t check_user_rw(uint32_t addr, uint32_t len, uint32_t align);
int32_t check_user_ro(uint32_t addr, uint32_t len);
int32_t check_user_cstr(uint32_t addr, uint32_t max_len);
int32_t syscall_dispatch(TrapFrame *tf);

/* ---- RomFS (guest/os/romfs.c) ---- */
int                  romfs_init(void);
int                  romfs_is_valid(void);
uint32_t             romfs_valid_size(void);
uint32_t             romfs_count(void);
const romfs_entry_t *romfs_entry(uint32_t idx);
int                  romfs_find(const char *name, uint32_t *out_addr, uint32_t *out_size);

/* ---- ELF32 loader (guest/os/elf_load.c) ---- */
int elf32_load_user(const uint8_t *image, uint32_t image_size, uint32_t *out_entry);

#endif /* __ASSEMBLER__ */

#endif /* GUEST_OS_KERNEL_H */
