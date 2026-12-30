/*
 * csr.h - RISC-V M/U privilege levels, CSR file, and trap helpers (M3, pure C11).
 *
 * Implements the required CSR set per docs/memory_map.md section 7 plus
 * standard M-mode RO ID CSRs (mvendorid/marchid/mimpid/mhartid) required by
 * upstream rv32mi-p-mcsr.
 */
#ifndef EMU_CSR_H
#define EMU_CSR_H

#include <stdbool.h>
#include <stdint.h>

#include "clint.h"

/* Privilege levels (RISC-V encoding). */
#define PRIV_U 0u
#define PRIV_M 3u

/* Synchronous exception mcause values. */
#define CAUSE_INSN_MISALIGNED    0u
#define CAUSE_INSN_ACCESS_FAULT  1u
#define CAUSE_ILLEGAL_INSN       2u
#define CAUSE_BREAKPOINT         3u
#define CAUSE_LOAD_MISALIGNED    4u
#define CAUSE_LOAD_ACCESS_FAULT  5u
#define CAUSE_STORE_MISALIGNED   6u
#define CAUSE_STORE_ACCESS_FAULT 7u
#define CAUSE_ECALL_U            8u
#define CAUSE_ECALL_M            11u

/* Interrupt mcause values (bit 31 set). */
#define CAUSE_INTERRUPT_BIT      0x80000000u
#define CAUSE_IRQ_M_TIMER        (CAUSE_INTERRUPT_BIT | 7u)

/* CSR addresses. */
#define CSR_MSTATUS   0x300u
#define CSR_MISA      0x301u
#define CSR_MIE       0x304u
#define CSR_MTVEC     0x305u
#define CSR_MSCRATCH  0x340u
#define CSR_MEPC      0x341u
#define CSR_MCAUSE    0x342u
#define CSR_MTVAL     0x343u
#define CSR_MIP       0x344u
/* mcycle / minstret: with the M5 in-order core cycle model disabled (default,
 * legacy behaviour) mcycle simply tracks minstret (1 cycle per instruction).
 * With `--cpi-model` enabled, mcycle accumulates the estimated cycle cost of
 * each retiring instruction (see CPI_* constants in cpu.h). */
#define CSR_MCYCLE    0xB00u
#define CSR_MINSTRET  0xB02u
#define CSR_MCYCLEH   0xB80u
#define CSR_MINSTRETH 0xB82u
/* Retired load/store counters (M5, read-only, emulator-maintained): mirrored
 * from the CPU's retirement path so both the --stats sidebar and the guest
 * (SYS_GET_PERF / direct CSR reads in kernel-mode benches) see the same
 * totals, in every cycle-model mode. */
#define CSR_MLOADS    0xB04u
#define CSR_MSTORES   0xB05u
#define CSR_MLOADSH   0xB84u
#define CSR_MSTORESH  0xB85u
#define CSR_MVENDORID 0xF11u
#define CSR_MARCHID   0xF12u
#define CSR_MIMPID    0xF13u
#define CSR_MHARTID   0xF14u

/* mstatus bit fields (RV32, M/U only). */
#define MSTATUS_MIE       (1u << 3)
#define MSTATUS_MPIE      (1u << 7)
#define MSTATUS_MPP_SHIFT 11u
#define MSTATUS_MPP_MASK  (3u << MSTATUS_MPP_SHIFT)

/* mie / mip bit fields. */
#define MIE_MTIE (1u << 7)
#define MIP_MTIP (1u << 7)

/* misa value: MXL=1 (RV32), extensions I[8], M[12], U[20]. */
#define MISA_VALUE 0x40101100u

typedef struct {
    uint32_t priv;      /* Current privilege level: PRIV_U (0) or PRIV_M (3) */
    uint32_t mstatus;
    uint32_t mie;
    uint32_t mtvec;
    uint32_t mscratch;
    uint32_t mepc;
    uint32_t mcause;
    uint32_t mtval;
    uint64_t mcycle;
    uint64_t retired_loads;  /* retired loads, all cycle-model modes (0xB04)  */
    uint64_t retired_stores; /* retired stores, all cycle-model modes (0xB05) */
    uint64_t minstret;
} CsrFile;

void csr_init(CsrFile *csr);

/*
 * Execute a Zicsr instruction (funct3 in {1,2,3,5,6,7}).
 * Checks CSR existence, privilege level, and read-only write rules per RISC-V
 * spec (rd==0 skips read side effect on CSRRW/CSRRWI; rs1==0 / uimm==0 skips
 * write on CSRRS/CSRRC/CSRRSI/CSRRCI).
 *
 * On success, stores old CSR value in *old_val_out (when rd != 0), updates
 * *wrote_mcycle_out / *wrote_minstret_out if those counters were written, and
 * returns true. On illegal CSR access, leaves CSR state unchanged and returns
 * false (caller raises Illegal Instruction with mtval = insn).
 */
bool csr_exec(CsrFile *csr, const Clint *clint, uint32_t funct3,
              uint32_t csr_addr, uint32_t rd, uint32_t rs1_field,
              uint32_t rs1_val, uint32_t *old_val_out,
              bool *wrote_mcycle_out, bool *wrote_minstret_out);

/*
 * Enter a trap (synchronous exception or interrupt) when mtvec != 0.
 * Updates mepc, mcause, mtval, mstatus (MPIE<-MIE, MIE<-0, MPP<-priv),
 * sets priv = PRIV_M, and returns the trap vector PC (mtvec).
 */
uint32_t csr_enter_trap(CsrFile *csr, uint32_t mcause, uint32_t pc,
                        uint32_t mtval);

/*
 * Execute MRET in M-mode: restores priv from MPP, MIE from MPIE, sets MPIE=1
 * and MPP=PRIV_U, and returns mepc. Caller must verify priv == PRIV_M first.
 */
uint32_t csr_exec_mret(CsrFile *csr);

/* Return true if an M-mode timer interrupt should be taken before next fetch. */
static inline bool csr_timer_irq_pending(const CsrFile *csr, const Clint *clint) {
    return (csr->mie & MIE_MTIE) != 0u &&
           csr->mtvec != 0u &&
           clint_mtip(clint) &&
           (csr->priv == PRIV_U || (csr->mstatus & MSTATUS_MIE) != 0u);
}

#endif /* EMU_CSR_H */
