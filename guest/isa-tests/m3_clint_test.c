/*
 * m3_clint_test.c - Focused M3 bare-metal unit tests for CLINT, CSRs, Zicsr
 * side-effect rules, M/U timer interrupt masking, mret transitions, and bus
 * M/U R/W/X + alignment-before-permission ordering.
 *
 * Linked at 0x8000_0000 (link_kernel.ld). Exits via MMIO_HALT (0 = PASS,
 * non-zero = failing check group).
 */
#include <stdint.h>

#include "libc.h"
#include "mmio.h"

#define MSTATUS_MIE_BIT     (1u << 3)
#define MSTATUS_MPIE_BIT    (1u << 7)
#define MSTATUS_MPP_SHIFT   11u
#define MSTATUS_MPP_MASK    (3u << 11)
#define MIE_MTIE_BIT        (1u << 7)
#define MIP_MTIP_BIT        (1u << 7)

#define CAUSE_MTIMER_IRQ    0x80000007u

/* Shared trap tracking state */
static volatile uint32_t g_trap_count;
static volatile uint32_t g_last_mcause;
static volatile uint32_t g_last_mepc;
static volatile uint32_t g_last_mtval;
static volatile uint32_t g_last_mstatus;
static volatile uint32_t g_timer_irqs;
static volatile uint32_t g_timer_step;
static volatile uint32_t g_resume_pc; /* if non-zero, trap handler sets mepc = g_resume_pc */
static volatile uint32_t g_force_mmode_on_return;

static uint64_t read_mtime(void) {
    volatile uint32_t *lo = (volatile uint32_t *)(uintptr_t)CLINT_MTIME_LO;
    volatile uint32_t *hi = (volatile uint32_t *)(uintptr_t)CLINT_MTIME_HI;
    uint32_t h1, l, h2;
    do {
        h1 = *hi;
        l  = *lo;
        h2 = *hi;
    } while (h1 != h2);
    return ((uint64_t)h1 << 32) | (uint64_t)l;
}

