# MyComputer

**中文** | [English](README_EN.md)

一个从零实现的极简 **RISC-V (RV32IM+Zicsr)** 计算机系统，包含宿主机指令集模拟器、无堆微内核（Micro-OS）、图形与 INT8 神经网络推理应用，以及可选的周期/缓存性能模型和自定义指令扩展。

## 核心特性

- **RV32IM+Zicsr 模拟器（`emu/`）**：纯 C11 + SDL2 实现，支持 M/U 两级特权、CLINT 定时器中断、严格对齐与总线级访问权限检查、`960×540` 线性帧缓冲、键盘/鼠标外设及 `F1` 实时性能侧栏；也支持无窗口模式（`--headless` / `EMU_NO_SDL=1`）用于自动化回归与截图导出。
- **零堆微内核（`guest/os/`）**：运行在 M 态的 freestanding 内核，无动态内存分配；提供 `mscratch` 双栈陷阱切换、基于总线的 M/U 物理隔离、8 个最小系统调用、零拷贝只读文件系统（RomFS）与用户态 ELF32 加载器；用户程序触发越权或异常时可自动捕获并安全退回主菜单。
- **内置用户态应用（`guest/apps/`）**：
  - `slides.elf`：从 RomFS 零拷贝读取 QOI 压缩幻灯片并实时解码显示（内置 6 页示例，也支持将自定义 PDF/图片打包播放）。
  - `infer.elf`：纯整数 INT8 Tiny CNN 手写数字识别（0–9），支持浏览内置 MNIST 样本、鼠标实时手绘识别，以及 100 样本批量推理与逐层 FNV-1a 哈希 bit-exact 校验。
  - `fault_demo.elf`：主动注入 5 类 U 态越权故障与系统调用边界测试，验证硬件隔离与内核恢复机制。
- **架构实验能力**：
  - 可选顺序核周期模型（`--cpi-model`）与 L1 D-Cache 影子计时模型（`--dcache <cap>,<line>,<ways>`，写回+写分配，不影响功能结果）。
  - 可选自定义 `custom-0` INT8 点积扩展指令 `vdot4` / `vdot4a`（`--custom-ext`，opcode `0x0B`），支持与优化软件基线的端到端对比。

## 系统概览

系统无 MMU，采用 32 位小端物理地址空间，由总线（`emu/bus.c`）在每次取指与读写时统一强制对齐与 M/U 权限边界：

| 地址区间 | 大小 | 区域 | M 态权限 | U 态权限 |
| --- | --- | --- | --- | --- |
| `0x0200_0000 ~ 0x0200_FFFF` | 64 KB | CLINT 定时器 | R / W | 无 |
| `0x1000_0000 ~ 0x1FFF_FFFF` | — | MMIO 外设寄存器（UART/HALT/时间/键鼠/显控） | R / W | 无 |
| `0x2000_0000 ~ 0x203F_FFFF` | 4 MB | Framebuffer 显存（`960×540` RGBA） | R / W | R / W |
| `0x8000_0000 ~ 0x803F_FFFF` | 4 MB | 内核 RAM（复位入口 `0x8000_0000`） | R / W / X | 无 |
| `0x8040_0000 ~ 0x80FF_FFFF` | 12 MB | 用户 RAM（应用入口 `0x8040_0000`） | R / W / X | R / W / X |
| `0x8100_0000 ~ 0x84FF_FFFF` | 上限 64 MB | 只读资源区 RomFS（`-r` 按需动态打包） | R | R |

更详细的模块数据流、寄存器定义与系统调用规范见 [`docs/architecture.md`](docs/architecture.md)、[`docs/memory_map.md`](docs/memory_map.md) 与 [`docs/syscall_abi.md`](docs/syscall_abi.md)。

## 环境依赖

