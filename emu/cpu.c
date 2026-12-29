/*
 * cpu.c - Pure C11 RV32IM CPU core (M1 + M2 batched polling & fast path).
 *
 * Implements:
 *   - Full RV32I base integer ISA (37 instructions, FENCE funct3==0 as NOP)
 *   - Full RV32M multiply/divide extension (8 instructions, exact spec edge cases)
 *   - Minimal SYSTEM: EBREAK graceful halt, ECALL fault (mcause=11), read-only
 *     mhartid (0xF14) via CSRRS/CSRRC rs1==0 or CSRRSI/CSRRCI uimm==0
 *   - Strict illegal-instruction, alignment, and access-fault reporting with
 *     circular itrace ring buffer and 32-GPR register dump on stderr.
 *   - Inline RAM/FB fast paths + batched host event polling (CPU_EVENT_POLL_INTERVAL)
 *     to achieve >= 25 MIPS at -O2 without sacrificing readability.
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

/* ---- Minimal CSRs / SYSTEM constants ---- */
#define CSR_MHARTID     0xF14u
#define INSN_ECALL      0x00000073u
#define INSN_EBREAK     0x00100073u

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

/* ---- Inline little-endian memory fast paths ---- */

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

static inline bool fast_fetch32(const Bus *bus, uint32_t addr,
                                uint32_t *insn_out, uint32_t *mcause_out) {
    if ((addr & 3u) != 0u) {
        *mcause_out = CAUSE_INSN_MISALIGNED;
        return false;
    }
    uint32_t off = addr - KERNEL_RAM_BASE;
    if (off > (KERNEL_RAM_SIZE - 4u)) {
        *mcause_out = CAUSE_INSN_ACCESS_FAULT;
        return false;
    }
    *insn_out = fast_read_le(bus->ram, off, 4u);
    return true;
}

static inline bool fast_load(Bus *bus, uint32_t addr, uint32_t size,
                             uint32_t *val_out, uint32_t *mcause_out) {
    if ((addr & (size - 1u)) != 0u) {
        *mcause_out = CAUSE_LOAD_MISALIGNED;
        return false;
    }
    uint32_t ram_off = addr - KERNEL_RAM_BASE;
    if (ram_off <= (KERNEL_RAM_SIZE - size)) {
        *val_out = fast_read_le(bus->ram, ram_off, size);
        return true;
    }
    uint32_t fb_off = addr - FB_BASE;
    if (fb_off <= (FB_SIZE - size)) {
        *val_out = fast_read_le(bus->fb, fb_off, size);
        return true;
    }
    return bus_load(bus, addr, size, val_out, mcause_out);
}

/*
 * Inline store fast path. Sets *mmio_hit_out = true when dispatched to bus_store
 * so callers only check bus->halted / bus->quit on MMIO writes.
 */
static inline bool fast_store(Bus *bus, uint32_t addr, uint32_t size,
                              uint32_t val, uint32_t *mcause_out,
                              bool *mmio_hit_out) {
    if ((addr & (size - 1u)) != 0u) {
        *mcause_out = CAUSE_STORE_MISALIGNED;
        return false;
    }
    uint32_t ram_off = addr - KERNEL_RAM_BASE;
    if (ram_off <= (KERNEL_RAM_SIZE - size)) {
        fast_write_le(bus->ram, ram_off, size, val);
        return true;
    }
    uint32_t fb_off = addr - FB_BASE;
    if (fb_off <= (FB_SIZE - size)) {
        fast_write_le(bus->fb, fb_off, size, val);
        return true;
    }
    *mmio_hit_out = true;
    return bus_store(bus, addr, size, val, mcause_out);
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

static void cpu_raise_fault(Cpu *cpu, uint32_t mcause, uint32_t pc,
                            uint32_t mtval) {
    cpu->halted = true;
    cpu->stop_reason = CPU_STOP_FAULT;
    cpu->exit_code = 1;
    cpu->fault_mcause = mcause;
    cpu->fault_pc = pc;
    cpu->fault_mtval = mtval;
}

static const char *insn_mnemonic(uint32_t insn) {
    uint32_t opcode = insn & 0x7Fu;
    uint32_t funct3 = (insn >> 12) & 0x7u;
    uint32_t rs1    = (insn >> 15) & 0x1Fu;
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
        if ((funct3 == 2u || funct3 == 3u || funct3 == 6u || funct3 == 7u) &&
            ((insn >> 20) == CSR_MHARTID) && rs1 == 0u) {
            return "csrr";
        }
        return "system/illegal";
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
        fprintf(stderr, "[itrace] #%" PRIu64 " pc=0x%08" PRIx32 " insn=0x%08" PRIx32 "  %s\n",
                cpu->instret, pc, insn, insn_mnemonic(insn));
    }
}

