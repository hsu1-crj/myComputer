/*
 * cpu.c - Pure C11 RV32IM + Zicsr + M/U privilege CPU core (M3).
 *
 * Implements:
 *   - Full RV32I base integer ISA (37 instructions, FENCE funct3==0 as NOP)
 *   - Full RV32M multiply/divide extension (8 instructions, exact spec edge cases)
 *   - Full Zicsr (CSRRW/CSRRS/CSRRC/CSRRWI/CSRRSI/CSRRCI) with M/U privilege
 *     levels, exact read/write side-effect rules, required M3 CSRs, and live
 *     CLINT MTIP timer interrupts
 *   - SYSTEM instructions: ECALL (U->8, M->11), EBREAK (M1/M2 halt when
 *     mtvec==0, trap mcause=3 when mtvec!=0), MRET (M-mode only), WFI (NOP in
 *     M-mode, Illegal Instruction in U-mode)
 *   - Inline RAM/FB fast paths with strict M/U R/W/X privilege enforcement and
 *     batched host event polling (CPU_EVENT_POLL_INTERVAL) for >= 25 MIPS at -O2
 */
#include "cpu.h"

#include <inttypes.h>
#include <string.h>

#include "mmio.h"

_Static_assert((CPU_ITRACE_RING_SIZE & (CPU_ITRACE_RING_SIZE - 1u)) == 0u,
               "CPU_ITRACE_RING_SIZE must be a power of two");

/* ---- RISC-V opcodes ---- */
#define OPCODE_LUI      0x37u
#define OPCODE_AUIPC    0x17u
#define OPCODE_JAL      0x6Fu
#define OPCODE_JALR     0x67u
#define OPCODE_BRANCH   0x63u
#define OPCODE_LOAD     0x03u
#define OPCODE_STORE    0x23u
#define OPCODE_OP_IMM   0x13u
#define OPCODE_OP       0x33u
#define OPCODE_MISC_MEM 0x0Fu
#define OPCODE_SYSTEM   0x73u
#define OPCODE_CUSTOM0  0x0Bu

/* M5 custom-0 INT8 dot-product encodings (docs/memory_map.md section 8). */
#define CUSTOM_FUNCT7_VDOT 0x00u
#define CUSTOM_FUNCT3_VDOT  0x0u  /* vdot4  */
#define CUSTOM_FUNCT3_VDOTA 0x1u  /* vdot4a */

/* ---- SYSTEM fixed encodings ---- */
#define INSN_ECALL      0x00000073u
#define INSN_EBREAK     0x00100073u
#define INSN_WFI        0x10500073u
#define INSN_MRET       0x30200073u

static const char *const REG_ABI_NAMES[32] = {
    "zero", "ra", "sp",  "gp",  "tp", "t0", "t1", "t2",
    "s0",   "s1", "a0",  "a1",  "a2", "a3", "a4", "a5",
    "a6",   "a7", "s2",  "s3",  "s4", "s5", "s6", "s7",
    "s8",   "s9", "s10", "s11", "t3", "t4", "t5", "t6"
};

/* ---- Safe two's-complement & bit helpers (zero C UB) ---- */

static inline int32_t u32_to_i32(uint32_t u) {
    int32_t s;
    memcpy(&s, &u, sizeof(s));
    return s;
}

static inline uint32_t sext_u32(uint32_t val, unsigned bits) {
    uint32_t sign_bit = 1u << (bits - 1u);
    return (val ^ sign_bit) - sign_bit;
}

static inline uint32_t sra_u32(uint32_t val, uint32_t shamt) {
    shamt &= 31u;
    if (shamt == 0u) {
        return val;
    }
    uint32_t sign = (val & 0x80000000u) ? (~0u << (32u - shamt)) : 0u;
    return (val >> shamt) | sign;
}

/* ---- Inline little-endian memory fast paths with M/U privilege checks ---- */

static inline uint32_t fast_read_le(const uint8_t *buf, uint32_t off,
                                    uint32_t size) {
    if (size == 1u) {
        return (uint32_t)buf[off];
    }
    if (size == 2u) {
        return (uint32_t)buf[off] | ((uint32_t)buf[off + 1u] << 8);
    }
    return (uint32_t)buf[off]
         | ((uint32_t)buf[off + 1u] << 8)
         | ((uint32_t)buf[off + 2u] << 16)
         | ((uint32_t)buf[off + 3u] << 24);
}

static inline void fast_write_le(uint8_t *buf, uint32_t off, uint32_t size,
                                 uint32_t val) {
    buf[off] = (uint8_t)(val & 0xFFu);
    if (size >= 2u) {
        buf[off + 1u] = (uint8_t)((val >> 8) & 0xFFu);
    }
    if (size == 4u) {
        buf[off + 2u] = (uint8_t)((val >> 16) & 0xFFu);
        buf[off + 3u] = (uint8_t)((val >> 24) & 0xFFu);
    }
}

