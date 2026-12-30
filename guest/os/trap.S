/*
 * trap.S - M/U dual-stack trap entry, unified menu trampoline, and safe M-mode probe.
 *
 * Strictly follows docs/syscall_abi.md §4 & §5:
 *   - While in U-mode: mscratch == active kernel stack base (g_menu_ctx.sp,
 *     strictly below run_user_app()'s frame so trap frames never clobber it).
 *   - While in M-mode: mscratch == 0.
 *   - trap_entry saves all 31 GPRs (including original sp) and trap CSRs into a
 *     144-byte TrapFrame, calls trap_dispatch(TrapFrame *tf), and on normal
 *     return restores CSRs, mscratch (sp + TF_SIZE if MPP==U, else 0),
 *     all 31 GPRs (with sp restored last), and executes mret.
 *   - enter_user_app / kernel_return_to_menu implement the unified menu
 *     trampoline with zero stack leakage across repeated app launches & faults.
 */
#include "kernel.h"

    .section .text, "ax", @progbits
    .option norelax

/* -------------------------------------------------------------------------- */
/* trap_entry: 4-byte aligned Direct-mode mtvec handler                       */
/* -------------------------------------------------------------------------- */
    .balign 4
    .global trap_entry
    .type   trap_entry, @function
trap_entry:
    csrrw   sp, mscratch, sp            /* swap sp <-> mscratch */
    bnez    sp, .Lfrom_user             /* nonzero => came from U-mode */

    /* Came from M-mode (mscratch was 0): restore kernel sp, leave mscratch=0 */
    csrrw   sp, mscratch, sp
    addi    sp, sp, -TF_SIZE
    sw      t0, TF_T0(sp)
    addi    t0, sp, TF_SIZE             /* original M-mode sp */
    sw      t0, TF_SP(sp)
    j       .Lsave_gprs

.Lfrom_user:
    /* sp = active kernel stack base (g_menu_ctx.sp), mscratch = original user sp */
    addi    sp, sp, -TF_SIZE
    sw      t0, TF_T0(sp)
    csrrw   t0, mscratch, zero          /* t0 = user sp; mscratch = 0 (now M-mode) */
    sw      t0, TF_SP(sp)

.Lsave_gprs:
    sw      ra,  TF_RA(sp)
    sw      gp,  TF_GP(sp)
    sw      tp,  TF_TP(sp)
    sw      t1,  TF_T1(sp)
    sw      t2,  TF_T2(sp)
    sw      s0,  TF_S0(sp)
    sw      s1,  TF_S1(sp)
    sw      a0,  TF_A0(sp)
    sw      a1,  TF_A1(sp)
    sw      a2,  TF_A2(sp)
    sw      a3,  TF_A3(sp)
    sw      a4,  TF_A4(sp)
    sw      a5,  TF_A5(sp)
    sw      a6,  TF_A6(sp)
    sw      a7,  TF_A7(sp)
    sw      s2,  TF_S2(sp)
    sw      s3,  TF_S3(sp)
    sw      s4,  TF_S4(sp)
    sw      s5,  TF_S5(sp)
    sw      s6,  TF_S6(sp)
    sw      s7,  TF_S7(sp)
    sw      s8,  TF_S8(sp)
    sw      s9,  TF_S9(sp)
    sw      s10, TF_S10(sp)
    sw      s11, TF_S11(sp)
    sw      t3,  TF_T3(sp)
    sw      t4,  TF_T4(sp)
    sw      t5,  TF_T5(sp)
    sw      t6,  TF_T6(sp)

    csrr    t0, mepc
    sw      t0, TF_MEPC(sp)
    csrr    t0, mstatus
    sw      t0, TF_MSTATUS(sp)
    csrr    t0, mcause
    sw      t0, TF_MCAUSE(sp)
    csrr    t0, mtval
    sw      t0, TF_MTVAL(sp)

    mv      a0, sp
    call    trap_dispatch

    /* Normal return path (MIE is 0 in saved mstatus until mret) */
    lw      t0, TF_MEPC(sp)
    csrw    mepc, t0
    lw      t0, TF_MSTATUS(sp)
    csrw    mstatus, t0

    /* Check target privilege MPP = mstatus[12:11] */
    srli    t1, t0, MSTATUS_MPP_SHIFT
    andi    t1, t1, 3
    bnez    t1, .Lret_mmode

    /* Returning to U-mode: re-arm mscratch = kernel stack base (sp + TF_SIZE) */
    addi    t1, sp, TF_SIZE
    csrw    mscratch, t1
    j       .Lrestore_gprs

.Lret_mmode:
    /* Returning to M-mode: keep mscratch = 0 */
    csrw    mscratch, zero

.Lrestore_gprs:
    lw      ra,  TF_RA(sp)
    lw      gp,  TF_GP(sp)
    lw      tp,  TF_TP(sp)
    lw      t0,  TF_T0(sp)
    lw      t1,  TF_T1(sp)
    lw      t2,  TF_T2(sp)
    lw      s0,  TF_S0(sp)
    lw      s1,  TF_S1(sp)
    lw      a0,  TF_A0(sp)
    lw      a1,  TF_A1(sp)
    lw      a2,  TF_A2(sp)
    lw      a3,  TF_A3(sp)
    lw      a4,  TF_A4(sp)
    lw      a5,  TF_A5(sp)
    lw      a6,  TF_A6(sp)
    lw      a7,  TF_A7(sp)
    lw      s2,  TF_S2(sp)
    lw      s3,  TF_S3(sp)
    lw      s4,  TF_S4(sp)
    lw      s5,  TF_S5(sp)
    lw      s6,  TF_S6(sp)
    lw      s7,  TF_S7(sp)
    lw      s8,  TF_S8(sp)
    lw      s9,  TF_S9(sp)
    lw      s10, TF_S10(sp)
    lw      s11, TF_S11(sp)
    lw      t3,  TF_T3(sp)
    lw      t4,  TF_T4(sp)
    lw      t5,  TF_T5(sp)
    lw      t6,  TF_T6(sp)
    lw      sp,  TF_SP(sp)              /* restore sp last */
    mret
    .size   trap_entry, . - trap_entry

