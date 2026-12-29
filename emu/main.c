/*
 * main.c - CLI entrypoint for MyComputer RV32IM emulator (pure C11).
 *
 * Hand-written argv parser (no POSIX getopt/strdup/<unistd.h>).
 * stdout is strictly reserved for guest MMIO_UART_TX output; all emulator
 * diagnostics, itrace, and register dumps go to stderr.
 */
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bus.h"
#include "cpu.h"
#include "loader.h"

static void print_usage(FILE *out, const char *prog) {
    fprintf(out,
            "Usage: %s [options] <kernel.elf>\n"
            "\n"
            "Options:\n"
            "  --itrace          Print every executed instruction to stderr (default: off)\n"
            "  --dump-regs       Dump 32 GPRs to stderr on normal halt as well\n"
            "  --max-insts <N>   Stop with non-zero exit if N instructions are executed\n"
            "  -h, --help        Show this help message and exit\n",
            prog);
}

static bool parse_u64(const char *s, uint64_t *out) {
    if (s == NULL || s[0] < '0' || s[0] > '9') {
        return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') {
        return false;
    }
    *out = (uint64_t)v;
    return true;
}

int main(int argc, char **argv) {
    const char *prog = (argc > 0 && argv[0] != NULL) ? argv[0] : "mycomputer";
    bool itrace = false;
    bool dump_regs = false;
    uint64_t max_insts = 0u;
    bool has_max_insts = false;
    const char *elf_path = NULL;
    bool end_of_opts = false;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!end_of_opts && strcmp(arg, "--") == 0) {
            end_of_opts = true;
            continue;
        }
        if (!end_of_opts && arg[0] == '-' && arg[1] != '\0') {
            if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
                print_usage(stdout, prog);
                return 0;
            }
            if (strcmp(arg, "--itrace") == 0) {
                itrace = true;
                continue;
            }
            if (strcmp(arg, "--dump-regs") == 0) {
                dump_regs = true;
                continue;
            }
            if (strcmp(arg, "--max-insts") == 0) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "[emu] ERROR: --max-insts requires an argument\n");
                    print_usage(stderr, prog);
                    return 2;
                }
                i++;
                if (!parse_u64(argv[i], &max_insts) || max_insts == 0u) {
                    fprintf(stderr, "[emu] ERROR: invalid --max-insts value '%s'\n",
                            argv[i]);
                    return 2;
                }
                has_max_insts = true;
                continue;
            }
            if (strncmp(arg, "--max-insts=", 12u) == 0) {
                const char *val = arg + 12u;
                if (!parse_u64(val, &max_insts) || max_insts == 0u) {
                    fprintf(stderr, "[emu] ERROR: invalid --max-insts value '%s'\n", val);
                    return 2;
                }
                has_max_insts = true;
                continue;
            }
            fprintf(stderr, "[emu] ERROR: unknown option '%s'\n", arg);
            print_usage(stderr, prog);
            return 2;
        }

        if (elf_path != NULL) {
            fprintf(stderr, "[emu] ERROR: unexpected extra argument '%s'\n", arg);
            print_usage(stderr, prog);
            return 2;
        }
        elf_path = arg;
    }

    if (elf_path == NULL) {
        fprintf(stderr, "[emu] ERROR: missing <kernel.elf> path\n");
        print_usage(stderr, prog);
        return 2;
    }

    Bus bus;
    if (!bus_init(&bus)) {
        return 1;
    }

    uint32_t entry_pc = 0u;
    if (!loader_load_elf(&bus, elf_path, &entry_pc)) {
        bus_destroy(&bus);
        return 1;
    }

    Cpu cpu;
    cpu_init(&cpu, entry_pc, itrace);
    cpu_run(&cpu, &bus, has_max_insts ? max_insts : 0u);

    fflush(stdout);

    if (cpu.stop_reason == CPU_STOP_FAULT) {
        cpu_dump_fault(&cpu, stderr);
    } else if (cpu.stop_reason == CPU_STOP_MAX_INSTS) {
        fprintf(stderr, "[emu] ERROR: max-insts limit (%" PRIu64
                        ") reached at pc=0x%08" PRIx32 "\n",
                max_insts, cpu.pc);
        cpu_dump_itrace_ring(&cpu, stderr);
        cpu_dump_regs(&cpu, stderr);
    } else if (dump_regs) {
        cpu_dump_regs(&cpu, stderr);
    }

    int exit_code = cpu.exit_code;
    bus_destroy(&bus);
    return exit_code;
}
