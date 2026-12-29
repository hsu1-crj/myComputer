# MyComputer Top-Level Makefile (M0 + M1)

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
EMU_SRCS      := emu/bus.c emu/cpu.c emu/loader.c emu/main.c
EMU_HDRS      := emu/bus.h emu/cpu.h emu/loader.h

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

.PHONY: all dump check-headers check-m0 check-m1 test clean

all: $(EMU_BIN) $(M0_ELFS) $(M1_DEMO_ELF)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(EMU_BIN): $(EMU_SRCS) $(EMU_HDRS) $(COMMON_HDRS) | $(BUILD_DIR)
	$(HOST_CC) $(CFLAGS_HOST) -O2 $(EMU_SRCS) -o $@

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

$(BUILD_DIR)/m1_demo.o: guest/isa-tests/m1_demo.c guest/common/libc.h $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) -std=c11 -Werror -Iguest/common -c $< -o $@

$(KERN_SMOKE_ELF): $(KERN_SMOKE_OBJS) guest/common/link_kernel.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_KERN) $(KERN_SMOKE_OBJS) -o $@

$(USER_SMOKE_ELF): $(USER_SMOKE_OBJS) guest/common/link_user.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_USER) $(USER_SMOKE_OBJS) -o $@

$(M1_DEMO_ELF): $(M1_DEMO_OBJS) guest/common/link_kernel.ld $(COMMON_HDRS) | $(BUILD_DIR)
	$(GUEST_CC) $(CFLAGS_GUEST) $(LDFLAGS_KERN) $(M1_DEMO_OBJS) -o $@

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

test: check-m0 check-m1

clean:
	rm -rf $(BUILD_DIR)