- **编译工具链**：`clang`、`lld`、`llvm-objdump`、`llvm-objcopy`（宿主机 C11 与 `riscv32` 交叉编译共用 LLVM 工具链）
- **图形库（可选）**：`SDL2` 开发包（通过 `pkg-config sdl2` 探测；无 SDL2 时可使用 `make EMU_NO_SDL=1` 构建无窗口版本）
- **Python 工具链**：[`uv`](https://docs.astral.sh/uv/)（Python 3.12，用于生成幻灯片包、训练并导出 INT8 模型及绘图；依赖定义见 [`tools/pyproject.toml`](tools/pyproject.toml)）
- **Windows 交叉打包（可选）**：`mingw64-gcc`、`mingw64-SDL2`、`zip`

## 快速开始

### 1. 构建并运行图形演示

以下命令会自动编译模拟器、内核与用户应用，生成默认幻灯片与量化模型资产（`build/slides.pack`、`build/model.bin`、`build/mnist_samples.bin`），并启动 SDL2 窗口进入 Micro-OS 主菜单：

```bash
make run-m4
```

也可以先执行 `make` 构建所有二进制产物，再按需组合 `-r` 参数启动模拟器：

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

### 2. 无显示环境运行

若当前环境没有图形桌面，可运行无头集成演示，脚本会按预定按键序列遍历菜单、幻灯片与批量推理，并将关键帧导出为 `build/m4_frame_*.ppm`：

```bash
make EMU_NO_SDL=1 build/slides.pack build/model.bin build/mnist_samples.bin
make EMU_NO_SDL=1 demo-headless
```

### 3. 打包自定义幻灯片

`tools/pack_slides.py` 可将任意 PDF 或 PNG/JPG 图片转码为 `960×540` 的 QOI 幻灯片包：

```bash
cd tools
uv run python pack_slides.py /path/to/deck.pdf -o ../build/slides.pack
# 或生成内置示例：
uv run python pack_slides.py --demo -o ../build/slides.pack
```

### 4. 常用模拟器选项

```text
Usage: ./build/mycomputer [options] <kernel.elf>
  -r <path> | -r <name>=<path>   向 RomFS (0x8100_0000) 添加文件（可重复）
  --headless                     禁用 SDL2 窗口，以无头模式运行
  --stats                        退出时向 stderr 输出指令数、周期、访存、耗时与 MIPS
  --cpi-model                    启用顺序核周期模型（默认 mcycle == minstret）
  --custom-ext                   启用 custom-0 INT8 点积指令 (vdot4 / vdot4a)
  --dcache <cap>,<line>,<ways>   启用 L1 D-Cache 计时模型，如 8k,64,4 (4/8/16k, 32/64B, 1/2/4-way)
  --mtime-div <N>                CLINT mtime 分频（每退休 N 条指令递增 1，默认 1）
  --dump-fb <path>               帧提交时导出 PPM (P6) 截图
  --dump-fb-seq <prefix>         每次帧提交按序导出 <prefix>_NNN.ppm
  --inject-keys <k1,k2,...>      按帧提交点注入按键序列
  --itrace / --dump-regs         打印指令执行轨迹 / 停机时导出寄存器
  --max-insts <N>                最大执行指令上限保护
```

## 交互快捷键

| 界面 | 按键 / 操作 | 功能 |
| --- | --- | --- |
| **模拟器窗口** | `F1` | 展开 / 收起右侧 `320×540` 实时性能统计侧栏 |
| **Micro-OS 菜单** | `↑` / `↓`、`Enter`、`1`–`9` | 选择并启动 RomFS 中的 `.elf` 应用 |
| | `Q` / `ESC` | 优雅关机 |
| **幻灯片 (`slides.elf`)** | `←` / `→`、`PageUp` / `PageDown`、`Space` | 上一页 / 下一页 |
| | `Home` / `End` | 跳转首页 / 末页 |
| | `Q` / `ESC` | 返回主菜单 |
| **数字识别 (`infer.elf`)** | `Tab` / `D` | 切换「样本浏览」与「鼠标手绘」模式 |
| | 样本模式：`←` / `→` | 切换内置 MNIST 测试样本 |
| | 手绘模式：左键绘制 / 右键或 `C` 清空 | 松开左键自动推理；`Enter` / `R` 手动重推 |
| | `B` | 批量推理 100 样本并输出逐层哈希校验 |
| | `Q` / `ESC` | 返回主菜单 |
| **隔离自检 (`fault_demo.elf`)** | `1`–`5` / `6` / `0` | 注入 5 类越权故障 / 运行系统调用自检 / 退出 |

## 测试与基准

### 全量回归测试

```bash
make test
```

回归套件覆盖构建检查、官方 `riscv-tests`（`rv32ui-p-*` 41 项、`rv32um-p-*` 8 项、`rv32mi-p-*` 12 项）、总线对齐与权限故障模型、帧缓冲与 QOI 解码确定性、M/U 特权隔离与蹦床恢复、Tiny CNN 100 样本 bit-exact 端到端闭环（99/100 准确），以及周期模型与自定义指令校验（合计 151 项回归测试）。详细报告见 [`docs/m6_test_report.md`](docs/m6_test_report.md)。

### 架构基准与实验

- **自定义指令对比（`vdot4` / `vdot4a` vs 优化软件基线）**：
  ```bash
  make EMU_NO_SDL=1 bench-m5-a1
  ```
  在 Tiny CNN 上验证三变体逐层输出 bit-exact，并生成 `build/m5_a1_bench.md`。实测 `vdot4a` 相对 4 路展开预打包软件基线减少 **44.9%** 指令数与 **47.2%** 估算周期数（详见 [`docs/m5_a1_bench.md`](docs/m5_a1_bench.md)）。

- **L1 D-Cache 几何与 GEMM 分块扫描**：
  ```bash
  make EMU_NO_SDL=1 bench-m5-a2
  ```
  对 Conv2 尺寸 GEMM 的 4 种内核实现（`naive` / `tile` / `pack` / `vdot4a`）与 4/8/16 KB × 32/64 B × 1/2/4-way 组合执行 76 次独立测量，生成 `build/m5_a2_cache.csv`、`build/m5_a2_cache.md` 与 `build/m5_a2_cache.png`（详见 [`docs/m5_a2_cache.md`](docs/m5_a2_cache.md)）。

- **INT8 量化精度对比（MNIST 10,000 测试样本）**：
  ```bash
  cd tools && uv run python accuracy_study.py --epochs 4 --samples 10000
  ```
  对比 FP32（98.59%）、per-tensor INT8（98.53%）与 per-channel INT8（98.53%），详见 [`docs/m5_accuracy.md`](docs/m5_accuracy.md)。

- **Windows x86-64 交叉打包**：
  ```bash
  make win-package
  ```
  使用 `mingw64` 编译并生成自包含的 `build/MyComputer-win64.zip`（详见 [`docs/m6_windows.md`](docs/m6_windows.md)）。

## 目录结构

```text
.
├── common/                 # 宿主与 Guest 共享头文件（MMIO/RomFS/ELF32/syscall/字体/资产格式）
├── emu/                    # RV32IM+Zicsr 模拟器源码（CPU/CSR/总线/CLINT/Cache/SDL2/加载器）
├── guest/
│   ├── common/             # 链接脚本、crt0/启动汇编、迷你 libc、图形库与 syscall 封装
│   ├── os/                 # Micro-OS 内核（陷阱处理、系统调用分发、RomFS、ELF 加载、主菜单）
│   ├── apps/
│   │   ├── slides/         # QOI 幻灯片播放器 (slides.elf)
│   │   ├── infer/          # INT8 Tiny CNN 推理应用 (infer.elf) 与指令对比 bench
│   │   ├── fault_demo/     # M/U 隔离与系统调用自检应用 (fault_demo.elf)
│   │   └── m5bench/        # Conv2 GEMM Cache 基准 (m5bench*.elf)
│   └── isa-tests/          # 冒烟测试、总线/MMIO 故障用例与 CLINT/vdot 单元测试
├── tools/                  # Python 工具链（幻灯片打包、模型训练量化、参考推理、精度与绘图脚本）
├── scripts/                # 自动化回归脚本 (regress/) 与 Windows 交叉打包脚本
├── docs/                   # 架构图、内存映射、系统调用 ABI 与各实验/测试报告
├── third_party/            # 上游 riscv-tests 子集（BSD 3-Clause）
└── Makefile                # 顶层构建、演示、回归与基准入口
```

## 文档索引

- [`docs/architecture.md`](docs/architecture.md) — 系统总体架构与模块数据流
- [`docs/memory_map.md`](docs/memory_map.md) — 物理地址空间、CLINT、MMIO、CSR 与 `custom-0` 编码规格
- [`docs/syscall_abi.md`](docs/syscall_abi.md) — 系统调用 ABI、指针校验规则与双栈陷阱契约
- [`docs/m6_test_report.md`](docs/m6_test_report.md) — 指令集与全量回归测试汇总
- [`docs/m5_a1_bench.md`](docs/m5_a1_bench.md) / [`docs/m5_a2_cache.md`](docs/m5_a2_cache.md) / [`docs/m5_accuracy.md`](docs/m5_accuracy.md) — 自定义指令、L1 D-Cache 与量化精度实验说明
- [`docs/m6_windows.md`](docs/m6_windows.md) — Windows 交叉编译与打包说明

## 第三方组件

- `third_party/riscv-tests/` 收录了 [`riscv-software-src/riscv-tests`](https://github.com/riscv-software-src/riscv-tests) 的 `rv32ui` / `rv32um` / `rv32mi` 测试子集，遵循其原有 BSD 3-Clause 协议（见 [`third_party/riscv-tests/LICENSE`](third_party/riscv-tests/LICENSE)）。
- [`common/font8x16.h`](common/font8x16.h) 中的 8×16 ASCII 点阵字模衍生自 Terminus Font 16（Dimitar Toshkov Zhekov），遵循 [SIL Open Font License 1.1](http://scripts.sil.org/OFL)。

## 开源协议

除上述第三方组件外，本项目代码与文档基于 [MIT License](LICENSE) 开源。
