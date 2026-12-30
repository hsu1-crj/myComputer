/*
 * main.c - CLI entrypoint for MyComputer RV32IM+Zicsr emulator (M3, pure C11).
 *
 * Hand-written pure C11 argv parser (zero POSIX-only APIs).
 * stdout is strictly reserved for guest MMIO_UART_TX output; all emulator
 * diagnostics, itrace, register dumps, and --stats output go to stderr.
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
#include "dev_sdl.h"
#include "loader.h"

static void print_usage(FILE *out, const char *prog) {
    fprintf(out,
            "Usage: %s [options] <kernel.elf>\n"
            "\n"
            "Options:\n"
            "  -r <path>                 Add file to RomFS at 0x8100_0000 (repeatable)\n"
            "  -r <name>=<path>          Add file to RomFS under explicit name (repeatable)\n"
            "  --mtime-div <N>           CLINT mtime ticks every N retired insts (default: 1)\n"
            "  --itrace                  Print every executed instruction to stderr (default: off)\n"
            "  --dump-regs               Dump GPRs and CSRs to stderr on normal halt as well\n"
            "  --max-insts <N>           Stop with non-zero exit if N instructions are executed\n"
            "  --headless                Disable SDL2 window creation (headless regression mode)\n"
            "  --dump-fb <path>          Write PPM (P6) snapshot on framebuffer present\n"
            "  --dump-fb-seq <prefix>    Write <prefix>_NNN.ppm on each framebuffer present\n"
            "  --inject-keys <k1,k2,...> Scripted key sequence injected on framebuffer presents\n"
            "  --stats                   Print wall time, instret, and MIPS to stderr on exit\n"
            "  -h, --help                Show this help message and exit\n",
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

static bool match_opt_value(int argc, char **argv, int *idx, const char *name,
                            const char **val_out, bool *missing_arg_out) {
    const char *arg = argv[*idx];
    size_t nlen = strlen(name);

    if (strcmp(arg, name) == 0) {
        if (*idx + 1 >= argc) {
            *missing_arg_out = true;
            return true;
        }
        (*idx)++;
        *val_out = argv[*idx];
        return true;
    }
    if (strncmp(arg, name, nlen) == 0 && arg[nlen] == '=') {
        *val_out = arg + nlen + 1u;
        return true;
    }
    return false;
}

int main(int argc, char **argv) {
    const char *prog = (argc > 0 && argv[0] != NULL) ? argv[0] : "mycomputer";
    bool itrace = false;
    bool dump_regs = false;
    bool show_stats = false;
    uint64_t max_insts = 0u;
    bool has_max_insts = false;
    uint64_t mtime_div = 1u;
    const char *elf_path = NULL;
    bool end_of_opts = false;

    const char **romfs_specs = NULL;
    size_t romfs_count = 0u;
    if (argc > 1) {
        romfs_specs = (const char **)malloc((size_t)argc * sizeof(const char *));
        if (romfs_specs == NULL) {
            fprintf(stderr, "[emu] ERROR: out of memory parsing arguments\n");
            return 1;
        }
    }

    DevSdlConfig dev_cfg;
    memset(&dev_cfg, 0, sizeof(dev_cfg));

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!end_of_opts && strcmp(arg, "--") == 0) {
            end_of_opts = true;
            continue;
        }
        if (!end_of_opts && arg[0] == '-' && arg[1] != '\0') {
            const char *opt_val = NULL;
            bool missing_arg = false;

            if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
                print_usage(stdout, prog);
                free(romfs_specs);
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
            if (strcmp(arg, "--headless") == 0) {
                dev_cfg.headless = true;
                continue;
            }
            if (strcmp(arg, "--stats") == 0) {
                show_stats = true;
                continue;
            }
            if (match_opt_value(argc, argv, &i, "-r", &opt_val, &missing_arg)) {
                if (missing_arg || opt_val[0] == '\0') {
                    fprintf(stderr, "[emu] ERROR: -r requires <path> or <name>=<path>\n");
                    print_usage(stderr, prog);
                    free(romfs_specs);
                    return 2;
                }
                romfs_specs[romfs_count++] = opt_val;
                continue;
            }
            if (match_opt_value(argc, argv, &i, "--mtime-div", &opt_val, &missing_arg)) {
                if (missing_arg) {
                    fprintf(stderr, "[emu] ERROR: --mtime-div requires an argument\n");
                    print_usage(stderr, prog);
                    free(romfs_specs);
                    return 2;
                }
                if (!parse_u64(opt_val, &mtime_div) || mtime_div == 0u) {
                    fprintf(stderr, "[emu] ERROR: invalid --mtime-div value '%s' (must be >= 1)\n",
                            opt_val);
                    free(romfs_specs);
                    return 2;
                }
                continue;
            }
            if (match_opt_value(argc, argv, &i, "--max-insts", &opt_val, &missing_arg)) {
                if (missing_arg) {
                    fprintf(stderr, "[emu] ERROR: --max-insts requires an argument\n");
                    print_usage(stderr, prog);
                    free(romfs_specs);
                    return 2;
                }
                if (!parse_u64(opt_val, &max_insts) || max_insts == 0u) {
                    fprintf(stderr, "[emu] ERROR: invalid --max-insts value '%s'\n",
                            opt_val);
                    free(romfs_specs);
                    return 2;
                }
                has_max_insts = true;
                continue;
            }
            if (match_opt_value(argc, argv, &i, "--dump-fb", &opt_val, &missing_arg)) {
                if (missing_arg || opt_val[0] == '\0') {
                    fprintf(stderr, "[emu] ERROR: --dump-fb requires a non-empty path\n");
                    print_usage(stderr, prog);
                    free(romfs_specs);
                    return 2;
                }
                dev_cfg.dump_fb_path = opt_val;
                continue;
            }
            if (match_opt_value(argc, argv, &i, "--dump-fb-seq", &opt_val, &missing_arg)) {
                if (missing_arg || opt_val[0] == '\0') {
                    fprintf(stderr, "[emu] ERROR: --dump-fb-seq requires a non-empty prefix\n");
                    print_usage(stderr, prog);
                    free(romfs_specs);
                    return 2;
                }
                dev_cfg.dump_fb_seq_prefix = opt_val;
                continue;
            }
            if (match_opt_value(argc, argv, &i, "--inject-keys", &opt_val, &missing_arg)) {
                if (missing_arg) {
                    fprintf(stderr, "[emu] ERROR: --inject-keys requires an argument\n");
                    print_usage(stderr, prog);
                    free(romfs_specs);
                    return 2;
                }
                dev_cfg.inject_keys = opt_val;
                continue;
            }

            fprintf(stderr, "[emu] ERROR: unknown option '%s'\n", arg);
            print_usage(stderr, prog);
            free(romfs_specs);
            return 2;
        }

        if (elf_path != NULL) {
            fprintf(stderr, "[emu] ERROR: unexpected extra argument '%s'\n", arg);
            print_usage(stderr, prog);
            free(romfs_specs);
            return 2;
        }
        elf_path = arg;
    }

    if (elf_path == NULL) {
        fprintf(stderr, "[emu] ERROR: missing <kernel.elf> path\n");
        print_usage(stderr, prog);
        free(romfs_specs);
        return 2;
    }

    DevSdl *dev = dev_sdl_create(&dev_cfg);
    if (dev == NULL) {
        fprintf(stderr, "[emu] ERROR: failed to initialize host device backend\n");
        free(romfs_specs);
        return 1;
    }

    Bus bus;
    if (!bus_init(&bus, dev, mtime_div)) {
        dev_sdl_destroy(dev);
        free(romfs_specs);
        return 1;
    }

    if (!loader_build_romfs(&bus, romfs_specs, romfs_count)) {
        bus_destroy(&bus);
        dev_sdl_destroy(dev);
        free(romfs_specs);
        return 1;
    }
    free(romfs_specs);
    romfs_specs = NULL;

    uint32_t entry_pc = 0u;
    if (!loader_load_elf(&bus, elf_path, &entry_pc)) {
        bus_destroy(&bus);
        dev_sdl_destroy(dev);
        return 1;
    }

    Cpu cpu;
    cpu_init(&cpu, entry_pc, itrace);

    uint64_t t_start_us = dev_sdl_time_us(dev);
    cpu_run(&cpu, &bus, has_max_insts ? max_insts : 0u);
    uint64_t t_end_us = dev_sdl_time_us(dev);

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

    if (show_stats) {
        uint64_t elapsed_us = (t_end_us >= t_start_us) ? (t_end_us - t_start_us) : 0u;
        double wall_ms = (double)elapsed_us / 1000.0;
        double mips = (elapsed_us > 0u) ? ((double)cpu.instret / (double)elapsed_us) : 0.0;
        fprintf(stderr,
                "[emu] stats: instret=%" PRIu64 " wall_us=%" PRIu64
                " (%.3f ms) MIPS=%.2f presents=%" PRIu64 "\n",
                cpu.instret, elapsed_us, wall_ms, mips,
                dev_sdl_present_count(dev));
    }

    int exit_code = cpu.exit_code;
    bus_destroy(&bus);
    dev_sdl_destroy(dev);
    return exit_code;
}
