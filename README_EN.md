# MyComputer

[中文](README.md) | **English**

A minimal **RISC-V (RV32IM+Zicsr)** computer system built from scratch, consisting of a host ISA emulator, a heap-free microkernel (Micro-OS), graphical and INT8 neural network inference applications, plus optional cycle/cache timing models and a custom instruction extension.

## Key Features

- **RV32IM+Zicsr Emulator (`emu/`)**: Written in pure C11 + SDL2. Implements M/U privilege modes, CLINT timer interrupts, strict alignment and bus-level access control, a `960×540` linear framebuffer, keyboard/mouse MMIO devices, and an `F1` real-time performance sidebar. Also supports headless execution (`--headless` / `EMU_NO_SDL=1`) for automated regression testing and frame capture.
- **Zero-Heap Microkernel (`guest/os/`)**: Freestanding M-mode kernel with no dynamic memory allocator. Provides `mscratch` dual-stack trap handling, bus-enforced M/U physical isolation, 8 minimal syscalls, a zero-copy read-only filesystem (RomFS), and a user-mode ELF32 loader. Faulting or unauthorized user apps are caught and safely returned to the OS menu.
- **Built-in User Applications (`guest/apps/`)**:
  - `slides.elf`: Zero-copy QOI slide deck player reading from RomFS and decoding directly into the framebuffer (includes a built-in 6-slide demo deck and supports packing custom PDF or image files).
  - `infer.elf`: Pure-integer INT8 Tiny CNN handwritten digit classifier (0–9) with built-in MNIST sample browsing, interactive mouse drawing, and 100-sample batch inference with per-layer FNV-1a bit-exact verification.
  - `fault_demo.elf`: Triggers 5 categories of U-mode privilege violations and runs syscall security checks to verify hardware isolation and kernel trap recovery.
- **Architecture Experimentation**:
  - Optional in-order scalar core cycle model (`--cpi-model`) and shadow L1 D-Cache timing model (`--dcache <cap>,<line>,<ways>`, write-back + write-allocate, functionally transparent).
  - Optional `custom-0` INT8 dot-product extension `vdot4` / `vdot4a` (`--custom-ext`, opcode `0x0B`) with end-to-end comparison against an optimized software baseline.

## System Overview

The system has no MMU and uses a 32-bit little-endian physical address space. The bus (`emu/bus.c`) enforces strict alignment and M/U permissions on every instruction fetch, load, and store:

| Address Range | Size | Region | M-Mode | U-Mode |
| --- | --- | --- | --- | --- |
| `0x0200_0000 ~ 0x0200_FFFF` | 64 KB | CLINT Timer | R / W | None |
| `0x1000_0000 ~ 0x1FFF_FFFF` | — | MMIO Registers (UART/HALT/Time/KBD/Mouse/FB) | R / W | None |
| `0x2000_0000 ~ 0x203F_FFFF` | 4 MB | Framebuffer (`960×540` RGBA) | R / W | R / W |
| `0x8000_0000 ~ 0x803F_FFFF` | 4 MB | Kernel RAM (reset entry `0x8000_0000`) | R / W / X | None |
| `0x8040_0000 ~ 0x80FF_FFFF` | 12 MB | User RAM (app entry `0x8040_0000`) | R / W / X | R / W / X |
| `0x8100_0000 ~ 0x84FF_FFFF` | Up to 64 MB | Read-Only RomFS (packed via `-r`) | R | R |

See [`docs/architecture.md`](docs/architecture.md), [`docs/memory_map.md`](docs/memory_map.md), and [`docs/syscall_abi.md`](docs/syscall_abi.md) for detailed module diagrams, register layouts, and syscall contracts.

## Prerequisites