static inline bool fast_fetch32(const Bus *bus, uint32_t priv, uint32_t addr,
                                uint32_t *insn_out, uint32_t *mcause_out) {
    if ((addr & 3u) != 0u) {
        *mcause_out = CAUSE_INSN_MISALIGNED;
        return false;
    }
    uint32_t koff = addr - KERNEL_RAM_BASE;
    if (koff <= (KERNEL_RAM_SIZE - 4u)) {
        if (priv != PRIV_M) {
            *mcause_out = CAUSE_INSN_ACCESS_FAULT;
            return false;
        }
        *insn_out = fast_read_le(bus->kram, koff, 4u);
        return true;
    }
    uint32_t uoff = addr - USER_RAM_BASE;
    if (uoff <= (USER_RAM_SIZE - 4u)) {
        *insn_out = fast_read_le(bus->uram, uoff, 4u);
        return true;
    }
    *mcause_out = CAUSE_INSN_ACCESS_FAULT;
    return false;
}

static inline bool fast_load(Bus *bus, uint32_t priv, uint32_t addr,
                             uint32_t size, uint32_t *val_out,
                             uint32_t *mcause_out) {
    if ((addr & (size - 1u)) != 0u) {
        *mcause_out = CAUSE_LOAD_MISALIGNED;
        return false;
    }
    uint32_t koff = addr - KERNEL_RAM_BASE;
    if (koff <= (KERNEL_RAM_SIZE - size)) {
        if (priv != PRIV_M) {
            *mcause_out = CAUSE_LOAD_ACCESS_FAULT;
            return false;
        }
        *val_out = fast_read_le(bus->kram, koff, size);
        return true;
    }
    uint32_t uoff = addr - USER_RAM_BASE;
    if (uoff <= (USER_RAM_SIZE - size)) {
        *val_out = fast_read_le(bus->uram, uoff, size);
        return true;
    }
    uint32_t fb_off = addr - FB_BASE;
    if (fb_off <= (FB_SIZE - size)) {
        *val_out = fast_read_le(bus->fb, fb_off, size);
        return true;
    }
    return bus_load(bus, priv, addr, size, val_out, mcause_out);
}

/* Inline load fast path with optional D-cache probe. Stall cycles for a miss
 * are accumulated into cpu->mem_stall_pending and charged by the retire tail. */
static inline bool cached_load(Cpu *cpu, Bus *bus, uint32_t priv, uint32_t addr,
                               uint32_t size, uint32_t *val_out,
                               uint32_t *mcause_out) {
    if (!fast_load(bus, priv, addr, size, val_out, mcause_out)) {
        return false;
    }
    if (cpu->dcache != NULL) {
        cpu->mem_stall_pending += dcache_access(cpu->dcache, addr, false);
    }
    return true;
}

/* Inline store fast path. Sets *mmio_hit_out = true when dispatched to bus_store
 * so callers only check bus->halted / bus->quit on device writes.
 */
static inline bool fast_store(Bus *bus, uint32_t priv, uint32_t addr,
                              uint32_t size, uint32_t val,
                              uint32_t *mcause_out, bool *mmio_hit_out) {
    if ((addr & (size - 1u)) != 0u) {
        *mcause_out = CAUSE_STORE_MISALIGNED;
        return false;
    }
    uint32_t koff = addr - KERNEL_RAM_BASE;
    if (koff <= (KERNEL_RAM_SIZE - size)) {
        if (priv != PRIV_M) {
            *mcause_out = CAUSE_STORE_ACCESS_FAULT;
            return false;
        }
        fast_write_le(bus->kram, koff, size, val);
        return true;
    }
    uint32_t uoff = addr - USER_RAM_BASE;
    if (uoff <= (USER_RAM_SIZE - size)) {
        fast_write_le(bus->uram, uoff, size, val);
        return true;
    }
    uint32_t fb_off = addr - FB_BASE;
    if (fb_off <= (FB_SIZE - size)) {
        fast_write_le(bus->fb, fb_off, size, val);
        return true;
    }
    *mmio_hit_out = true;
    return bus_store(bus, priv, addr, size, val, mcause_out);
}
/* Store counterpart of cached_load; MMIO/device stores never reach the probe
 * because dcache_access returns 0 for non-cacheable addresses. */
static inline bool cached_store(Cpu *cpu, Bus *bus, uint32_t priv, uint32_t addr,
                                uint32_t size, uint32_t val,
                                uint32_t *mcause_out, bool *mmio_hit_out) {
    if (!fast_store(bus, priv, addr, size, val, mcause_out, mmio_hit_out)) {
        return false;
    }
    if (cpu->dcache != NULL) {
        cpu->mem_stall_pending += dcache_access(cpu->dcache, addr, true);
    }
    return true;
}

/* ---- 6-format RISC-V immediate decoders ---- */

static inline uint32_t decode_imm_i(uint32_t insn) {
    return sext_u32(insn >> 20, 12u);
}

static inline uint32_t decode_imm_s(uint32_t insn) {
    uint32_t raw = ((insn >> 25) << 5) | ((insn >> 7) & 0x1Fu);
    return sext_u32(raw, 12u);
}

static inline uint32_t decode_imm_b(uint32_t insn) {
    uint32_t raw = (((insn >> 31) & 0x1u) << 12)
                 | (((insn >> 7)  & 0x1u) << 11)
                 | (((insn >> 25) & 0x3Fu) << 5)
                 | (((insn >> 8)  & 0xFu) << 1);
    return sext_u32(raw, 13u);
}

