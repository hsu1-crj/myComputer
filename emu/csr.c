/*
 * csr.c - RISC-V CSR file, Zicsr semantics, trap entry, and MRET (M3, pure C11).
 */
#include "csr.h"

#include <string.h>

void csr_init(CsrFile *csr) {
    memset(csr, 0, sizeof(*csr));
    csr->priv = PRIV_M;
}

static bool csr_is_implemented(uint32_t addr) {
    switch (addr) {
    case CSR_MSTATUS:
    case CSR_MISA:
    case CSR_MIE:
    case CSR_MTVEC:
    case CSR_MSCRATCH:
    case CSR_MEPC:
    case CSR_MCAUSE:
    case CSR_MTVAL:
    case CSR_MIP:
    case CSR_MCYCLE:
    case CSR_MINSTRET:
    case CSR_MCYCLEH:
    case CSR_MINSTRETH:
    case CSR_MLOADS:
    case CSR_MSTORES:
    case CSR_MLOADSH:
    case CSR_MSTORESH:
    case CSR_MVENDORID:
    case CSR_MARCHID:
    case CSR_MIMPID:
    case CSR_MHARTID:
        return true;
    default:
        return false;
    }
}

static uint32_t csr_read_raw(const CsrFile *csr, const Clint *clint, uint32_t addr) {
    switch (addr) {
    case CSR_MSTATUS:   return csr->mstatus;
    case CSR_MISA:      return MISA_VALUE;
    case CSR_MIE:       return csr->mie;
    case CSR_MTVEC:     return csr->mtvec;
    case CSR_MSCRATCH:  return csr->mscratch;
    case CSR_MEPC:      return csr->mepc;
    case CSR_MCAUSE:    return csr->mcause;
    case CSR_MTVAL:     return csr->mtval;
    case CSR_MIP:       return (clint != NULL && clint_mtip(clint)) ? MIP_MTIP : 0u;
    case CSR_MCYCLE:    return (uint32_t)(csr->mcycle & 0xFFFFFFFFu);
    case CSR_MCYCLEH:   return (uint32_t)(csr->mcycle >> 32);
    case CSR_MINSTRET:  return (uint32_t)(csr->minstret & 0xFFFFFFFFu);
    case CSR_MINSTRETH: return (uint32_t)(csr->minstret >> 32);
    case CSR_MLOADS:    return (uint32_t)(csr->retired_loads & 0xFFFFFFFFu);
    case CSR_MLOADSH:   return (uint32_t)(csr->retired_loads >> 32);
    case CSR_MSTORES:   return (uint32_t)(csr->retired_stores & 0xFFFFFFFFu);
    case CSR_MSTORESH:  return (uint32_t)(csr->retired_stores >> 32);
    case CSR_MVENDORID:
    case CSR_MARCHID:
    case CSR_MIMPID:
    case CSR_MHARTID:
        return 0u;
    default:
        return 0u;
    }
}

static void csr_write_raw(CsrFile *csr, uint32_t addr, uint32_t val,
                          bool *wrote_mcycle_out, bool *wrote_minstret_out) {
    switch (addr) {
    case CSR_MSTATUS: {
        uint32_t mpp = (val & MSTATUS_MPP_MASK) >> MSTATUS_MPP_SHIFT;
        if (mpp != PRIV_U && mpp != PRIV_M) {
            /* WARL: legalize unsupported privilege modes (S=1, reserved=2) to U. */
            mpp = PRIV_U;
        }
        csr->mstatus = (val & (MSTATUS_MIE | MSTATUS_MPIE)) | (mpp << MSTATUS_MPP_SHIFT);
        break;
    }
    case CSR_MISA:
        /* WARL read-only: writes silently ignored. */
        break;
    case CSR_MIE:
        csr->mie = val & MIE_MTIE;
        break;
    case CSR_MTVEC:
        /* Direct mode only: bits [1:0] hardwired to 0. */
        csr->mtvec = val & ~3u;
        break;
    case CSR_MSCRATCH:
        csr->mscratch = val;
        break;
    case CSR_MEPC:
        /* IALIGN = 32 (no C extension): bits [1:0] hardwired to 0. */
        csr->mepc = val & ~3u;
        break;
    case CSR_MCAUSE:
        csr->mcause = val;
        break;
    case CSR_MTVAL:
        csr->mtval = val;
        break;
    case CSR_MIP:
        /* MTIP is read-only and driven live by CLINT; writes ignored. */
        break;
    case CSR_MCYCLE:
        csr->mcycle = (csr->mcycle & 0xFFFFFFFF00000000ull) | (uint64_t)val;
        *wrote_mcycle_out = true;
        break;
    case CSR_MCYCLEH:
        csr->mcycle = (csr->mcycle & 0x00000000FFFFFFFFull) | ((uint64_t)val << 32);
        *wrote_mcycle_out = true;
        break;
    case CSR_MINSTRET:
        csr->minstret = (csr->minstret & 0xFFFFFFFF00000000ull) | (uint64_t)val;
        *wrote_minstret_out = true;
        break;
    case CSR_MINSTRETH:
        csr->minstret = (csr->minstret & 0x00000000FFFFFFFFull) | ((uint64_t)val << 32);
        *wrote_minstret_out = true;
        break;
    default:
        break;
    }
}