- **Compiler Toolchain**: `clang`, `lld`, `llvm-objdump`, `llvm-objcopy` (LLVM handles both host C11 and freestanding `riscv32` targets)
- **Graphics Library (optional)**: `SDL2` development package (detected via `pkg-config sdl2`; pass `make EMU_NO_SDL=1` to build a headless-only binary without SDL2)
- **Python Toolchain**: [`uv`](https://docs.astral.sh/uv/) (Python 3.12, dependencies in [`tools/pyproject.toml`](tools/pyproject.toml)) for packing slides, training/exporting the quantized INT8 model, and generating plots
- **Windows Cross-Build (optional)**: `mingw64-gcc`, `mingw64-SDL2`, `zip`

## Quick Start

### 1. Build and Run the Interactive Demo

Build the emulator, kernel, user apps, and default assets (`build/slides.pack`, `build/model.bin`, `build/mnist_samples.bin`), then launch the SDL2 window into the Micro-OS menu:

```bash
make run-m4
```

Alternatively, run `make` to build all binaries and launch the emulator with custom `-r` RomFS mounts:

```bash
./build/mycomputer \
    -r build/slides.elf \
    -r build/infer.elf \
    -r build/fault_demo.elf \
    -r build/slides.pack \
    -r build/model.bin \
    -r build/mnist_samples.bin \
    build/kernel.elf
```

### 2. Headless Execution (No Display)

On machines without a graphical display, run the scripted headless integration demo, which navigates the menu, flips slides, runs batch CNN inference, and dumps key frames to `build/m4_frame_*.ppm`:

```bash
make EMU_NO_SDL=1 build/slides.pack build/model.bin build/mnist_samples.bin
make EMU_NO_SDL=1 demo-headless
```

### 3. Pack Custom Slides

`tools/pack_slides.py` converts any PDF or PNG/JPG images into a `960×540` QOI slide bundle:

```bash
cd tools
uv run python pack_slides.py /path/to/deck.pdf -o ../build/slides.pack
# Or generate the built-in demo deck:
uv run python pack_slides.py --demo -o ../build/slides.pack
```

### 4. Common Emulator Flags

```text
Usage: ./build/mycomputer [options] <kernel.elf>
  -r <path> | -r <name>=<path>   Pack file into RomFS at 0x8100_0000 (repeatable)
  --headless                     Disable SDL2 window creation
  --stats                        Print instret, cycle, loads/stores, wall time, and MIPS to stderr
  --cpi-model                    Enable in-order core cycle model (default: mcycle == minstret)
  --custom-ext                   Enable custom-0 INT8 dot-product instructions (vdot4 / vdot4a)
  --dcache <cap>,<line>,<ways>   Enable L1 D-Cache timing model, e.g. 8k,64,4 (4/8/16k, 32/64B, 1/2/4-way)
  --mtime-div <N>                CLINT mtime ticks every N retired instructions (default: 1)
  --dump-fb <path>               Write PPM (P6) snapshot on framebuffer present
  --dump-fb-seq <prefix>         Write <prefix>_NNN.ppm on each framebuffer present
  --inject-keys <k1,k2,...>      Inject scripted key sequence at framebuffer presents
  --itrace / --dump-regs         Trace executed instructions / dump registers on halt
  --max-insts <N>                Abort with non-zero exit if N instructions are executed
```

## Controls

| View | Key / Input | Action |
| --- | --- | --- |
| **Emulator Window** | `F1` | Toggle right-hand `320×540` live performance sidebar |
| **Micro-OS Menu** | `↑` / `↓`, `Enter`, `1`–`9` | Select and launch a `.elf` app from RomFS |
| | `Q` / `ESC` | Clean shutdown |
| **Slide Player (`slides.elf`)** | `←` / `→`, `PageUp` / `PageDown`, `Space` | Previous / next slide |
| | `Home` / `End` | Jump to first / last slide |
| | `Q` / `ESC` | Return to OS menu |
| **Digit Classifier (`infer.elf`)** | `Tab` / `D` | Toggle between Sample mode and Mouse Draw mode |
| | Sample mode: `←` / `→` | Browse built-in MNIST test samples |
| | Draw mode: Left-drag / Right-click or `C` | Draw digit (auto-infers on release) / clear canvas; `Enter` / `R` re-runs inference |
| | `B` | Run 100-sample batch inference and print per-layer hash verification |
| | `Q` / `ESC` | Return to OS menu |
| **Isolation Self-Test (`fault_demo.elf`)** | `1`–`5` / `6` / `0` | Trigger 5 U-mode fault cases / run syscall self-test / exit |

## Testing & Benchmarks

### Full Regression Suite

```bash
make test
```

Runs 151 regression checks covering header/toolchain sanity, upstream `riscv-tests` (`rv32ui-p-*` × 41, `rv32um-p-*` × 8, `rv32mi-p-*` × 12), bus alignment and access faults, framebuffer & QOI determinism, M/U privilege isolation and trampoline recovery, end-to-end bit-exact Tiny CNN inference (99/100 accuracy on the bundled samples), and cycle-model / custom-extension checks. See [`docs/m6_test_report.md`](docs/m6_test_report.md).

### Architecture Benchmarks

- **Custom Extension vs. Software Baseline (`vdot4` / `vdot4a`)**:
  ```bash
  make EMU_NO_SDL=1 bench-m5-a1
  ```
  Verifies bit-exact equivalence across all three kernels on the Tiny CNN and writes `build/m5_a1_bench.md`. Compared to the 4× unrolled packed-weight software baseline, `vdot4a` reduces retired instructions by **44.9%** and estimated cycles by **47.2%** (see [`docs/m5_a1_bench.md`](docs/m5_a1_bench.md)).

- **L1 D-Cache & GEMM Tiling Sweep**:
  ```bash
  make EMU_NO_SDL=1 bench-m5-a2
  ```
  Runs 76 independent Conv2-shaped GEMM measurements across 4 kernels (`naive` / `tile` / `pack` / `vdot4a`) and 4/8/16 KB × 32/64 B × 1/2/4-way geometries, producing `build/m5_a2_cache.csv`, `build/m5_a2_cache.md`, and `build/m5_a2_cache.png` (see [`docs/m5_a2_cache.md`](docs/m5_a2_cache.md)).

- **INT8 Quantization Accuracy Study (10,000 MNIST Test Images)**:
  ```bash
  cd tools && uv run python accuracy_study.py --epochs 4 --samples 10000
  ```
  Compares FP32 (98.59%), per-tensor INT8 (98.53%), and per-channel INT8 (98.53%); see [`docs/m5_accuracy.md`](docs/m5_accuracy.md).

- **Windows x86-64 Cross-Package**:
  ```bash
  make win-package
  ```
  Cross-compiles with `mingw64` and bundles a self-contained `build/MyComputer-win64.zip` (see [`docs/m6_windows.md`](docs/m6_windows.md)).

## Repository Layout

```text
.
├── common/                 # Shared host/guest headers (MMIO, RomFS, ELF32, syscalls, font, asset formats)
├── emu/                    # RV32IM+Zicsr emulator (CPU, CSR, bus, CLINT, D-Cache, SDL2, loader)
├── guest/
│   ├── common/             # Linker scripts, crt0/boot assembly, mini-libc, gfx primitives, syscall wrappers
│   ├── os/                 # Micro-OS kernel (trap handling, syscalls, RomFS, ELF loader, menu)
│   ├── apps/
│   │   ├── slides/         # QOI slide player (slides.elf)
│   │   ├── infer/          # INT8 Tiny CNN inference app (infer.elf) and extension benchmark
│   │   ├── fault_demo/     # M/U isolation & syscall verifier (fault_demo.elf)
│   │   └── m5bench/        # Conv2 GEMM cache benchmark (m5bench*.elf)
│   └── isa-tests/          # Smoke tests, bus/MMIO fault tests, CLINT & vdot unit tests
├── tools/                  # Python tools (slide packer, model export/quantization, ref inference, plotting)
├── scripts/                # Regression scripts (regress/) and Windows cross-build script
├── docs/                   # Architecture, memory map, syscall ABI, test & benchmark reports
├── third_party/            # Vendored subset of upstream riscv-tests (BSD 3-Clause)
└── Makefile                # Top-level build, demo, regression, and benchmark targets
```

## Documentation

- [`docs/architecture.md`](docs/architecture.md) — System architecture and module dataflow
- [`docs/memory_map.md`](docs/memory_map.md) — Physical memory map, CLINT, MMIO, CSRs, and `custom-0` encoding
- [`docs/syscall_abi.md`](docs/syscall_abi.md) — Syscall ABI, pointer validation rules, and dual-stack trap contract
- [`docs/m6_test_report.md`](docs/m6_test_report.md) — ISA and full regression test report
- [`docs/m5_a1_bench.md`](docs/m5_a1_bench.md) / [`docs/m5_a2_cache.md`](docs/m5_a2_cache.md) / [`docs/m5_accuracy.md`](docs/m5_accuracy.md) — Custom extension, L1 D-Cache, and quantization studies
- [`docs/m6_windows.md`](docs/m6_windows.md) — Windows cross-compilation and packaging notes

## Third-Party Notice

- `third_party/riscv-tests/` contains a vendored subset (`rv32ui`, `rv32um`, `rv32mi`) of [`riscv-software-src/riscv-tests`](https://github.com/riscv-software-src/riscv-tests), licensed under the BSD 3-Clause License (see [`third_party/riscv-tests/LICENSE`](third_party/riscv-tests/LICENSE)).
- The 8×16 ASCII bitmap glyph data in [`common/font8x16.h`](common/font8x16.h) is derived from Terminus Font 16 (Dimitar Toshkov Zhekov), licensed under the [SIL Open Font License 1.1](http://scripts.sil.org/OFL).

## License

Unless otherwise noted in third-party components above, this project is licensed under the [MIT License](LICENSE).