static inline uint32_t decode_imm_u(uint32_t insn) {
    return insn & 0xFFFFF000u;
}

static inline uint32_t decode_imm_j(uint32_t insn) {
    uint32_t raw = (((insn >> 31) & 0x1u) << 20)
                 | (((insn >> 12) & 0xFFu) << 12)
                 | (((insn >> 20) & 0x1u) << 11)
                 | (((insn >> 21) & 0x3FFu) << 1);
    return sext_u32(raw, 21u);
}

static inline void cpu_set_reg(Cpu *cpu, uint32_t rd, uint32_t val) {
    cpu->x[rd] = val;
    cpu->x[0] = 0u;
}

/*
 * Handle a synchronous exception:
 *   - When mtvec != 0: deliver architectural M-mode trap and continue running.
 *   - When mtvec == 0: preserve M1/M2 bare-metal CPU_STOP_FAULT halt behavior.
 * Returns true if execution should continue, false if CPU halted.
 */
static bool cpu_raise_exception(Cpu *cpu, uint32_t mcause, uint32_t pc,
                                uint32_t mtval) {
    if (cpu->csr.mtvec != 0u) {
        cpu->pc = csr_enter_trap(&cpu->csr, mcause, pc, mtval);
        return true;
    }

    cpu->halted = true;
    cpu->stop_reason = CPU_STOP_FAULT;
    cpu->exit_code = 1;
    cpu->fault_mcause = mcause;
    cpu->fault_pc = pc;
    cpu->fault_mtval = mtval;
    return false;
}

static const char *insn_mnemonic(uint32_t insn) {
    uint32_t opcode = insn & 0x7Fu;
    uint32_t funct3 = (insn >> 12) & 0x7u;
    uint32_t funct7 = (insn >> 25) & 0x7Fu;

    switch (opcode) {
    case OPCODE_LUI:   return "lui";
    case OPCODE_AUIPC: return "auipc";
    case OPCODE_JAL:   return "jal";
    case OPCODE_JALR:  return (funct3 == 0u) ? "jalr" : "illegal";
    case OPCODE_BRANCH:
        switch (funct3) {
        case 0u: return "beq";
        case 1u: return "bne";
        case 4u: return "blt";
        case 5u: return "bge";
        case 6u: return "bltu";
        case 7u: return "bgeu";
        default: return "illegal";
        }
    case OPCODE_LOAD:
        switch (funct3) {
        case 0u: return "lb";
        case 1u: return "lh";
        case 2u: return "lw";
        case 4u: return "lbu";
        case 5u: return "lhu";
        default: return "illegal";
        }
    case OPCODE_STORE:
        switch (funct3) {
        case 0u: return "sb";
        case 1u: return "sh";
        case 2u: return "sw";
        default: return "illegal";
        }
    case OPCODE_OP_IMM:
        switch (funct3) {
        case 0u: return "addi";
        case 2u: return "slti";
        case 3u: return "sltiu";
        case 4u: return "xori";
        case 6u: return "ori";
        case 7u: return "andi";
        case 1u: return (funct7 == 0x00u) ? "slli" : "illegal";
        case 5u:
            if (funct7 == 0x00u) return "srli";
            if (funct7 == 0x20u) return "srai";
            return "illegal";
        default: return "illegal";
        }
    case OPCODE_OP:
        if (funct7 == 0x00u) {
            switch (funct3) {
            case 0u: return "add";
            case 1u: return "sll";
            case 2u: return "slt";
            case 3u: return "sltu";
            case 4u: return "xor";
            case 5u: return "srl";
            case 6u: return "or";
            case 7u: return "and";
            default: return "illegal";
            }
        }
        if (funct7 == 0x20u) {
            if (funct3 == 0u) return "sub";
            if (funct3 == 5u) return "sra";
            return "illegal";
        }
        if (funct7 == 0x01u) {
            switch (funct3) {
            case 0u: return "mul";
            case 1u: return "mulh";
            case 2u: return "mulhsu";
            case 3u: return "mulhu";
            case 4u: return "div";
            case 5u: return "divu";
            case 6u: return "rem";
            case 7u: return "remu";
            default: return "illegal";
            }
        }
        return "illegal";
    case OPCODE_MISC_MEM:
        return (funct3 == 0u) ? "fence" : "illegal";
    case OPCODE_SYSTEM:
        if (insn == INSN_ECALL)  return "ecall";
        if (insn == INSN_EBREAK) return "ebreak";
        if (insn == INSN_MRET)   return "mret";
        if (insn == INSN_WFI)    return "wfi";
        switch (funct3) {
        case 1u: return "csrrw";
        case 2u: return "csrrs";
        case 3u: return "csrrc";
        case 5u: return "csrrwi";
        case 6u: return "csrrsi";
        case 7u: return "csrrci";
        default: return "system/illegal";
        }
    default:
        return "illegal";
    }
}