bool csr_exec(CsrFile *csr, const Clint *clint, uint32_t funct3,
              uint32_t csr_addr, uint32_t rd, uint32_t rs1_field,
              uint32_t rs1_val, uint32_t *old_val_out,
              bool *wrote_mcycle_out, bool *wrote_minstret_out) {
    *wrote_mcycle_out = false;
    *wrote_minstret_out = false;

    bool do_read = false;
    bool do_write = false;
    uint32_t src = 0u;

    switch (funct3) {
    case 1u: /* CSRRW */
        do_read = (rd != 0u);
        do_write = true;
        src = rs1_val;
        break;
    case 2u: /* CSRRS */
        do_read = true;
        do_write = (rs1_field != 0u);
        src = rs1_val;
        break;
    case 3u: /* CSRRC */
        do_read = true;
        do_write = (rs1_field != 0u);
        src = rs1_val;
        break;
    case 5u: /* CSRRWI */
        do_read = (rd != 0u);
        do_write = true;
        src = rs1_field; /* zero-extended 5-bit uimm */
        break;
    case 6u: /* CSRRSI */
        do_read = true;
        do_write = (rs1_field != 0u);
        src = rs1_field;
        break;
    case 7u: /* CSRRCI */
        do_read = true;
        do_write = (rs1_field != 0u);
        src = rs1_field;
        break;
    default:
        return false;
    }

    /* Existence, privilege level, and read-only (csr[11:10] == 3) checks. */
    if (!csr_is_implemented(csr_addr)) {
        return false;
    }
    uint32_t req_priv = (csr_addr >> 8) & 0x3u;
    if (csr->priv < req_priv) {
        return false;
    }
    bool is_ro = (((csr_addr >> 10) & 0x3u) == 0x3u);
    if (do_write && is_ro) {
        return false;
    }

    uint32_t old_val = 0u;
    if (do_read) {
        old_val = csr_read_raw(csr, clint, csr_addr);
    }

    if (do_write) {
        uint32_t new_val = src;
        if (funct3 == 2u || funct3 == 6u) {
            new_val = old_val | src;
        } else if (funct3 == 3u || funct3 == 7u) {
            new_val = old_val & ~src;
        }
        csr_write_raw(csr, csr_addr, new_val, wrote_mcycle_out, wrote_minstret_out);
    }

    *old_val_out = old_val;
    return true;
}

uint32_t csr_enter_trap(CsrFile *csr, uint32_t mcause, uint32_t pc,
                        uint32_t mtval) {
    csr->mepc = pc & ~3u;
    csr->mcause = mcause;
    csr->mtval = mtval;

    uint32_t old_mie = (csr->mstatus & MSTATUS_MIE) ? 1u : 0u;
    uint32_t old_priv = csr->priv & 3u;
    /* MIE <- 0, MPIE <- old MIE, MPP <- old priv */
    csr->mstatus = (old_mie << 7) | (old_priv << MSTATUS_MPP_SHIFT);
    csr->priv = PRIV_M;

    return csr->mtvec;
}

uint32_t csr_exec_mret(CsrFile *csr) {
    uint32_t mpp = (csr->mstatus & MSTATUS_MPP_MASK) >> MSTATUS_MPP_SHIFT;
    uint32_t mpie = (csr->mstatus & MSTATUS_MPIE) ? 1u : 0u;

    csr->priv = (mpp == PRIV_M) ? PRIV_M : PRIV_U;
    /* MIE <- old MPIE, MPIE <- 1, MPP <- PRIV_U (0) */
    csr->mstatus = (mpie ? MSTATUS_MIE : 0u) | MSTATUS_MPIE;

    return csr->mepc & ~3u;
}