static uint64_t read_mtimecmp(void) {
    uint32_t lo = *(volatile uint32_t *)(uintptr_t)CLINT_MTIMECMP_LO;
    uint32_t hi = *(volatile uint32_t *)(uintptr_t)CLINT_MTIMECMP_HI;
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

static void write_mtimecmp(uint64_t val) {
    volatile uint32_t *lo = (volatile uint32_t *)(uintptr_t)CLINT_MTIMECMP_LO;
    volatile uint32_t *hi = (volatile uint32_t *)(uintptr_t)CLINT_MTIMECMP_HI;
    *lo = 0xFFFFFFFFu;
    *hi = (uint32_t)(val >> 32);
    *lo = (uint32_t)(val & 0xFFFFFFFFu);
}

static void fail_halt(uint32_t code, const char *msg) {
    printf("[m3_clint_test] FAIL (%u): %s (mcause=0x%08x mepc=0x%08x mtval=0x%08x)\n",
           (unsigned)code, msg,
           (unsigned)g_last_mcause, (unsigned)g_last_mepc, (unsigned)g_last_mtval);
    *(volatile uint32_t *)(uintptr_t)MMIO_HALT = (code & 0xFFu) ? (code & 0xFFu) : 0xFFu;
    for (;;) {
    }
}

void m3_unit_trap_c(void) {
    uint32_t mcause, mepc, mtval, mstatus;
    __asm__ volatile("csrr %0, mcause"  : "=r"(mcause));
    __asm__ volatile("csrr %0, mepc"    : "=r"(mepc));
    __asm__ volatile("csrr %0, mtval"   : "=r"(mtval));
    __asm__ volatile("csrr %0, mstatus" : "=r"(mstatus));

    g_trap_count++;
    g_last_mcause  = mcause;
    g_last_mepc    = mepc;
    g_last_mtval   = mtval;
    g_last_mstatus = mstatus;

    if (mcause == CAUSE_MTIMER_IRQ) {
        g_timer_irqs++;
        if (g_timer_step > 0u) {
            write_mtimecmp(read_mtime() + (uint64_t)g_timer_step);
        } else {
            write_mtimecmp(0xFFFFFFFFFFFFFFFFull);
        }
        /* Signal U-mode flag at USER_RAM_BASE + 0x1004 as well */
        *(volatile uint32_t *)(uintptr_t)(USER_RAM_BASE + 0x1004u) = g_timer_irqs;
        return;
    }

    if (g_force_mmode_on_return) {
        mstatus |= MSTATUS_MPP_MASK;
        __asm__ volatile("csrw mstatus, %0" : : "r"(mstatus));
    }
    if (g_resume_pc != 0u) {
        __asm__ volatile("csrw mepc, %0" : : "r"(g_resume_pc));
    } else {
        uint32_t next_pc = mepc + 4u;
        __asm__ volatile("csrw mepc, %0" : : "r"(next_pc));
    }
}

void m3_unit_trap_entry(void);
__asm__(
    ".section .text\n"
    ".option norelax\n"
    ".align 2\n"
    ".globl m3_unit_trap_entry\n"
    ".type m3_unit_trap_entry, @function\n"
    "m3_unit_trap_entry:\n"
    "    addi sp, sp, -80\n"
    "    sw   ra,  0(sp)\n"
    "    sw   t0,  4(sp)\n"
    "    sw   t1,  8(sp)\n"
    "    sw   t2, 12(sp)\n"
    "    sw   t3, 16(sp)\n"
    "    sw   t4, 20(sp)\n"
    "    sw   t5, 24(sp)\n"
    "    sw   t6, 28(sp)\n"
    "    sw   a0, 32(sp)\n"
    "    sw   a1, 36(sp)\n"
    "    sw   a2, 40(sp)\n"
    "    sw   a3, 44(sp)\n"
    "    sw   a4, 48(sp)\n"
    "    sw   a5, 52(sp)\n"
    "    sw   a6, 56(sp)\n"
    "    sw   a7, 60(sp)\n"
    "    call m3_unit_trap_c\n"
    "    lw   ra,  0(sp)\n"
    "    lw   t0,  4(sp)\n"
    "    lw   t1,  8(sp)\n"
    "    lw   t2, 12(sp)\n"
    "    lw   t3, 16(sp)\n"
    "    lw   t4, 20(sp)\n"
    "    lw   t5, 24(sp)\n"
    "    lw   t6, 28(sp)\n"
    "    lw   a0, 32(sp)\n"
    "    lw   a1, 36(sp)\n"
    "    lw   a2, 40(sp)\n"
    "    lw   a3, 44(sp)\n"
    "    lw   a4, 48(sp)\n"
    "    lw   a5, 52(sp)\n"
    "    lw   a6, 56(sp)\n"
    "    lw   a7, 60(sp)\n"
    "    addi sp, sp, 80\n"
    "    mret\n"
    ".size m3_unit_trap_entry, . - m3_unit_trap_entry\n");

/* Helper to jump into U-mode at target_pc (with specified MPIE: 0 or 1) and
 * land back at the return label when the U-mode snippet traps back to M-mode. */
uint32_t run_umode_snippet(uint32_t target_pc, uint32_t set_mpie);
__asm__(
    ".section .text\n"
    ".option norelax\n"
    ".align 2\n"
    ".globl run_umode_snippet\n"
    ".type run_umode_snippet, @function\n"
    "run_umode_snippet:\n"
    "    addi sp, sp, -16\n"
    "    sw   ra, 12(sp)\n"
    "    sw   s0,  8(sp)\n"
    "    la   t0, .Lumode_return\n"
    "    la   t1, g_resume_pc\n"
    "    sw   t0, 0(t1)\n"
    "    li   t0, 1\n"
    "    la   t1, g_force_mmode_on_return\n"
    "    sw   t0, 0(t1)\n"
    "    csrw mepc, a0\n"
    "    /* MPP = 0 (U-mode), MIE = 0, MPIE = (a1 != 0) */\n"
    "    li   t0, 0x1888\n"
    "    csrc mstatus, t0\n"
    "    beqz a1, 1f\n"
    "    li   t0, 0x80\n"
    "    csrs mstatus, t0\n"
    "1:  mret\n"
    ".Lumode_return:\n"
    "    la   t1, g_resume_pc\n"
    "    sw   zero, 0(t1)\n"
    "    la   t1, g_force_mmode_on_return\n"
    "    sw   zero, 0(t1)\n"
    "    li   a0, 0\n"
    "    lw   s0,  8(sp)\n"
    "    lw   ra, 12(sp)\n"
    "    addi sp, sp, 16\n"
    "    ret\n"
    ".size run_umode_snippet, . - run_umode_snippet\n");

int main(void) {
    printf("[m3_clint_test] Starting M3 bare-metal CLINT / CSR / M-U isolation unit tests...\n");

    uint32_t vec = (uint32_t)(uintptr_t)&m3_unit_trap_entry;
    /* Verify mtvec WARL clears low 2 bits (Direct mode only) */
    __asm__ volatile("csrw mtvec, %0" : : "r"(vec | 3u));
    uint32_t mtvec_rb = 0u;
    __asm__ volatile("csrr %0, mtvec" : "=r"(mtvec_rb));
    if (mtvec_rb != vec) {
        fail_halt(1, "mtvec bits [1:0] not cleared to Direct mode");
    }

    /* 1. CSR identity, WARL, and Zicsr side-effect checks */
    uint32_t misa = 0u, mhartid = 99u;
    __asm__ volatile("csrr %0, misa" : "=r"(misa));
    if (misa != 0x40101100u) {
        fail_halt(2, "misa != 0x40101100");
    }
    __asm__ volatile("csrw misa, zero");
    __asm__ volatile("csrr %0, misa" : "=r"(misa));
    if (misa != 0x40101100u) {
        fail_halt(3, "misa WARL write should be ignored");
    }

    /* csrrs with rs1==x0 on RO mhartid must NOT trap */
    g_trap_count = 0u;
    __asm__ volatile("csrrs %0, mhartid, x0" : "=r"(mhartid));
    if (g_trap_count != 0u || mhartid != 0u) {
        fail_halt(4, "csrrs mhartid, x0 trapped or nonzero");
    }

    /* csrrw with rd==x0 on RO mhartid MUST trap (Illegal Instruction mcause=2) */
    g_trap_count = 0u;
    __asm__ volatile("csrrw x0, mhartid, x0");
    if (g_trap_count != 1u || g_last_mcause != 2u || g_last_mtval == 0u) {
        fail_halt(5, "csrrw x0, mhartid, x0 did not raise mcause=2 with mtval=insn");
    }

    /* mstatus.MPP WARL: writing S-mode (1) or reserved (2) must not stick as 1 or 2 */
    __asm__ volatile("csrw mstatus, %0" : : "r"(1u << MSTATUS_MPP_SHIFT));
    uint32_t mst = 0u;
    __asm__ volatile("csrr %0, mstatus" : "=r"(mst));
    uint32_t mpp = (mst & MSTATUS_MPP_MASK) >> MSTATUS_MPP_SHIFT;
    if (mpp != 0u && mpp != 3u) {
        fail_halt(6, "mstatus.MPP accepted unsupported privilege mode 1");
    }
    __asm__ volatile("csrw mstatus, %0" : : "r"(3u << MSTATUS_MPP_SHIFT));
    __asm__ volatile("csrr %0, mstatus" : "=r"(mst));
    if (((mst & MSTATUS_MPP_MASK) >> MSTATUS_MPP_SHIFT) != 3u) {
        fail_halt(7, "mstatus.MPP=3 did not stick");
    }

    /* mepc low 2 bits cleared */
    __asm__ volatile("csrw mepc, %0" : : "r"(0x80000103u));
    uint32_t mepc_rb = 0u;
    __asm__ volatile("csrr %0, mepc" : "=r"(mepc_rb));
    if (mepc_rb != 0x80000100u) {
        fail_halt(8, "mepc bits [1:0] not cleared");
    }
    printf("[m3_clint_test] [1/5] CSR WARL & Zicsr side-effect checks OK\n");

    /* 2. CLINT reset, monotonic mtime, live mip.MTIP, width & alignment checks */
    if (read_mtimecmp() != 0xFFFFFFFFFFFFFFFFull) {
        fail_halt(10, "mtimecmp reset value != UINT64_MAX");
    }
    uint32_t mip_val = 0u;
    __asm__ volatile("csrr %0, mip" : "=r"(mip_val));
    if ((mip_val & MIP_MTIP_BIT) != 0u) {
        fail_halt(11, "mip.MTIP set at reset");
    }

    uint64_t mt1 = read_mtime();
    uint32_t cyc1 = 0u, ins1 = 0u;
    __asm__ volatile("csrr %0, mcycle" : "=r"(cyc1));
    __asm__ volatile("csrr %0, minstret" : "=r"(ins1));
    for (volatile int i = 0; i < 64; i++) {
    }
    uint64_t mt2 = read_mtime();
    uint32_t ins2 = 0u;
    __asm__ volatile("csrr %0, minstret" : "=r"(ins2));
    if (mt2 <= mt1 || ins2 <= ins1 || cyc1 == 0u) {
        fail_halt(12, "mtime / minstret / mcycle did not advance");
    }

    /* Writing MTIME_LO is ignored (RO) and must not fault */
    g_trap_count = 0u;
    *(volatile uint32_t *)(uintptr_t)CLINT_MTIME_LO = 0u;
    if (g_trap_count != 0u || read_mtime() < mt2) {
        fail_halt(13, "write to RO MTIME_LO faulted or corrupted mtime");
    }

    /* Live mip.MTIP assert & clear with interrupts disabled */
    write_mtimecmp(0u);
    __asm__ volatile("csrr %0, mip" : "=r"(mip_val));
    if ((mip_val & MIP_MTIP_BIT) == 0u) {
        fail_halt(14, "mip.MTIP did not assert when mtime >= mtimecmp");
    }
    write_mtimecmp(0xFFFFFFFFFFFFFFFFull);
    __asm__ volatile("csrr %0, mip" : "=r"(mip_val));
    if ((mip_val & MIP_MTIP_BIT) != 0u) {
        fail_halt(15, "mip.MTIP did not clear when mtimecmp > mtime");
    }

    /* Undefined CLINT offset -> Load Access Fault (5) & Store Access Fault (7) */
    g_trap_count = 0u;
    (void)*(volatile uint32_t *)(uintptr_t)CLINT_BASE;
    if (g_trap_count != 1u || g_last_mcause != 5u || g_last_mtval != CLINT_BASE) {
        fail_halt(16, "CLINT undefined offset load did not raise mcause=5");
    }
    g_trap_count = 0u;
    *(volatile uint32_t *)(uintptr_t)CLINT_BASE = 1u;
    if (g_trap_count != 1u || g_last_mcause != 7u || g_last_mtval != CLINT_BASE) {
        fail_halt(17, "CLINT undefined offset store did not raise mcause=7");
    }

    /* Sub-word CLINT access -> Access Fault (5); misaligned lw -> Misaligned (4) */
    g_trap_count = 0u;
    __asm__ volatile(
        "li t0, %0\n\t"
        "lhu t1, 0(t0)\n\t"
        :
        : "i"(CLINT_MTIMECMP_LO)
        : "t0", "t1", "memory");
    if (g_trap_count != 1u || g_last_mcause != 5u || g_last_mtval != CLINT_MTIMECMP_LO) {
        fail_halt(18, "CLINT halfword load did not raise mcause=5");
    }
    g_trap_count = 0u;
    __asm__ volatile(
        "li t0, %0\n\t"
        "lw t1, 2(t0)\n\t"
        :
        : "i"(CLINT_MTIMECMP_LO)
        : "t0", "t1", "memory");
    if (g_trap_count != 1u || g_last_mcause != 4u || g_last_mtval != (CLINT_MTIMECMP_LO + 2u)) {
        fail_halt(19, "CLINT misaligned lw did not check alignment (mcause=4) first");
    }
    printf("[m3_clint_test] [2/5] CLINT MMIO, live MTIP & alignment checks OK\n");

    /* 3. M-mode timer interrupt masking & multi-tick re-arming */
    g_timer_irqs = 0u;
    g_timer_step = 120u;
    __asm__ volatile("csrc mstatus, %0" : : "r"(MSTATUS_MIE_BIT));
    __asm__ volatile("csrs mie, %0" : : "r"(MIE_MTIE_BIT));
    write_mtimecmp(read_mtime() + 10u);
    for (volatile int i = 0; i < 100; i++) {
    }
    if (g_timer_irqs != 0u) {
        fail_halt(20, "M-mode timer IRQ fired while mstatus.MIE == 0");
    }

    /* Enabling mstatus.MIE must immediately deliver pending timer IRQ & re-arm */
    __asm__ volatile("csrs mstatus, %0" : : "r"(MSTATUS_MIE_BIT));
    uint32_t guard = 0u;
    while (g_timer_irqs < 3u && guard < 200000u) {
        guard++;
    }
    __asm__ volatile("csrc mstatus, %0" : : "r"(MSTATUS_MIE_BIT));
    write_mtimecmp(0xFFFFFFFFFFFFFFFFull);
    if (g_timer_irqs < 3u) {
        fail_halt(21, "M-mode timer IRQ did not fire/re-arm 3 times");
    }
    if (((g_last_mstatus & MSTATUS_MPP_MASK) >> MSTATUS_MPP_SHIFT) != 3u) {
        fail_halt(22, "M-mode timer IRQ did not record MPP=3");
    }
    printf("[m3_clint_test] [3/5] M-mode timer masking & 3x re-arming OK (irqs=%u)\n",
           (unsigned)g_timer_irqs);

    /* 4. U-mode timer interrupt with mstatus.MIE == 0 (MPIE == 0 before mret)!
     * Per RISC-V Privileged Spec, M-mode interrupts are ALWAYS globally enabled
     * when current privilege is U-mode, regardless of mstatus.MIE! */
    volatile uint32_t *ucode = (volatile uint32_t *)(uintptr_t)USER_RAM_BASE;
    volatile uint32_t *uflag = (volatile uint32_t *)(uintptr_t)(USER_RAM_BASE + 0x1004u);
    *uflag = 0u;
    /* Small U-mode program at 0x8040_0000:
     *   0x00: lui  t0, 0x80401       (0x804012b7)
     *   0x04: lw   t1, 4(t0)         (0x0042a303)
     *   0x08: beqz t1, -4 (. - 4)    (0xfe030ee3)
     *   0x0c: ecall                  (0x00000073)
     */
    ucode[0] = 0x804012b7u;
    ucode[1] = 0x0042a303u;
    ucode[2] = 0xfe030ee3u;
    ucode[3] = 0x00000073u;

    g_timer_irqs = 0u;
    g_timer_step = 0u; /* one-shot disarm on first U-mode timer IRQ */
    write_mtimecmp(read_mtime() + 80u);
    (void)run_umode_snippet(USER_RAM_BASE, 0u /* MPIE = 0 => MIE = 0 in U-mode! */);

    if (g_timer_irqs != 1u || *uflag != 1u) {
        fail_halt(30, "M-mode timer IRQ failed to fire in U-mode with mstatus.MIE=0");
    }
    if (g_last_mcause != 8u || g_last_mepc != (USER_RAM_BASE + 12u)) {
        fail_halt(31, "U-mode did not resume cleanly to ecall after timer IRQ");
    }
    printf("[m3_clint_test] [4/5] U-mode timer IRQ (with MIE=0) + mret + ecall OK\n");

    /* 5. U-mode bus R/W/X permissions & alignment-before-permission ordering */
    __asm__ volatile("csrc mie, %0" : : "r"(MIE_MTIE_BIT));

    /* 5a: Misaligned lw at Kernel RAM 0x8000_0002 in U-mode MUST raise mcause=4
     * (Load Address Misaligned), NOT mcause=5 (Load Access Fault)! */
    ucode[0] = 0x800002b7u; /* lui t0, 0x80000 */
    ucode[1] = 0x0022a303u; /* lw  t1, 2(t0)   */
    ucode[2] = 0x00000073u; /* ecall           */
    (void)run_umode_snippet(USER_RAM_BASE, 0u);
    if (g_last_mcause != 4u || g_last_mtval != (KERNEL_RAM_BASE + 2u)) {
        fail_halt(40, "U-mode misaligned kernel lw did not prioritize mcause=4 over 5");
    }

    /* 5b: Aligned U-mode load from CLINT (0x0200_BFF8) -> mcause=5 */
    ucode[0] = 0x0200c2b7u; /* lui t0, 0x0200c */
    ucode[1] = 0xff82a303u; /* lw  t1, -8(t0)  -> 0x0200BFF8 */
    ucode[2] = 0x00000073u;
    (void)run_umode_snippet(USER_RAM_BASE, 0u);
    if (g_last_mcause != 5u || g_last_mtval != CLINT_MTIME_LO) {
        fail_halt(41, "U-mode CLINT load did not raise mcause=5");
    }

    /* 5c: U-mode fetch from Framebuffer (0x2000_0000) -> mcause=1 */
    ucode[0] = 0x200002b7u; /* lui  t0, 0x20000 */
    ucode[1] = 0x00028067u; /* jalr x0, 0(t0)   */
    (void)run_umode_snippet(USER_RAM_BASE, 0u);
    if (g_last_mcause != 1u || g_last_mtval != FB_BASE) {
        fail_halt(42, "U-mode Framebuffer fetch did not raise mcause=1");
    }

    /* 5d: U-mode fetch from RomFS (0x8100_0000) -> mcause=1 */
    ucode[0] = 0x810002b7u; /* lui  t0, 0x81000 */
    ucode[1] = 0x00028067u; /* jalr x0, 0(t0)   */
    (void)run_umode_snippet(USER_RAM_BASE, 0u);
    if (g_last_mcause != 1u || g_last_mtval != ROMFS_BASE) {
        fail_halt(43, "U-mode RomFS fetch did not raise mcause=1");
    }

    /* 5e: U-mode load past 4 KB empty RomFS (0x8100_1000) -> mcause=5 */
    ucode[0] = 0x810012b7u; /* lui t0, 0x81001 */
    ucode[1] = 0x0002a303u; /* lw  t1, 0(t0)   */
    (void)run_umode_snippet(USER_RAM_BASE, 0u);
    if (g_last_mcause != 5u || g_last_mtval != (ROMFS_BASE + 0x1000u)) {
        fail_halt(44, "U-mode read past valid RomFS size did not raise mcause=5");
    }

    /* 5f: U-mode MRET (0x30200073) -> Illegal Instruction mcause=2 */
    ucode[0] = 0x30200073u; /* mret */
    (void)run_umode_snippet(USER_RAM_BASE, 0u);
    if (g_last_mcause != 2u || g_last_mtval != 0x30200073u) {
        fail_halt(45, "U-mode mret did not raise mcause=2");
    }

    /* 5g: U-mode WFI (0x10500073) -> Illegal Instruction mcause=2 */
    ucode[0] = 0x10500073u; /* wfi */
    (void)run_umode_snippet(USER_RAM_BASE, 0u);
    if (g_last_mcause != 2u || g_last_mtval != 0x10500073u) {
        fail_halt(46, "U-mode wfi did not raise mcause=2");
    }

    printf("[m3_clint_test] [5/5] U-mode bus R/W/X & alignment priority checks OK\n");
    printf("[m3_clint_test] ALL CHECKS PASSED (mtime_delta=%u, instret_delta=%u)\n",
           (unsigned)(mt2 - mt1), (unsigned)(ins2 - ins1));

    *(volatile uint32_t *)(uintptr_t)MMIO_HALT = 0u;
    for (;;) {
    }
}