static inline void itrace_record(Cpu *cpu, uint32_t pc, uint32_t insn,
                                 bool print_trace) {
    uint32_t head = cpu->ring_head;
    cpu->ring[head].pc = pc;
    cpu->ring[head].insn = insn;
    cpu->ring[head].seq = cpu->instret;
    cpu->ring_head = (head + 1u) & (CPU_ITRACE_RING_SIZE - 1u);
    if (cpu->ring_count < CPU_ITRACE_RING_SIZE) {
        cpu->ring_count++;
    }

    if (print_trace) {
        fprintf(stderr, "[itrace] #%" PRIu64 " priv=%c pc=0x%08" PRIx32
                        " insn=0x%08" PRIx32 "  %s\n",
                cpu->instret, (cpu->csr.priv == PRIV_M) ? 'M' : 'U',
                pc, insn, insn_mnemonic(insn));
    }
}

void cpu_init(Cpu *cpu, uint32_t reset_pc, bool itrace_enabled) {
    memset(cpu, 0, sizeof(*cpu));
    cpu->pc = reset_pc;
    csr_init(&cpu->csr);
    cpu->itrace_enabled = itrace_enabled;
}

void cpu_set_features(Cpu *cpu, bool cpi_model, bool custom_ext) {
    cpu->cpi_model = cpi_model;
    cpu->custom_ext = custom_ext;
}

void cpu_set_dcache(Cpu *cpu, DCache *dcache) {
    cpu->dcache = dcache;
    cpu->mem_stall_pending = 0u;
}

/*
 * M5 in-order scalar core cycle cost of one retiring instruction.
 * `taken` is true when the instruction redirected the PC (taken branch,
 * jal, or jalr), which the static "always not-taken" predictor treats as a
 * misprediction. When the cycle model is disabled every instruction costs
 * exactly 1 cycle (legacy mcycle == minstret behaviour).
 */
static uint32_t cpu_cycle_cost(const Cpu *cpu, uint32_t insn, bool taken) {
    if (!cpu->cpi_model) {
        return 1u;
    }
    switch (insn & 0x7Fu) {
    case OPCODE_LOAD:
        return CPI_COST_LOAD; /* D-cache miss stalls accounted via dcache_access */
    case OPCODE_STORE:
        return CPI_COST_STORE;
    case OPCODE_JAL:
    case OPCODE_JALR:
    case OPCODE_BRANCH:
        return CPI_COST_ALU + (taken ? CPI_BRANCH_MISPREDICT_PENALTY : 0u);
    case OPCODE_OP:
        if (((insn >> 25) & 0x7Fu) == 0x01u) {
            return (((insn >> 12) & 0x7u) < 4u) ? CPI_COST_MUL : CPI_COST_DIV;
        }
        return CPI_COST_ALU;
    case OPCODE_SYSTEM:
        return (((insn >> 12) & 0x7u) != 0u) ? CPI_COST_CSR : CPI_COST_ALU;
    default:
        return CPI_COST_ALU;
    }
}

/* Accumulate one retiring instruction's cycles into mcycle, honouring an
 * explicit guest mcycle write inside the same instruction (Zicsr side effect). */
static void cpu_account_cycles(Cpu *cpu, bool wrote_mcycle, uint32_t cycles) {
    if (!wrote_mcycle) {
        cpu->csr.mcycle += cycles;
    }
}