void cpu_init(Cpu *cpu, uint32_t reset_pc, bool itrace_enabled) {
    memset(cpu, 0, sizeof(*cpu));
    cpu->pc = reset_pc;
    cpu->itrace_enabled = itrace_enabled;
}

static inline bool cpu_step_inline(Cpu *cpu, Bus *bus, bool print_trace) {
    const uint32_t pc = cpu->pc;
    uint32_t insn = 0u;
    uint32_t cause = 0u;

    if (!fast_fetch32(bus, pc, &insn, &cause)) {
        cpu_raise_fault(cpu, cause, pc, pc);
        return false;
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
            cpu_raise_fault(cpu, CAUSE_INSN_MISALIGNED, pc, target);
            return false;
        }
        cpu_set_reg(cpu, rd, pc + 4u);
        next_pc = target;
        break;
    }

    case OPCODE_JALR: {
        if (funct3 != 0u) {
            cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            return false;
        }
        uint32_t target = (v1 + decode_imm_i(insn)) & ~1u;
        if ((target & 3u) != 0u) {
            cpu_raise_fault(cpu, CAUSE_INSN_MISALIGNED, pc, target);
            return false;
        }
        cpu_set_reg(cpu, rd, pc + 4u);
        next_pc = target;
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
            cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            return false;
        }
        if (taken) {
            uint32_t target = pc + decode_imm_b(insn);
            if ((target & 3u) != 0u) {
                cpu_raise_fault(cpu, CAUSE_INSN_MISALIGNED, pc, target);
                return false;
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
            if (!fast_load(bus, addr, 1u, &raw, &cause)) {
                cpu_raise_fault(cpu, cause, pc, addr);
                return false;
            }
            result = sext_u32(raw & 0xFFu, 8u);
            break;
        case 1u: /* LH */
            if (!fast_load(bus, addr, 2u, &raw, &cause)) {
                cpu_raise_fault(cpu, cause, pc, addr);
                return false;
            }
            result = sext_u32(raw & 0xFFFFu, 16u);
            break;
        case 2u: /* LW */
            if (!fast_load(bus, addr, 4u, &raw, &cause)) {
                cpu_raise_fault(cpu, cause, pc, addr);
                return false;
            }
            result = raw;
            break;
        case 4u: /* LBU */
            if (!fast_load(bus, addr, 1u, &raw, &cause)) {
                cpu_raise_fault(cpu, cause, pc, addr);
                return false;
            }
            result = raw & 0xFFu;
            break;
        case 5u: /* LHU */
            if (!fast_load(bus, addr, 2u, &raw, &cause)) {
                cpu_raise_fault(cpu, cause, pc, addr);
                return false;
            }
            result = raw & 0xFFFFu;
            break;
        default:
            cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            return false;
        }
        cpu_set_reg(cpu, rd, result);
        break;
    }

    case OPCODE_STORE: {
        uint32_t addr = v1 + decode_imm_s(insn);
        bool mmio_hit = false;

        switch (funct3) {
        case 0u: /* SB */
            if (!fast_store(bus, addr, 1u, v2, &cause, &mmio_hit)) {
                cpu_raise_fault(cpu, cause, pc, addr);
                return false;
            }
            break;
        case 1u: /* SH */
            if (!fast_store(bus, addr, 2u, v2, &cause, &mmio_hit)) {
                cpu_raise_fault(cpu, cause, pc, addr);
                return false;
            }
            break;
        case 2u: /* SW */
            if (!fast_store(bus, addr, 4u, v2, &cause, &mmio_hit)) {
                cpu_raise_fault(cpu, cause, pc, addr);
                return false;
            }
            break;
        default:
            cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            return false;
        }

        if (mmio_hit) {
            if (bus->halted) {
                cpu->pc = next_pc;
                cpu->instret++;
                cpu->halted = true;
                cpu->stop_reason = CPU_STOP_HALT;
                cpu->exit_code = bus->halt_code;
                return false;
            }
            if (bus->quit) {
                cpu->pc = next_pc;
                cpu->instret++;
                cpu->halted = true;
                cpu->stop_reason = CPU_STOP_QUIT;
                cpu->exit_code = 0;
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
                cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
                return false;
            }
            res = v1 << shamt;
            break;
        case 5u:                                                          /* SRLI / SRAI */
            if (funct7 == 0x00u) {
                res = v1 >> shamt;
            } else if (funct7 == 0x20u) {
                res = sra_u32(v1, shamt);
            } else {
                cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
                return false;
            }
            break;
        default:
            cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            return false;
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
                cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
                return false;
            }
        } else if (funct7 == 0x20u) {
            if (funct3 == 0u) {
                res = v1 - v2;                                            /* SUB  */
            } else if (funct3 == 5u) {
                res = sra_u32(v1, v2 & 31u);                              /* SRA  */
            } else {
                cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
                return false;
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
                cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
                return false;
            }
        } else {
            cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            return false;
        }
        cpu_set_reg(cpu, rd, res);
        break;
    }

    case OPCODE_MISC_MEM:
        /* FENCE (funct3 == 0) is a NOP on an in-order single-hart emulator. */
        if (funct3 == 0u) {
            break;
        }
        cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
        return false;

    case OPCODE_SYSTEM:
        if (insn == INSN_EBREAK) {
            cpu->pc = next_pc;
            cpu->instret++;
            cpu->halted = true;
            cpu->stop_reason = CPU_STOP_EBREAK;
            cpu->exit_code = 0;
            fprintf(stderr, "[emu] EBREAK halt at pc=0x%08" PRIx32 " (instret=%" PRIu64 ")\n",
                    pc, cpu->instret);
            return false;
        }
        if (insn == INSN_ECALL) {
            cpu_raise_fault(cpu, CAUSE_ECALL_M, pc, 0u);
            return false;
        }
        /* Minimal Zicsr: read-only mhartid (0xF14) via CSRRS/CSRRC (rs1==0)
         * or CSRRSI/CSRRCI (uimm==0). Any write or other CSR is illegal. */
        if ((funct3 == 2u || funct3 == 3u || funct3 == 6u || funct3 == 7u) &&
            ((insn >> 20) == CSR_MHARTID) && rs1 == 0u) {
            cpu_set_reg(cpu, rd, 0u);
            break;
        }
        cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
        return false;

    default:
        cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
        return false;
    }

    cpu->pc = next_pc;
    cpu->instret++;
    return true;
}