/* -------------------------------------------------------------------------- */
/* int enter_user_app(uint32_t entry_pc)                                      */
/* -------------------------------------------------------------------------- */
    .global enter_user_app
    .type   enter_user_app, @function
enter_user_app:
    /* Disable M-mode interrupts before switching mscratch / saving context */
    csrci   mstatus, MSTATUS_MIE_BIT

    lla     t0, g_menu_ctx
    sw      ra,  MCTX_RA(t0)
    sw      sp,  MCTX_SP(t0)
    sw      s0,  MCTX_S0(t0)
    sw      s1,  MCTX_S1(t0)
    sw      s2,  MCTX_S2(t0)
    sw      s3,  MCTX_S3(t0)
    sw      s4,  MCTX_S4(t0)
    sw      s5,  MCTX_S5(t0)
    sw      s6,  MCTX_S6(t0)
    sw      s7,  MCTX_S7(t0)
    sw      s8,  MCTX_S8(t0)
    sw      s9,  MCTX_S9(t0)
    sw      s10, MCTX_S10(t0)
    sw      s11, MCTX_S11(t0)

    /* Prepare M -> U transition: MPP=0 (U), MPIE=1, MIE=0 */
    csrw    mepc, a0
    li      t0, MSTATUS_MPIE_BIT
    csrw    mstatus, t0

    /* Set mscratch to the saved kernel sp (strictly below run_user_app's frame) */
    csrw    mscratch, sp
    li      sp, USER_STACK_TOP

    /* Clear all remaining GPRs so no kernel state leaks to U-mode */
    mv      ra,  zero
    mv      gp,  zero
    mv      tp,  zero
    mv      t0,  zero
    mv      t1,  zero
    mv      t2,  zero
    mv      s0,  zero
    mv      s1,  zero
    mv      a0,  zero
    mv      a1,  zero
    mv      a2,  zero
    mv      a3,  zero
    mv      a4,  zero
    mv      a5,  zero
    mv      a6,  zero
    mv      a7,  zero
    mv      s2,  zero
    mv      s3,  zero
    mv      s4,  zero
    mv      s5,  zero
    mv      s6,  zero
    mv      s7,  zero
    mv      s8,  zero
    mv      s9,  zero
    mv      s10, zero
    mv      s11, zero
    mv      t3,  zero
    mv      t4,  zero
    mv      t5,  zero
    mv      t6,  zero

    mret
    .size   enter_user_app, . - enter_user_app

/* -------------------------------------------------------------------------- */
/* void kernel_return_to_menu(int status) - noreturn                          */
/* -------------------------------------------------------------------------- */
    .global kernel_return_to_menu
    .type   kernel_return_to_menu, @function
kernel_return_to_menu:
    csrci   mstatus, MSTATUS_MIE_BIT    /* keep MIE=0 while restoring stack/regs */
    csrw    mscratch, zero              /* M-mode invariant: mscratch = 0 */

    lla     t0, g_menu_ctx
    lw      ra,  MCTX_RA(t0)
    lw      sp,  MCTX_SP(t0)
    lw      s0,  MCTX_S0(t0)
    lw      s1,  MCTX_S1(t0)
    lw      s2,  MCTX_S2(t0)
    lw      s3,  MCTX_S3(t0)
    lw      s4,  MCTX_S4(t0)
    lw      s5,  MCTX_S5(t0)
    lw      s6,  MCTX_S6(t0)
    lw      s7,  MCTX_S7(t0)
    lw      s8,  MCTX_S8(t0)
    lw      s9,  MCTX_S9(t0)
    lw      s10, MCTX_S10(t0)
    lw      s11, MCTX_S11(t0)

    /* a0 still holds status; re-enable M-mode interrupts safely before ret */
    csrsi   mstatus, MSTATUS_MIE_BIT
    ret
    .size   kernel_return_to_menu, . - kernel_return_to_menu

/* -------------------------------------------------------------------------- */
/* int kernel_safe_read32(uint32_t addr, uint32_t *out)                       */
/* Safely probes a 4-byte aligned address in M-mode; returns 1 on success,    */
/* 0 if a Load Access Fault occurred at .Lprobe_load.                         */
/* -------------------------------------------------------------------------- */
    .global kernel_safe_read32
    .type   kernel_safe_read32, @function
kernel_safe_read32:
    lla     t0, g_mmode_probe_faulted
    sw      zero, 0(t0)
    lla     t1, g_mmode_probe_pc
    lla     t2, .Lprobe_load
    sw      t2, 0(t1)
.Lprobe_load:
    lw      t3, 0(a0)
    sw      zero, 0(t1)                 /* disarm probe immediately */
    lw      t2, 0(t0)
    bnez    t2, .Lprobe_fail
    sw      t3, 0(a1)
    li      a0, 1
    ret
.Lprobe_fail:
    li      a0, 0
    ret
    .size   kernel_safe_read32, . - kernel_safe_read32