static inline bool cpu_step_inline(Cpu *cpu, Bus *bus, bool print_trace) {
    /*
     * Check pending M-mode timer interrupt before fetching the next instruction.
     * Fast path: when mie.MTIE == 0, avoids touching bus->clint completely.
     */
    if (csr_timer_irq_pending(&cpu->csr, &bus->clint)) {
        cpu->timer_irq_count++;
        cpu->pc = csr_enter_trap(&cpu->csr, CAUSE_IRQ_M_TIMER, cpu->pc, 0u);
        return true;
    }

    const uint32_t pc   = cpu->pc;
    const uint32_t priv = cpu->csr.priv;
    uint32_t insn = 0u;
    uint32_t cause = 0u;

    if (!fast_fetch32(bus, priv, pc, &insn, &cause)) {
        return cpu_raise_exception(cpu, cause, pc, pc);
    }

    itrace_record(cpu, pc, insn, print_trace);

    const uint32_t opcode = insn & 0x7Fu;
    const uint32_t rd     = (insn >> 7) & 0x1Fu;
    const uint32_t funct3 = (insn >> 12) & 0x7u;
    const uint32_t rs1    = (insn >> 15) & 0x1Fu;
    const uint32_t rs2    = (insn >> 20) & 0x1Fu;
    const uint32_t funct7 = (insn >> 25) & 0x7Fu;

    const uint32_t v1 = cpu->x[rs1];
    const uint32_t v2 = cpu->x[rs2];
    uint32_t next_pc = pc + 4u;
    bool wrote_mcycle = false;
    bool wrote_minstret = false;
    /* True when this instruction redirects the PC: taken conditional branch,
     * or any jal/jalr (static "always not-taken" predictor). Explicitly
     * tracked — a jump target that happens to equal pc+4 is still taken. */
    bool insn_taken = false;

    switch (opcode) {
    case OPCODE_LUI:
        cpu_set_reg(cpu, rd, decode_imm_u(insn));
        break;

    case OPCODE_AUIPC:
        cpu_set_reg(cpu, rd, pc + decode_imm_u(insn));
        break;

    case OPCODE_JAL: {
        uint32_t target = pc + decode_imm_j(insn);
        if ((target & 3u) != 0u) {
            return cpu_raise_exception(cpu, CAUSE_INSN_MISALIGNED, pc, target);
        }
        cpu_set_reg(cpu, rd, pc + 4u);
        next_pc = target;
        insn_taken = true;
        break;
    }

    case OPCODE_JALR: {
        if (funct3 != 0u) {
            return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
        }
        uint32_t target = (v1 + decode_imm_i(insn)) & ~1u;
        if ((target & 3u) != 0u) {
            return cpu_raise_exception(cpu, CAUSE_INSN_MISALIGNED, pc, target);
        }
        cpu_set_reg(cpu, rd, pc + 4u);
        next_pc = target;
        insn_taken = true; /* jalr is always a predicted-not-taken miss */
        break;
    }

    case OPCODE_BRANCH: {
        bool taken = false;
        switch (funct3) {
        case 0u: taken = (v1 == v2); break;                               /* BEQ  */
        case 1u: taken = (v1 != v2); break;                               /* BNE  */
        case 4u: taken = (u32_to_i32(v1) <  u32_to_i32(v2)); break;       /* BLT  */
        case 5u: taken = (u32_to_i32(v1) >= u32_to_i32(v2)); break;       /* BGE  */
        case 6u: taken = (v1 <  v2); break;                               /* BLTU */
        case 7u: taken = (v1 >= v2); break;                               /* BGEU */
        default:
            return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
        }
        if (taken) {
            insn_taken = true;
            uint32_t target = pc + decode_imm_b(insn);
            if ((target & 3u) != 0u) {
                return cpu_raise_exception(cpu, CAUSE_INSN_MISALIGNED, pc, target);
            }
            next_pc = target;
        }
        break;
    }

    case OPCODE_LOAD: {
        uint32_t addr = v1 + decode_imm_i(insn);
        uint32_t raw = 0u;
        uint32_t result = 0u;

        switch (funct3) {
        case 0u: /* LB */
            if (!cached_load(cpu, bus, priv, addr, 1u, &raw, &cause)) {
                return cpu_raise_exception(cpu, cause, pc, addr);
            }
            result = sext_u32(raw & 0xFFu, 8u);
            break;
        case 1u: /* LH */
            if (!cached_load(cpu, bus, priv, addr, 2u, &raw, &cause)) {
                return cpu_raise_exception(cpu, cause, pc, addr);
            }
            result = sext_u32(raw & 0xFFFFu, 16u);
            break;
        case 2u: /* LW */
            if (!cached_load(cpu, bus, priv, addr, 4u, &raw, &cause)) {
                return cpu_raise_exception(cpu, cause, pc, addr);
            }
            result = raw;
            break;
        case 4u: /* LBU */
            if (!cached_load(cpu, bus, priv, addr, 1u, &raw, &cause)) {
                return cpu_raise_exception(cpu, cause, pc, addr);
            }
            result = raw & 0xFFu;
            break;
        case 5u: /* LHU */
            if (!cached_load(cpu, bus, priv, addr, 2u, &raw, &cause)) {
                return cpu_raise_exception(cpu, cause, pc, addr);
            }
            result = raw & 0xFFFFu;
            break;
        default:
            return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
        }
        cpu_set_reg(cpu, rd, result);
        cpu->csr.retired_loads++;
        break;
    }

    case OPCODE_STORE: {
        uint32_t addr = v1 + decode_imm_s(insn);
        bool mmio_hit = false;

        switch (funct3) {
        case 0u: /* SB */
            if (!cached_store(cpu, bus, priv, addr, 1u, v2, &cause, &mmio_hit)) {
                return cpu_raise_exception(cpu, cause, pc, addr);
            }
            break;
        case 1u: /* SH */
            if (!cached_store(cpu, bus, priv, addr, 2u, v2, &cause, &mmio_hit)) {
                return cpu_raise_exception(cpu, cause, pc, addr);
            }
            break;
        case 2u: /* SW */
            if (!cached_store(cpu, bus, priv, addr, 4u, v2, &cause, &mmio_hit)) {
                return cpu_raise_exception(cpu, cause, pc, addr);
            }
            break;
        default:
            return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
        }

        cpu->csr.retired_stores++;
        if (mmio_hit) {
            if (bus->halted || bus->quit) {
                cpu->pc = next_pc;
                cpu->instret++;
                cpu_account_cycles(cpu, wrote_mcycle,
                                   cpu_cycle_cost(cpu, insn, false) +
                                       cpu->mem_stall_pending);
                cpu->mem_stall_pending = 0u;
                cpu->csr.minstret++;
                clint_tick(&bus->clint);
                cpu->halted = true;
                cpu->stop_reason = bus->halted ? CPU_STOP_HALT : CPU_STOP_QUIT;
                cpu->exit_code = bus->halted ? bus->halt_code : 0;
                return false;
            }
        }
        break;
    }

    case OPCODE_OP_IMM: {
        uint32_t imm = decode_imm_i(insn);
        uint32_t shamt = rs2; /* bits [24:20] */
        uint32_t res = 0u;

        switch (funct3) {
        case 0u: res = v1 + imm; break;                                   /* ADDI  */
        case 2u: res = (u32_to_i32(v1) < u32_to_i32(imm)) ? 1u : 0u; break; /* SLTI */
        case 3u: res = (v1 < imm) ? 1u : 0u; break;                       /* SLTIU */
        case 4u: res = v1 ^ imm; break;                                   /* XORI  */
        case 6u: res = v1 | imm; break;                                   /* ORI   */
        case 7u: res = v1 & imm; break;                                   /* ANDI  */
        case 1u:                                                          /* SLLI  */
            if (funct7 != 0x00u) {
                return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            }
            res = v1 << shamt;
            break;
        case 5u:                                                          /* SRLI / SRAI */
            if (funct7 == 0x00u) {
                res = v1 >> shamt;
            } else if (funct7 == 0x20u) {
                res = sra_u32(v1, shamt);
            } else {
                return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            }
            break;
        default:
            return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
        }
        cpu_set_reg(cpu, rd, res);
        break;
    }

    case OPCODE_OP: {
        uint32_t res = 0u;
        if (funct7 == 0x00u) {
            switch (funct3) {
            case 0u: res = v1 + v2; break;                                /* ADD  */
            case 1u: res = v1 << (v2 & 31u); break;                       /* SLL  */
            case 2u: res = (u32_to_i32(v1) < u32_to_i32(v2)) ? 1u : 0u; break; /* SLT */
            case 3u: res = (v1 < v2) ? 1u : 0u; break;                    /* SLTU */
            case 4u: res = v1 ^ v2; break;                                /* XOR  */
            case 5u: res = v1 >> (v2 & 31u); break;                       /* SRL  */
            case 6u: res = v1 | v2; break;                                /* OR   */
            case 7u: res = v1 & v2; break;                                /* AND  */
            default:
                return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            }
        } else if (funct7 == 0x20u) {
            if (funct3 == 0u) {
                res = v1 - v2;                                            /* SUB  */
            } else if (funct3 == 5u) {
                res = sra_u32(v1, v2 & 31u);                              /* SRA  */
            } else {
                return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            }
        } else if (funct7 == 0x01u) {
            /* RV32M extension: 8 multiply/divide instructions. */
            switch (funct3) {
            case 0u: /* MUL */
                res = (uint32_t)((uint64_t)v1 * (uint64_t)v2);
                break;
            case 1u: { /* MULH (signed x signed, high 32) */
                int64_t a = (int64_t)u32_to_i32(v1);
                int64_t b = (int64_t)u32_to_i32(v2);
                res = (uint32_t)((uint64_t)(a * b) >> 32);
                break;
            }
            case 2u: { /* MULHSU (signed x unsigned, high 32) */
                int64_t a = (int64_t)u32_to_i32(v1);
                int64_t b = (int64_t)(uint64_t)v2;
                res = (uint32_t)((uint64_t)(a * b) >> 32);
                break;
            }
            case 3u: { /* MULHU (unsigned x unsigned, high 32) */
                uint64_t prod = (uint64_t)v1 * (uint64_t)v2;
                res = (uint32_t)(prod >> 32);
                break;
            }
            case 4u: /* DIV (signed) */
                if (v2 == 0u) {
                    res = 0xFFFFFFFFu;
                } else if (v1 == 0x80000000u && v2 == 0xFFFFFFFFu) {
                    res = 0x80000000u;
                } else {
                    res = (uint32_t)(u32_to_i32(v1) / u32_to_i32(v2));
                }
                break;
            case 5u: /* DIVU (unsigned) */
                res = (v2 == 0u) ? 0xFFFFFFFFu : (v1 / v2);
                break;
            case 6u: /* REM (signed) */
                if (v2 == 0u) {
                    res = v1;
                } else if (v1 == 0x80000000u && v2 == 0xFFFFFFFFu) {
                    res = 0u;
                } else {
                    res = (uint32_t)(u32_to_i32(v1) % u32_to_i32(v2));
                }
                break;
            case 7u: /* REMU (unsigned) */
                res = (v2 == 0u) ? v1 : (v1 % v2);
                break;
            default:
                return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            }
        } else {
            return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
        }
        cpu_set_reg(cpu, rd, res);
        break;
    }

    case OPCODE_MISC_MEM:
        /* FENCE (funct3 == 0) is a NOP on an in-order single-hart emulator. */
        if (funct3 == 0u) {
            break;
        }
        return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);

    case OPCODE_CUSTOM0:
        /* M5 custom-0 INT8 dot-product extension (default: disabled). */
        if (!cpu->custom_ext || funct7 != CUSTOM_FUNCT7_VDOT ||
            (funct3 != CUSTOM_FUNCT3_VDOT && funct3 != CUSTOM_FUNCT3_VDOTA)) {
            return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
        }
        {
            /* Modulo-2^32 wraparound on unsigned arithmetic (RISC-V
             * semantics); signed int32 overflow would be C11 UB. */
            uint32_t udot = 0;
            for (uint32_t k = 0; k < 4u; k++) {
                unsigned shift = (unsigned)(k * 8u);
                int32_t a = (int8_t)(uint8_t)(v1 >> shift);
                int32_t b = (int8_t)(uint8_t)(v2 >> shift);
                udot += (uint32_t)(a * b);
            }
            if (funct3 == CUSTOM_FUNCT3_VDOTA && rd != 0u) {
                udot += cpu->x[rd];
            }
            cpu_set_reg(cpu, rd, udot);
        }
        break;

    case OPCODE_SYSTEM:
        if (funct3 == 0u) {
            if (insn == INSN_ECALL) {
                uint32_t ecause = (priv == PRIV_M) ? CAUSE_ECALL_M : CAUSE_ECALL_U;
                if (ecause == CAUSE_ECALL_U) {
                    cpu->syscall_count++;
                }
                return cpu_raise_exception(cpu, ecause, pc, 0u);
            }
            if (insn == INSN_EBREAK) {
                if (cpu->csr.mtvec == 0u) {
                    /* Preserve M1/M2 bare-metal EBREAK graceful halt. */
                    cpu->pc = next_pc;
                    cpu->instret++;
                    cpu_account_cycles(cpu, wrote_mcycle,
                                       cpu_cycle_cost(cpu, insn, false));
                    cpu->csr.minstret++;
                    clint_tick(&bus->clint);
                    cpu->halted = true;
                    cpu->stop_reason = CPU_STOP_EBREAK;
                    cpu->exit_code = 0;
                    fprintf(stderr, "[emu] EBREAK halt at pc=0x%08" PRIx32
                                    " (instret=%" PRIu64 ")\n",
                            pc, cpu->instret);
                    return false;
                }
                return cpu_raise_exception(cpu, CAUSE_BREAKPOINT, pc, pc);
            }
            if (insn == INSN_MRET) {
                if (priv != PRIV_M) {
                    return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
                }
                next_pc = csr_exec_mret(&cpu->csr);
                break;
            }
            if (insn == INSN_WFI) {
                if (priv != PRIV_M) {
                    return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
                }
                /* NOP hint in M-mode; timer advances normally on retirement. */
                break;
            }
            return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
        }

        /* Zicsr instructions: funct3 in {1, 2, 3, 5, 6, 7}. */
        if (funct3 != 4u) {
            uint32_t csr_addr = (insn >> 20) & 0xFFFu;
            uint32_t old_val = 0u;
            if (!csr_exec(&cpu->csr, &bus->clint, funct3, csr_addr,
                          rd, rs1, v1, &old_val,
                          &wrote_mcycle, &wrote_minstret)) {
                return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            }
            cpu_set_reg(cpu, rd, old_val);
            break;
        }
        return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);

    default:
        return cpu_raise_exception(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
    }

    cpu->pc = next_pc;
    cpu->instret++;
    cpu_account_cycles(cpu, wrote_mcycle,
                       cpu_cycle_cost(cpu, insn, insn_taken) +
                           cpu->mem_stall_pending);
    cpu->mem_stall_pending = 0u;
    if (!wrote_minstret) {
        cpu->csr.minstret++;
    }
    clint_tick(&bus->clint);
    return true;
}

