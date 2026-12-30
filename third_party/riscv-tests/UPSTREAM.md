# Official riscv-tests (Vendored Subset for M1 + M3)

- Upstream repository: https://github.com/riscv-software-src/riscv-tests
- Commit: `d11abcf43810c3f3abcb3e033d4b7de165cd07e7`
- License: BSD 3-Clause (see `LICENSE`)

## Included Files
- `LICENSE`
- `isa/macros/scalar/test_macros.h`
- `isa/rv32ui/` (including `Makefrag` and all `*.S`)
- `isa/rv32um/` (including `Makefrag` and all `*.S`)
- `isa/rv32mi/` (including `Makefrag` and all `*.S`)
- `isa/rv64ui/` (only the `*.S` files `#include`d by `isa/rv32ui/*.S`)
- `isa/rv64mi/` (only the `*.S` files `#include`d by `isa/rv32mi/*.S`)
- `isa/rv64si/` (only the `*.S` files `#include`d by `isa/rv32mi/*.S`: `csr.S`, `ma_fetch.S`, `sbreak.S`, `scall.S`)

## M1 Exclusions (per `docs/PROJECT_PLAN.md` §4.2, §5 M1 & `docs/memory_map.md` §1)
1. `rv32ui-p-fence_i`: Excluded by M1 spec (`Zifencei` is not part of RV32IM).
2. `rv32ui-p-ma_data`: Upstream `ma_data.S` executes misaligned loads/stores (`lh` at +1, `lw` at +1/+2/+3, `sh`/`sw` at odd offsets) and expects them to succeed without trapping (requiring either hardware misaligned support or an M-mode trap handler that emulates misaligned accesses). MyComputer strictly traps on misaligned memory accesses (`mcause = 4/6`, no hardware splitting) and M1 has no trap handler yet; `ma_data` is therefore excluded from the exit-0 pass list and verified to fault with `mcause = 4` (Load Address Misaligned) instead.

## M3 `rv32mi-p-*` Coverage & Exclusions (per `docs/PROJECT_PLAN.md` §5 M3 & `docs/memory_map.md` §1, §7)
Built against `guest/isa-tests/riscv_test_m3.h` (streamlined bare-metal `p` environment preserving `mtvec`/`mret` trap delivery and `MMIO_HALT` termination while omitting S-mode `medeleg`/`satp`/`pmp*` startup writes):
- **Core M3 suite (5 tests, all required)**: `illegal`, `mcsr`, `ma_addr`, `scall` (linked at `0x8040_0000` User RAM so its U-mode `mret` landing target is executable in both M and U modes), `sbreak`.
- **Bonus M3 suite (7 tests, all passing)**: `shamt`, `ma_fetch`, `lh-misaligned`, `lw-misaligned`, `sh-misaligned`, `sw-misaligned`, `instret_overflow`.
- **Excluded (4 tests outside MyComputer M3 architecture spec)**:
  1. `rv32mi-p-pmpaddr`: MyComputer implements fixed bus-level M/U R/W/X physical region isolation rather than dynamic PMP CSRs (`pmpcfg*`/`pmpaddr*`).
  2. `rv32mi-p-breakpoint`: Tests Debug Trigger module CSRs (`tselect`/`tdata1`/`tdata2`, `Sdtrig`), not part of RV32IM+Zicsr.
  3. `rv32mi-p-zicntr` & `rv32mi-p-csr`: Access unprivileged `cycle`/`instret` (`0xC00`..`0xC82`) and `mcounteren` (`0x306`), which are omitted by `docs/memory_map.md` §7 (counters are M-mode `mcycle(h)`/`minstret(h)` queried via `SYS_GET_PERF`, and unlisted CSRs strictly raise Illegal Instruction `mcause = 2`).
