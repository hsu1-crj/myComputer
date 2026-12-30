# MyComputer Top-Level Makefile (M0 + M1 + M2 + M3)

HOST_CC       := clang
GUEST_CC      := clang
OBJDUMP       := llvm-objdump
OBJCOPY       := llvm-objcopy

CFLAGS_HOST   := -std=c11 -Wall -Wextra -Werror -Icommon
CFLAGS_GUEST  := --target=riscv32 -march=rv32im_zicsr -mabi=ilp32 -mstrict-align -mno-relax -ffreestanding -nostdlib -O2 -Wall -Wextra -Icommon
LDFLAGS_KERN  := -fuse-ld=lld -nostdlib -T guest/common/link_kernel.ld
LDFLAGS_USER  := -fuse-ld=lld -nostdlib -T guest/common/link_user.ld

BUILD_DIR     := build
COMMON_HDRS   := $(sort $(wildcard common/*.h))

EMU_BIN       := $(BUILD_DIR)/mycomputer
EMU_SRCS      := emu/bus.c emu/cache.c emu/clint.c emu/cpu.c emu/csr.c emu/dev_sdl.c emu/loader.c emu/main.c emu/stats.c
EMU_HDRS      := emu/bus.h emu/cache.h emu/clint.h emu/cpu.h emu/csr.h emu/dev_sdl.h emu/loader.h emu/stats.h

SLIDES_ELF      := $(BUILD_DIR)/slides.elf
SLIDES_OBJS     = $(USER_COMMON_OBJS) $(BUILD_DIR)/slides_qoi.o $(BUILD_DIR)/slides_main.o
INFER_ELF       := $(BUILD_DIR)/infer.elf
INFER_OBJS      = $(USER_COMMON_OBJS) $(BUILD_DIR)/infer_cnn.o $(BUILD_DIR)/infer_main.o
INFER_BENCH_ELF := $(BUILD_DIR)/m5_infer_bench.elf
INFER_BENCH_OBJS = $(USER_COMMON_OBJS) $(BUILD_DIR)/infer_cnn.o $(BUILD_DIR)/infer_bench_main.o
M4_ASSETS       := $(BUILD_DIR)/slides.pack $(BUILD_DIR)/model.bin $(BUILD_DIR)/mnist_samples.bin
M4_ELFS         := $(SLIDES_ELF) $(INFER_ELF)

# SDL2: default build uses real SDL2 via pkg-config. `make EMU_NO_SDL=1` builds a
# window-less emulator (-DMYCOMPUTER_NO_SDL) for hosts without SDL2-devel.
EMU_NO_SDL    ?= 0
EMU_FLAGS_STAMP := $(BUILD_DIR)/.emu_flags
ifeq ($(EMU_NO_SDL),1)
SDL_CFLAGS    := -DMYCOMPUTER_NO_SDL
SDL_LIBS      :=
SDL_MODE      := nosdl
else
SDL_CFLAGS    := $(shell pkg-config --cflags sdl2 2>/dev/null)
SDL_LIBS      := $(shell pkg-config --libs sdl2 2>/dev/null)
SDL_MODE      := sdl2
endif

KERN_SMOKE_ELF  := $(BUILD_DIR)/m0_kernel_smoke.elf
USER_SMOKE_ELF  := $(BUILD_DIR)/m0_user_smoke.elf
M0_ELFS         := $(KERN_SMOKE_ELF) $(USER_SMOKE_ELF)

KERN_SMOKE_OBJS := $(BUILD_DIR)/start_kernel.o $(BUILD_DIR)/m0_kernel_smoke.o
USER_SMOKE_OBJS := $(BUILD_DIR)/crt0_user.o $(BUILD_DIR)/m0_user_smoke.o

M1_DEMO_ELF     := $(BUILD_DIR)/m1_demo.elf
M1_DEMO_OBJS    := $(BUILD_DIR)/start_kernel.o \
                   $(BUILD_DIR)/string.o \
                   $(BUILD_DIR)/printf.o \
                   $(BUILD_DIR)/putchar_uart.o \
                   $(BUILD_DIR)/m1_demo.o

M2_DEMO_ELF     := $(BUILD_DIR)/m2_demo.elf
M2_BENCH_ELF    := $(BUILD_DIR)/m2_bench.elf
M2_COMMON_OBJS  := $(BUILD_DIR)/start_kernel.o \
                   $(BUILD_DIR)/string.o \
                   $(BUILD_DIR)/printf.o \
                   $(BUILD_DIR)/putchar_uart.o \
                   $(BUILD_DIR)/gfx.o
M2_DEMO_OBJS    := $(M2_COMMON_OBJS) $(BUILD_DIR)/m2_demo.o
M2_BENCH_OBJS   := $(M2_COMMON_OBJS) $(BUILD_DIR)/m2_bench.o
M2_ELFS         := $(M2_DEMO_ELF) $(M2_BENCH_ELF)

M5BENCH_ELF     := $(BUILD_DIR)/m5bench.elf
M5BENCH_OBJS    := $(BUILD_DIR)/start_kernel.o \
                   $(BUILD_DIR)/string.o \
                   $(BUILD_DIR)/printf.o \
                   $(BUILD_DIR)/putchar_uart.o \
                   $(BUILD_DIR)/m5bench_main.o

# Per-kernel variants for M5-A2: each runs exactly one GEMM config so the
# emulator's per-process D-Cache stats describe that kernel alone
# (build rules further down).
M5BENCH_CFGS   := naive tile pack vdot4a
M5BENCH_SINGLE := $(foreach c,$(M5BENCH_CFGS),$(BUILD_DIR)/m5bench_$(c).elf)

KERNEL_ELF      := $(BUILD_DIR)/kernel.elf
KERNEL_HDRS     := guest/os/kernel.h guest/common/libc.h guest/common/gfx.h $(COMMON_HDRS)
KERNEL_OBJS     := $(BUILD_DIR)/start_kernel.o \
                   $(BUILD_DIR)/string.o \
                   $(BUILD_DIR)/printf.o \
                   $(BUILD_DIR)/putchar_uart.o \
                   $(BUILD_DIR)/gfx.o \
                   $(BUILD_DIR)/os_trap_asm.o \
                   $(BUILD_DIR)/os_trap.o \
                   $(BUILD_DIR)/os_syscall.o \
                   $(BUILD_DIR)/os_romfs.o \
                   $(BUILD_DIR)/os_elf_load.o \
                   $(BUILD_DIR)/os_kernel.o

FAULT_DEMO_ELF  := $(BUILD_DIR)/fault_demo.elf
USER_COMMON_OBJS := $(BUILD_DIR)/crt0_user.o \
                    $(BUILD_DIR)/string.o \
                    $(BUILD_DIR)/printf.o \
                    $(BUILD_DIR)/putchar_sys.o \
                    $(BUILD_DIR)/gfx.o
FAULT_DEMO_OBJS := $(USER_COMMON_OBJS) $(BUILD_DIR)/fault_demo.o
M3_ELFS         := $(KERNEL_ELF) $(FAULT_DEMO_ELF)

.PHONY: all dump check-headers check-m0 check-m1 check-m2 run-m2 bench-m2 check-m3 run-m3 check-m4 run-m4 demo-m4 demo demo-headless demo-defense check-m5 bench-m5-a1 check-m5-bench bench-m5-a2 test clean FORCE

all: $(EMU_BIN) $(M0_ELFS) $(M1_DEMO_ELF) $(M2_ELFS) $(M3_ELFS) $(M4_ELFS) $(INFER_BENCH_ELF) $(M5BENCH_ELF) $(M5BENCH_SINGLE)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

# Rebuild the emulator when switching between SDL2 and EMU_NO_SDL=1 builds.
$(EMU_FLAGS_STAMP): FORCE | $(BUILD_DIR)
	@echo "$(SDL_MODE) $(SDL_CFLAGS)" | cmp -s - $@ || echo "$(SDL_MODE) $(SDL_CFLAGS)" > $@

$(EMU_BIN): $(EMU_SRCS) $(EMU_HDRS) $(COMMON_HDRS) $(EMU_FLAGS_STAMP) | $(BUILD_DIR)
	@if [ "$(EMU_NO_SDL)" != "1" ] && ! pkg-config --exists sdl2 2>/dev/null; then \
		echo "ERROR: SDL2 development files not found (pkg-config sdl2)." >&2; \
		echo "       Install them (Fedora: sudo dnf install -y SDL2-devel)," >&2; \
		echo "       or build a window-less emulator with: make EMU_NO_SDL=1" >&2; \
		exit 1; \
	fi
	$(HOST_CC) $(CFLAGS_HOST) $(SDL_CFLAGS) -O2 $(EMU_SRCS) -o $@ $(SDL_LIBS)

$(BUILD_DIR)/start_kernel.o: guest/common/start_kernel.S $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -c $< -o $@

$(BUILD_DIR)/m0_kernel_smoke.o: guest/isa-tests/m0_kernel_smoke.c $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -c $< -o $@

$(BUILD_DIR)/crt0_user.o: guest/common/crt0_user.S $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -c $< -o $@

$(BUILD_DIR)/m0_user_smoke.o: guest/isa-tests/m0_user_smoke.c $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -c $< -o $@

$(BUILD_DIR)/string.o: guest/common/string.c guest/common/libc.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(BUILD_DIR)/printf.o: guest/common/printf.c guest/common/libc.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(BUILD_DIR)/putchar_uart.o: guest/os/putchar_uart.c guest/common/libc.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(BUILD_DIR)/putchar_sys.o: guest/common/putchar_sys.c guest/common/libc.h guest/common/syscall.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(BUILD_DIR)/gfx.o: guest/common/gfx.c guest/common/gfx.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(BUILD_DIR)/m2_demo.o: guest/isa-tests/m2_demo.c guest/common/libc.h guest/common/gfx.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(BUILD_DIR)/m2_bench.o: guest/isa-tests/m2_bench.c guest/common/libc.h guest/common/gfx.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(BUILD_DIR)/m5bench_main.o: guest/apps/m5bench/main.c guest/common/libc.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(BUILD_DIR)/m1_demo.o: guest/isa-tests/m1_demo.c guest/common/libc.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(BUILD_DIR)/os_trap_asm.o: guest/os/trap.S $(KERNEL_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -Werror -Iguest/common -Iguest/os -c $< -o $@

$(BUILD_DIR)/os_trap.o: guest/os/trap.c $(KERNEL_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -Iguest/os -c $< -o $@

$(BUILD_DIR)/os_syscall.o: guest/os/syscall.c $(KERNEL_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -Iguest/os -c $< -o $@

$(BUILD_DIR)/os_romfs.o: guest/os/romfs.c $(KERNEL_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -Iguest/os -c $< -o $@

$(BUILD_DIR)/os_elf_load.o: guest/os/elf_load.c $(KERNEL_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -Iguest/os -c $< -o $@

$(BUILD_DIR)/os_kernel.o: guest/os/kernel.c $(KERNEL_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -Iguest/os -c $< -o $@

$(BUILD_DIR)/fault_demo.o: guest/apps/fault_demo/main.c guest/common/libc.h guest/common/gfx.h guest/common/syscall.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(KERN_SMOKE_ELF): $(KERN_SMOKE_OBJS) guest/common/link_kernel.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_KERN) $(KERN_SMOKE_OBJS) -o $@

$(USER_SMOKE_ELF): $(USER_SMOKE_OBJS) guest/common/link_user.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_USER) $(USER_SMOKE_OBJS) -o $@

$(M1_DEMO_ELF): $(M1_DEMO_OBJS) guest/common/link_kernel.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_KERN) $(M1_DEMO_OBJS) -o $@

$(M2_DEMO_ELF): $(M2_DEMO_OBJS) guest/common/link_kernel.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_KERN) $(M2_DEMO_OBJS) -o $@

$(M2_BENCH_ELF): $(M2_BENCH_OBJS) guest/common/link_kernel.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_KERN) $(M2_BENCH_OBJS) -o $@

$(M5BENCH_ELF): $(M5BENCH_OBJS) guest/common/link_kernel.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_KERN) $(M5BENCH_OBJS) -o $@

# Single-config variants: -DM5BENCH_ONLY='"<cfg>"' picks one GEMM kernel.
M5BENCH_LINK_COMMON := $(BUILD_DIR)/start_kernel.o $(BUILD_DIR)/string.o \
                       $(BUILD_DIR)/printf.o $(BUILD_DIR)/putchar_uart.o

# Static pattern rule: link each per-cfg ELF from its own _main.o.
$(M5BENCH_SINGLE): $(BUILD_DIR)/m5bench_%.elf: $(BUILD_DIR)/m5bench_%_main.o \
                   guest/common/link_kernel.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_KERN) $(M5BENCH_LINK_COMMON) $< -o $@

$(BUILD_DIR)/m5bench_%_main.o: guest/apps/m5bench/main.c \
                               guest/common/libc.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common \
	    -DM5BENCH_ONLY='"$*"' -c $< -o $@

$(KERNEL_ELF): $(KERNEL_OBJS) guest/common/link_kernel.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_KERN) $(KERNEL_OBJS) -o $@

$(FAULT_DEMO_ELF): $(FAULT_DEMO_OBJS) guest/common/link_user.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_USER) $(FAULT_DEMO_OBJS) -o $@

$(BUILD_DIR)/slides_qoi.o: guest/apps/slides/qoi.c common/slides_pack.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(BUILD_DIR)/slides_main.o: guest/apps/slides/main.c guest/apps/slides/qoi.h common/slides_pack.h guest/common/libc.h guest/common/gfx.h guest/common/syscall.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(SLIDES_ELF): $(SLIDES_OBJS) guest/common/link_user.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_USER) $(SLIDES_OBJS) -o $@

$(BUILD_DIR)/infer_cnn.o: guest/apps/infer/cnn.c guest/apps/infer/cnn.h common/model_bin.h guest/common/libc.h guest/common/syscall.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(BUILD_DIR)/infer_main.o: guest/apps/infer/main.c guest/apps/infer/cnn.h common/model_bin.h guest/common/libc.h guest/common/gfx.h guest/common/syscall.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(BUILD_DIR)/infer_bench_main.o: guest/apps/infer/bench_main.c guest/apps/infer/cnn.h common/model_bin.h common/syscall_nums.h guest/common/libc.h guest/common/syscall.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(INFER_ELF): $(INFER_OBJS) guest/common/link_user.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_USER) $(INFER_OBJS) -o $@

$(INFER_BENCH_ELF): $(INFER_BENCH_OBJS) guest/common/link_user.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_USER) $(INFER_BENCH_OBJS) -o $@

# M6 PC-side assets. Per the M6 plan the answer-defense PPT is packed into
# slides.pack itself (built reproducibly by tools/build_defense_slides.py from
# the rendered PNGs; pack_slides.py --demo remains available for the 4-page
# demo deck). Model + sample assets via uv + Python 3.12.
$(BUILD_DIR)/slides.pack: tools/build_defense_slides.py $(wildcard assets/defense_slides/*.png)
	python3 tools/build_defense_slides.py -o $@

$(BUILD_DIR)/model.bin $(BUILD_DIR)/mnist_samples.bin: tools/export_model.py tools/ref_infer.py tools/pyproject.toml
	cd tools && uv run python export_model.py --out-dir ../build

dump: $(M0_ELFS)
	$(OBJDUMP) -d $(KERN_SMOKE_ELF)
	$(OBJDUMP) -d $(USER_SMOKE_ELF)

check-headers:
	@set -eu; \
	if [ -z "$(COMMON_HDRS)" ]; then \
		echo "[check-m0] FAIL: no headers found in common/*.h" >&2; \
		exit 1; \
	fi; \
	echo "[check-m0] (a) Host C11 syntax check on common/*.h..."; \
	for h in $(COMMON_HDRS); do \
		printf '#include "%s"\n' "$$(basename "$$h")" | \
			$(HOST_CC) $(CFLAGS_HOST) -x c -fsyntax-only -; \
	done; \
	for h in $(COMMON_HDRS); do printf '#include "%s"\n' "$$(basename "$$h")"; done | \
		$(HOST_CC) $(CFLAGS_HOST) -x c -fsyntax-only -; \
	echo "[check-m0] (b) Guest RV32IM freestanding C11 syntax check on common/*.h..."; \
	for h in $(COMMON_HDRS); do \
		printf '#include "%s"\n' "$$(basename "$$h")" | \
			$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -x c -fsyntax-only -; \
	done; \
	for h in $(COMMON_HDRS); do printf '#include "%s"\n' "$$(basename "$$h")"; done | \
		$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -x c -fsyntax-only -

check-m0: check-headers $(M0_ELFS)
	@set -eu; \
	echo "[check-m0] (c)-(d) Disassembly & ELF entry checks..."; \
	check_elf() { \
		elf="$$1"; \
		expected_entry="$$2"; \
		disasm="$$($(OBJDUMP) -d "$$elf")"; \
		insn_lines="$$(printf '%s\n' "$$disasm" | grep -E '^[[:space:]]*[0-9a-fA-F]+:[[:space:]]+' || true)"; \
		if [ -z "$$insn_lines" ]; then \
			echo "[check-m0] FAIL ($$elf): no disassembled instructions found" >&2; \
			return 1; \
		fi; \
		bad_width="$$(printf '%s\n' "$$insn_lines" | grep -Ev '^[[:space:]]*[0-9a-fA-F]+:[[:space:]]+[0-9a-fA-F]{8}([[:space:]]+|$$)' || true)"; \
		if [ -n "$$bad_width" ]; then \
			echo "[check-m0] FAIL ($$elf): compressed / non-32-bit instruction encoding detected:" >&2; \
			printf '%s\n' "$$bad_width" >&2; \
			return 1; \
		fi; \
		bad_c_mnem="$$(printf '%s\n' "$$insn_lines" | grep -E '^[[:space:]]*[0-9a-fA-F]+:[[:space:]]+[0-9a-fA-F]{8}[[:space:]]+c\.' || true)"; \
		if [ -n "$$bad_c_mnem" ]; then \
			echo "[check-m0] FAIL ($$elf): compressed c.* mnemonic detected:" >&2; \
			printf '%s\n' "$$bad_c_mnem" >&2; \
			return 1; \
		fi; \
		body_lines="$$(printf '%s\n' "$$disasm" | tail -n +3)"; \
		bad_gp="$$(printf '%s\n' "$$body_lines" | grep -E '\bgp\b' || true)"; \
		if [ -n "$$bad_gp" ]; then \
			echo "[check-m0] FAIL ($$elf): forbidden gp reference detected:" >&2; \
			printf '%s\n' "$$bad_gp" >&2; \
			return 1; \
		fi; \
		syms="$$($(OBJDUMP) -t "$$elf" 2>/dev/null || true)"; \
		bad_helper="$$(printf '%s\n%s\n' "$$body_lines" "$$syms" | grep -E '\b(__mulsi3|__divsi3|__udivsi3|__modsi3|__umodsi3|__divdi3|__udivdi3|__moddi3|__umoddi3)\b' || true)"; \
		if [ -n "$$bad_helper" ]; then \
			echo "[check-m0] FAIL ($$elf): forbidden software arithmetic helper detected:" >&2; \
			printf '%s\n' "$$bad_helper" >&2; \
			return 1; \
		fi; \
		hdr="$$($(OBJDUMP) -f "$$elf")"; \
		if ! printf '%s\n' "$$hdr" | grep -Eiq "start address:[[:space:]]*$${expected_entry}$$"; then \
			echo "[check-m0] FAIL ($$elf): expected entry $${expected_entry}, got:" >&2; \
			printf '%s\n' "$$hdr" | grep -Ei 'start address:' >&2 || true; \
			return 1; \
		fi; \
		echo "[check-m0] OK: $$elf (entry=$${expected_entry}, 32-bit RV32IM_Zicsr only, 0 gp refs, 0 soft-arith helpers)"; \
	}; \
	check_elf "$(KERN_SMOKE_ELF)" "0x80000000"; \
	check_elf "$(USER_SMOKE_ELF)" "0x80400000"; \
	echo "[check-m0] All M0 acceptance checks PASSED."

check-m1: $(EMU_BIN) $(KERN_SMOKE_ELF) $(M1_DEMO_ELF)
	./scripts/regress/run_m1.sh

check-m2: $(EMU_BIN) $(M2_ELFS)
	./scripts/regress/run_m2.sh

run-m2: $(EMU_BIN) $(M2_DEMO_ELF)
	./$(EMU_BIN) $(M2_DEMO_ELF)

bench-m2: $(EMU_BIN) $(M2_BENCH_ELF)
	./$(EMU_BIN) --headless --stats $(M2_BENCH_ELF)

check-m3: $(EMU_BIN) $(M3_ELFS) $(KERN_SMOKE_ELF)
	./scripts/regress/run_m3.sh

run-m3: $(EMU_BIN) $(M3_ELFS)
	./$(EMU_BIN) -r $(FAULT_DEMO_ELF) $(KERNEL_ELF)

# M4: full MVP closed loop (slides + Tiny CNN inference + stats sidebar).
check-m4: $(EMU_BIN) $(M3_ELFS) $(M4_ELFS) $(M4_ASSETS)
	./scripts/regress/run_m4.sh

# M5: in-order scalar core cycle model + custom-0 INT8 dot-product extension.
check-m5: $(EMU_BIN) $(M2_BENCH_ELF)
	./scripts/regress/run_m5.sh

# M5-A1: vdot4/vdot4a vs optimized software baseline, end-to-end on the
# M4 Tiny CNN (bit-exact self-check + instret/cycle collection + report).
bench-m5-a1 check-m5-bench: $(EMU_BIN) $(INFER_BENCH_ELF) $(KERNEL_ELF) $(INFER_ELF) $(M4_ASSETS)
	./scripts/regress/run_m5_bench.sh

# M5-A2: L1 D-Cache model sweep over the Conv2 GEMM bench (m5bench).
bench-m5-a2: $(EMU_BIN) $(M5BENCH_ELF) $(M5BENCH_SINGLE)
	./scripts/regress/run_m5_cache.sh

run-m4: $(EMU_BIN) $(KERNEL_ELF) $(M4_ELFS) $(M4_ASSETS)
	./$(EMU_BIN) -r $(SLIDES_ELF) -r $(INFER_ELF) -r $(BUILD_DIR)/slides.pack \
	             -r $(BUILD_DIR)/model.bin -r $(BUILD_DIR)/mnist_samples.bin $(KERNEL_ELF)

demo-m4: run-m4

# M6: one-shot integrated demo. Builds everything (incl. M4 PC-side assets)
# and runs the M4 Micro-OS closed loop in a real SDL2 window. Requires a
# display: without one, use `make demo-headless` instead.
demo: all
	@if [ -z "$${DISPLAY:-}" ] && [ -z "$${WAYLAND_DISPLAY:-}" ]; then \
		echo "ERROR: demo needs an SDL2 display (DISPLAY/WAYLAND_DISPLAY not set)." >&2; \
		echo "       Run 'make demo-headless' instead: it runs the same M4" >&2; \
		echo "       integration demo with --headless --dump-fb-seq and writes" >&2; \
		echo "       key frames as build/m4_frame_*.ppm." >&2; \
		exit 1; \
	fi
	./$(EMU_BIN) -r $(SLIDES_ELF) -r $(INFER_ELF) -r $(BUILD_DIR)/slides.pack \
	             -r $(BUILD_DIR)/model.bin -r $(BUILD_DIR)/mnist_samples.bin $(KERNEL_ELF)

# Display-less variant of demo: headless run of the same integrated loop,
# dumping key frames as PPM files under build/.
demo-headless: all
	rm -f $(BUILD_DIR)/m4_frame_*.ppm
	./$(EMU_BIN) --headless --stats \
	    --dump-fb-seq $(BUILD_DIR)/m4_frame \
	    --inject-keys "1,right,right,left,esc,2,b,esc,q" \
	    -r $(SLIDES_ELF) -r $(INFER_ELF) -r $(BUILD_DIR)/slides.pack \
	    -r $(BUILD_DIR)/model.bin -r $(BUILD_DIR)/mnist_samples.bin \
	    --max-insts 6000000000 $(KERNEL_ELF)
	@echo "[demo-headless] key frames written to $(BUILD_DIR)/m4_frame_*.ppm"

# Run the defense PPT (slides.pack itself, see the M6 asset rules above)
# inside the real system.
demo-defense: all $(BUILD_DIR)/slides.pack
	@if [ -z "$${DISPLAY:-}" ] && [ -z "$${WAYLAND_DISPLAY:-}" ]; then \
		echo "NOTE: no display; falling back to headless frame dump." >&2; \
		rm -f $(BUILD_DIR)/defense_frame_*.ppm; \
		./$(EMU_BIN) --headless --stats --dump-fb-seq $(BUILD_DIR)/defense_frame \
		    --inject-keys "1,esc,q" \
		    -r $(SLIDES_ELF) -r $(BUILD_DIR)/slides.pack \
		    -r $(BUILD_DIR)/model.bin -r $(BUILD_DIR)/mnist_samples.bin \
		    --max-insts 2000000000 $(KERNEL_ELF); \
		echo "[demo-defense] key frames written to $(BUILD_DIR)/defense_frame_*.ppm"; \
	else \
		./$(EMU_BIN) -r $(SLIDES_ELF) -r $(BUILD_DIR)/slides.pack \
		    -r $(BUILD_DIR)/model.bin -r $(BUILD_DIR)/mnist_samples.bin $(KERNEL_ELF); \
	fi

FORCE:

# Windows package: cross-compile the emulator with mingw64 and bundle
# MyComputer.exe (+ SDL2.dll for dynamic-link builds) with the romfs images
# and assets into a self-contained zip for the demo machine.
.PHONY: win-package
win-package: $(M4_ASSETS) $(KERNEL_ELF) $(SLIDES_ELF) $(INFER_ELF)
	./scripts/build_win.sh
	@if [ ! -f build/win/MyComputer.exe ]; then \
		echo "[win-package] FAIL: build/win/MyComputer.exe missing (build_win.sh failed?)" >&2; \
		exit 1; \
	fi; \
	rm -f build/MyComputer-win64.zip; \
	win_dlls=$$(cd build && ls win/*.dll 2>/dev/null || true); \
	(cd build && \
	 zip -q MyComputer-win64.zip \
	     win/MyComputer.exe win/README-win.txt $$win_dlls \
	     slides.pack model.bin mnist_samples.bin \
	     kernel.elf slides.elf infer.elf) && \
	echo "[win-package] OK: build/MyComputer-win64.zip" && \
	unzip -l build/MyComputer-win64.zip

test: check-m0 check-m1 check-m2 check-m3 check-m4 check-m5

clean:
	rm -rf $(BUILD_DIR)
