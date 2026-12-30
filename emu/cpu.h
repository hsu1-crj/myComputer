/*
 * cpu.h - RV32IM + Zicsr + M/U privilege CPU state and interface (M3).
 */
#ifndef EMU_CPU_H
#define EMU_CPU_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "bus.h"
#include "csr.h"

#define CPU_ITRACE_RING_SIZE    32u
#define CPU_EVENT_POLL_INTERVAL 16384u

typedef struct {
    uint32_t pc;
    uint32_t insn;
    uint64_t seq;
} ItraceEntry;

typedef enum {
    CPU_STOP_NONE = 0,
    CPU_STOP_HALT,
    CPU_STOP_EBREAK,
    CPU_STOP_FAULT,
    CPU_STOP_MAX_INSTS,
    CPU_STOP_QUIT
} CpuStopReason;

typedef struct {
    uint32_t      x[32];
    uint32_t      pc;
    uint64_t      instret;
    uint64_t      syscall_count;   /* ECALL from U-mode (guest syscalls) */
    uint64_t      timer_irq_count; /* M-mode timer interrupts taken      */
    CsrFile       csr;

    bool          halted;
    CpuStopReason stop_reason;
    int           exit_code;

    uint32_t      fault_mcause;
    uint32_t      fault_pc;
    uint32_t      fault_mtval;

    bool          itrace_enabled;
    ItraceEntry   ring[CPU_ITRACE_RING_SIZE];
    uint32_t      ring_head;
    uint32_t      ring_count;
} Cpu;

void cpu_init(Cpu *cpu, uint32_t reset_pc, bool itrace_enabled);

/* Execute a single instruction or trap. Returns false when CPU has halted/faulted/quit. */
bool cpu_step(Cpu *cpu, Bus *bus);

/* Run until halt, quit, fault, or max_insts (0 = unlimited). */
void cpu_run(Cpu *cpu, Bus *bus, uint64_t max_insts);

/* Diagnostic output helpers (caller passes stderr). */
const char *cpu_mcause_name(uint32_t mcause);
void cpu_dump_regs(const Cpu *cpu, FILE *out);
void cpu_dump_itrace_ring(const Cpu *cpu, FILE *out);
void cpu_dump_fault(const Cpu *cpu, FILE *out);

#endif /* EMU_CPU_H */
