/*
 * cpu.c - Pure C11 RV32IM CPU core (M1).
 *
 * Implements:
 *   - Full RV32I base integer ISA (37 instructions, FENCE funct3==0 as NOP)
 *   - Full RV32M multiply/divide extension (8 instructions, exact spec edge cases)
 *   - M1 SYSTEM: EBREAK graceful halt, ECALL fault (mcause=11), read-only
 *     mhartid (0xF14) via CSRRS/CSRRC rs1==0 or CSRRSI/CSRRCI uimm==0
 *   - Strict illegal-instruction, alignment, and access-fault reporting with
 *     circular itrace ring buffer and 32-GPR register dump on stderr.
 */
#include "cpu.h"

#include <inttypes.h>
#include <string.h>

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

/* ---- M1 minimal CSRs / SYSTEM constants ---- */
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
    if (rd != 0u) {
        cpu->x[rd] = val;
    }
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

static void itrace_record(Cpu *cpu, uint32_t pc, uint32_t insn) {
    cpu->ring[cpu->ring_head].pc = pc;
    cpu->ring[cpu->ring_head].insn = insn;
    cpu->ring[cpu->ring_head].seq = cpu->instret;
    cpu->ring_head = (cpu->ring_head + 1u) % CPU_ITRACE_RING_SIZE;
    if (cpu->ring_count < CPU_ITRACE_RING_SIZE) {
        cpu->ring_count++;
    }

    if (cpu->itrace_enabled) {
        fprintf(stderr, "[itrace] #%" PRIu64 " pc=0x%08" PRIx32 " insn=0x%08" PRIx32 "  %s\n",
                cpu->instret, pc, insn, insn_mnemonic(insn));
    }
}

void cpu_init(Cpu *cpu, uint32_t reset_pc, bool itrace_enabled) {
    memset(cpu, 0, sizeof(*cpu));
    cpu->pc = reset_pc;
    cpu->itrace_enabled = itrace_enabled;
}

bool cpu_step(Cpu *cpu, Bus *bus) {
    if (cpu->halted) {
        return false;
    }

    const uint32_t pc = cpu->pc;
    uint32_t insn = 0u;
    uint32_t cause = 0u;

    if (!bus_fetch32(bus, pc, &insn, &cause)) {
        cpu_raise_fault(cpu, cause, pc, pc);
        return false;
    }

    itrace_record(cpu, pc, insn);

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
        uint32_t size = 0u;

        switch (funct3) {
        case 0u: size = 1u; break; /* LB  */
        case 1u: size = 2u; break; /* LH  */
        case 2u: size = 4u; break; /* LW  */
        case 4u: size = 1u; break; /* LBU */
        case 5u: size = 2u; break; /* LHU */
        default:
            cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            return false;
        }

        if (!bus_load(bus, addr, size, &raw, &cause)) {
            cpu_raise_fault(cpu, cause, pc, addr);
            return false;
        }

        switch (funct3) {
        case 0u: result = sext_u32(raw & 0xFFu, 8u); break;
        case 1u: result = sext_u32(raw & 0xFFFFu, 16u); break;
        case 2u: result = raw; break;
        case 4u: result = raw & 0xFFu; break;
        case 5u: result = raw & 0xFFFFu; break;
        default: break;
        }
        cpu_set_reg(cpu, rd, result);
        break;
    }

    case OPCODE_STORE: {
        uint32_t addr = v1 + decode_imm_s(insn);
        uint32_t size = 0u;
        switch (funct3) {
        case 0u: size = 1u; break; /* SB */
        case 1u: size = 2u; break; /* SH */
        case 2u: size = 4u; break; /* SW */
        default:
            cpu_raise_fault(cpu, CAUSE_ILLEGAL_INSN, pc, insn);
            return false;
        }

        if (!bus_store(bus, addr, size, v2, &cause)) {
            cpu_raise_fault(cpu, cause, pc, addr);
            return false;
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
        /* Minimal M1 Zicsr: read-only mhartid (0xF14) via CSRRS/CSRRC (rs1==0)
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

    if (bus->halted) {
        cpu->halted = true;
        cpu->stop_reason = CPU_STOP_HALT;
        cpu->exit_code = bus->halt_code;
        return false;
    }
    return true;
}

void cpu_run(Cpu *cpu, Bus *bus, uint64_t max_insts) {
    while (!cpu->halted) {
        if (max_insts > 0u && cpu->instret >= max_insts) {
            cpu->halted = true;
            cpu->stop_reason = CPU_STOP_MAX_INSTS;
            cpu->exit_code = 1;
            return;
        }
        cpu_step(cpu, bus);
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
                     % CPU_ITRACE_RING_SIZE;
    for (uint32_t i = 0u; i < cpu->ring_count; i++) {
        const ItraceEntry *e = &cpu->ring[(start + i) % CPU_ITRACE_RING_SIZE];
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