bool cpu_step(Cpu *cpu, Bus *bus) {
    if (cpu->halted) {
        return false;
    }
    return cpu_step_inline(cpu, bus, cpu->itrace_enabled);
}

void cpu_run(Cpu *cpu, Bus *bus, uint64_t max_insts) {
    while (!cpu->halted) {
        if (max_insts > 0u && cpu->instret >= max_insts) {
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
                if (!cpu_step_inline(cpu, bus, true)) {
                    return;
                }
            }
        } else {
            for (uint64_t i = 0u; i < batch; i++) {
                if (!cpu_step_inline(cpu, bus, false)) {
                    return;
                }
            }
        }

        if (max_insts > 0u && cpu->instret >= max_insts) {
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
            return;
        }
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
    case CAUSE_ECALL_M:            return "Environment Call from M-mode";
    default:                       return "Unknown Exception";
    }
}

void cpu_dump_regs(const Cpu *cpu, FILE *out) {
    fprintf(out, "=== CPU Registers (pc=0x%08" PRIx32 ", instret=%" PRIu64 ") ===\n",
            cpu->pc, cpu->instret);
    for (uint32_t i = 0u; i < 32u; i += 4u) {
        fprintf(out, "  x%-2u/%-4s=0x%08" PRIx32 "  x%-2u/%-4s=0x%08" PRIx32
                     "  x%-2u/%-4s=0x%08" PRIx32 "  x%-2u/%-4s=0x%08" PRIx32 "\n",
                i,      REG_ABI_NAMES[i],      cpu->x[i],
                i + 1u, REG_ABI_NAMES[i + 1u], cpu->x[i + 1u],
                i + 2u, REG_ABI_NAMES[i + 2u], cpu->x[i + 2u],
                i + 3u, REG_ABI_NAMES[i + 3u], cpu->x[i + 3u]);
    }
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