bool cpu_step(Cpu *cpu, Bus *bus) {
    if (cpu->halted) {
        return false;
    }
    return cpu_step_inline(cpu, bus, cpu->itrace_enabled);
}

/* Push a telemetry snapshot to the host SDL2 sidebar (M4). */
static void cpu_push_stats(Cpu *cpu, Bus *bus, uint64_t run_t0_us) {
    if (bus->dev == NULL) {
        return;
    }
    EmuStatsSnapshot snap;
    uint64_t now_us = dev_sdl_time_us(bus->dev);
    uint64_t elapsed = (now_us >= run_t0_us) ? (now_us - run_t0_us) : 0u;
    snap.pc = cpu->pc;
    snap.priv = cpu->csr.priv;
    snap.instret = cpu->instret;
    snap.mcycle = cpu->csr.mcycle;
    snap.syscalls = cpu->syscall_count;
    snap.timer_irqs = cpu->timer_irq_count;
    snap.presents = dev_sdl_present_count(bus->dev);
    snap.elapsed_us = elapsed;
    snap.mips = (elapsed > 0u) ? ((double)cpu->instret / (double)elapsed) : 0.0;
    dev_sdl_set_stats(bus->dev, &snap);
}

void cpu_run(Cpu *cpu, Bus *bus, uint64_t max_insts) {
    uint64_t total_steps = 0u;
    uint64_t run_t0_us = dev_sdl_time_us(bus != NULL ? bus->dev : NULL);

    while (!cpu->halted) {
        if (max_insts > 0u &&
            (cpu->instret >= max_insts ||
             (total_steps >= max_insts && (total_steps - cpu->instret) >= max_insts))) {
            cpu->halted = true;
            cpu->stop_reason = CPU_STOP_MAX_INSTS;
            cpu->exit_code = 1;
            return;
        }

        uint64_t batch = CPU_EVENT_POLL_INTERVAL;
        if (max_insts > 0u) {
            uint64_t rem = max_insts - cpu->instret;
            if (rem < batch) {
                batch = rem;
            }
        }

        if (cpu->itrace_enabled) {
            for (uint64_t i = 0u; i < batch; i++) {
                total_steps++;
                if (!cpu_step_inline(cpu, bus, true)) {
                    return;
                }
            }
        } else {
            for (uint64_t i = 0u; i < batch; i++) {
                total_steps++;
                if (!cpu_step_inline(cpu, bus, false)) {
                    return;
                }
            }
        }

        if (max_insts > 0u &&
            (cpu->instret >= max_insts ||
             (total_steps >= max_insts && (total_steps - cpu->instret) >= max_insts))) {
            cpu->halted = true;
            cpu->stop_reason = CPU_STOP_MAX_INSTS;
            cpu->exit_code = 1;
            return;
        }

        /* Batched host SDL event polling (never per-instruction). */
        if (bus->dev != NULL && dev_sdl_poll_events(bus->dev)) {
            bus->quit = true;
            cpu->halted = true;
            cpu->stop_reason = CPU_STOP_QUIT;
            cpu->exit_code = 0;
            cpu_push_stats(cpu, bus, run_t0_us);
            return;
        }

        /* Refresh host sidebar telemetry once per batch (M4). */
        cpu_push_stats(cpu, bus, run_t0_us);
    }
}

