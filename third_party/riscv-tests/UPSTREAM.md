# Official riscv-tests (Vendored Subset for M1)

- Upstream repository: https://github.com/riscv-software-src/riscv-tests
- Commit: `d11abcf43810c3f3abcb3e033d4b7de165cd07e7`
- License: BSD 3-Clause (see `LICENSE`)

## Included Files
- `LICENSE`
- `isa/macros/scalar/test_macros.h`
- `isa/rv32ui/` (including `Makefrag` and all `*.S`)
- `isa/rv32um/` (including `Makefrag` and all `*.S`)
- `isa/rv64ui/` (only the `*.S` files `#include`d by `isa/rv32ui/*.S`)

## M1 Exclusions (per `docs/PROJECT_PLAN.md` §4.2, §5 M1 & `docs/memory_map.md` §1)
1. `rv32ui-p-fence_i`: Excluded by M1 spec (`Zifencei` is not part of RV32IM).
2. `rv32ui-p-ma_data`: Upstream `ma_data.S` executes misaligned loads/stores (`lh` at +1, `lw` at +1/+2/+3, `sh`/`sw` at odd offsets) and expects them to succeed without trapping (requiring either hardware misaligned support or an M-mode trap handler that emulates misaligned accesses). MyComputer strictly traps on misaligned memory accesses (`mcause = 4/6`, no hardware splitting) and M1 has no trap handler yet; `ma_data` is therefore excluded from the exit-0 pass list and verified to fault with `mcause = 4` (Load Address Misaligned) instead.
