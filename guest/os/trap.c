/*
 * trap.c - Trap dispatcher, CLINT timer management, and fault recovery.
 */
#include "kernel.h"

#include "libc.h"

MenuCtx           g_menu_ctx;
volatile uint32_t g_timer_ticks = 0u;
volatile uint32_t g_mmode_probe_pc = 0u;
volatile uint32_t g_mmode_probe_faulted = 0u;
AppResult         g_last_app_result;

uint64_t clint_read_mtime(void) {
    volatile uint32_t *lo = (volatile uint32_t *)(uintptr_t)CLINT_MTIME_LO;
    volatile uint32_t *hi = (volatile uint32_t *)(uintptr_t)CLINT_MTIME_HI;
    uint32_t h1, l, h2;
    do {
        h1 = *hi;
        l = *lo;
        h2 = *hi;
    } while (h1 != h2);
    return ((uint64_t)h1 << 32) | (uint64_t)l;
}

void clint_set_mtimecmp(uint64_t val) {
    volatile uint32_t *lo = (volatile uint32_t *)(uintptr_t)CLINT_MTIMECMP_LO;
    volatile uint32_t *hi = (volatile uint32_t *)(uintptr_t)CLINT_MTIMECMP_HI;
    /* Safe RV32 64-bit write protocol (docs/memory_map.md §2). */
    *lo = 0xFFFFFFFFu;
    *hi = (uint32_t)(val >> 32);
    *lo = (uint32_t)(val & 0xFFFFFFFFu);
}

void trap_init(void) {
    csr_clear_mstatus(MSTATUS_MIE_BIT);
    csr_write_mscratch(0u);
    csr_write_mtvec((uint32_t)(uintptr_t)&trap_entry);
}

void clint_init(void) {
    g_timer_ticks = 0u;
    uint64_t now = clint_read_mtime();
    clint_set_mtimecmp(now + (uint64_t)CLINT_TICK_INTERVAL);
    csr_set_mie(MIE_MTIE_BIT);
    csr_set_mstatus(MSTATUS_MIE_BIT);
}

const char *trap_cause_name(uint32_t mcause) {
    if (mcause == CAUSE_MTIMER_IRQ) {
        return "Machine Timer Interrupt";
    }
    if ((mcause & CAUSE_IRQ_FLAG) != 0u) {
        return "Unknown Interrupt";
    }
    switch (mcause) {
    case CAUSE_INSN_MISALIGNED:    return "Instruction Address Misaligned";
    case CAUSE_INSN_ACCESS_FAULT:  return "Instruction Access Fault";
    case CAUSE_ILLEGAL_INSN:       return "Illegal Instruction";
    case CAUSE_BREAKPOINT:         return "Breakpoint";
    case CAUSE_LOAD_MISALIGNED:    return "Load Address Misaligned";
    case CAUSE_LOAD_ACCESS_FAULT:  return "Load Access Fault";
    case CAUSE_STORE_MISALIGNED:   return "Store Address Misaligned";
    case CAUSE_STORE_ACCESS_FAULT: return "Store Access Fault";
    case CAUSE_ECALL_UMODE:        return "Environment Call from U-mode";
    case CAUSE_ECALL_MMODE:        return "Environment Call from M-mode";
    default:                       return "Unknown Exception";
    }
}

void trap_dispatch(TrapFrame *tf) {
    uint32_t mcause = tf->mcause;

    /* 1. Asynchronous interrupts */
    if ((mcause & CAUSE_IRQ_FLAG) != 0u) {
        if (mcause == CAUSE_MTIMER_IRQ) {
            g_timer_ticks++;
            uint64_t now = clint_read_mtime();
            clint_set_mtimecmp(now + (uint64_t)CLINT_TICK_INTERVAL);
            return;
        }
        printf("[kernel] unexpected interrupt mcause=0x%08x mepc=0x%08x\n",
               (unsigned)mcause, (unsigned)tf->mepc);
        return;
    }

    uint32_t mpp = (tf->mstatus >> MSTATUS_MPP_SHIFT) & 3u;

    /* 2. U-mode synchronous traps */
    if (mpp == 0u) {
        if (mcause == CAUSE_ECALL_UMODE) {
            if (tf->a7 == SYS_EXIT) {
                int code = (int)tf->a0;
                if (code != 0) {
                    printf("[kernel] U-mode app exited with non-zero code %d\n", code);
                }
                g_last_app_result.valid = 1;
                g_last_app_result.faulted = 0;
                g_last_app_result.load_failed = 0;
                g_last_app_result.exit_code = code;
                g_last_app_result.mcause = 0u;
                g_last_app_result.mepc = tf->mepc;
                g_last_app_result.mtval = 0u;
                kernel_return_to_menu(code);
            }
            int32_t ret = syscall_dispatch(tf);
            tf->a0 = (uint32_t)ret;
            tf->mepc += 4u;
            return;
        }

        /* U-mode synchronous fault: log diagnostic and recover cleanly to menu */
        printf("[kernel] U-mode fault: %s mcause=%u (0x%08x) mepc=0x%08x mtval=0x%08x\n",
               trap_cause_name(mcause), (unsigned)mcause, (unsigned)mcause,
               (unsigned)tf->mepc, (unsigned)tf->mtval);

        g_last_app_result.valid = 1;
        g_last_app_result.faulted = 1;
        g_last_app_result.load_failed = 0;
        g_last_app_result.exit_code = -1;
        g_last_app_result.mcause = mcause;
        g_last_app_result.mepc = tf->mepc;
        g_last_app_result.mtval = tf->mtval;
        kernel_return_to_menu(-1);
    }

    /* 3. M-mode safe read probe (for absent RomFS probing) */
    if (g_mmode_probe_pc != 0u &&
        tf->mepc == g_mmode_probe_pc &&
        mcause == CAUSE_LOAD_ACCESS_FAULT) {
        g_mmode_probe_pc = 0u;
        g_mmode_probe_faulted = 1u;
        tf->mepc += 4u;
        return;
    }

    /* 4. Unrecoverable M-mode synchronous exception -> PANIC & halt */
    printf("[kernel] PANIC: M-mode %s mcause=%u (0x%08x) mepc=0x%08x mtval=0x%08x\n",
           trap_cause_name(mcause), (unsigned)mcause, (unsigned)mcause,
           (unsigned)tf->mepc, (unsigned)tf->mtval);
    *(volatile uint32_t *)(uintptr_t)MMIO_HALT = 1u;
    for (;;) {
    }
}