const char *cpu_mcause_name(uint32_t mcause) {
    switch (mcause) {
    case CAUSE_INSN_MISALIGNED:    return "Instruction Address Misaligned";
    case CAUSE_INSN_ACCESS_FAULT:  return "Instruction Access Fault";
    case CAUSE_ILLEGAL_INSN:       return "Illegal Instruction";
    case CAUSE_BREAKPOINT:         return "Breakpoint";
    case CAUSE_LOAD_MISALIGNED:    return "Load Address Misaligned";
    case CAUSE_LOAD_ACCESS_FAULT:  return "Load Access Fault";
    case CAUSE_STORE_MISALIGNED:   return "Store/AMO Address Misaligned";
    case CAUSE_STORE_ACCESS_FAULT: return "Store/AMO Access Fault";
    case CAUSE_ECALL_U:            return "Environment Call from U-mode";
    case CAUSE_ECALL_M:            return "Environment Call from M-mode";
    case CAUSE_IRQ_M_TIMER:        return "Machine Timer Interrupt";
    default:                       return "Unknown Exception";
    }
}

void cpu_dump_regs(const Cpu *cpu, FILE *out) {
    fprintf(out, "=== CPU Registers (priv=%c, pc=0x%08" PRIx32 ", instret=%" PRIu64 ") ===\n",
            (cpu->csr.priv == PRIV_M) ? 'M' : 'U', cpu->pc, cpu->instret);
    for (uint32_t i = 0u; i < 32u; i += 4u) {
        fprintf(out, "  x%-2u/%-4s=0x%08" PRIx32 "  x%-2u/%-4s=0x%08" PRIx32
                     "  x%-2u/%-4s=0x%08" PRIx32 "  x%-2u/%-4s=0x%08" PRIx32 "\n",
                i,      REG_ABI_NAMES[i],      cpu->x[i],
                i + 1u, REG_ABI_NAMES[i + 1u], cpu->x[i + 1u],
                i + 2u, REG_ABI_NAMES[i + 2u], cpu->x[i + 2u],
                i + 3u, REG_ABI_NAMES[i + 3u], cpu->x[i + 3u]);
    }
    fprintf(out, "  mstatus=0x%08" PRIx32 "  mie=0x%08" PRIx32
                 "  mtvec=0x%08" PRIx32 "  mscratch=0x%08" PRIx32 "\n",
            cpu->csr.mstatus, cpu->csr.mie, cpu->csr.mtvec, cpu->csr.mscratch);
    fprintf(out, "  mepc=0x%08" PRIx32 "  mcause=0x%08" PRIx32
                 "  mtval=0x%08" PRIx32 "\n",
            cpu->csr.mepc, cpu->csr.mcause, cpu->csr.mtval);
}

void cpu_dump_itrace_ring(const Cpu *cpu, FILE *out) {
    fprintf(out, "=== Recent Instructions (last %" PRIu32 ") ===\n", cpu->ring_count);
    if (cpu->ring_count == 0u) {
        fprintf(out, "  (none)\n");
        return;
    }
    uint32_t start = (cpu->ring_head + CPU_ITRACE_RING_SIZE - cpu->ring_count)
                     & (CPU_ITRACE_RING_SIZE - 1u);
    for (uint32_t i = 0u; i < cpu->ring_count; i++) {
        const ItraceEntry *e = &cpu->ring[(start + i) & (CPU_ITRACE_RING_SIZE - 1u)];
        fprintf(out, "  #%" PRIu64 " pc=0x%08" PRIx32 " insn=0x%08" PRIx32 "  %s\n",
                e->seq, e->pc, e->insn, insn_mnemonic(e->insn));
    }
}

void cpu_dump_fault(const Cpu *cpu, FILE *out) {
    fprintf(out, "[emu] FAULT: %s (mcause=%" PRIu32 ", 0x%08" PRIx32 ") "
                 "at pc=0x%08" PRIx32 " mtval=0x%08" PRIx32 " (instret=%" PRIu64 ")\n",
            cpu_mcause_name(cpu->fault_mcause),
            cpu->fault_mcause, cpu->fault_mcause,
            cpu->fault_pc, cpu->fault_mtval, cpu->instret);
    cpu_dump_itrace_ring(cpu, out);
    cpu_dump_regs(cpu, out);
}
