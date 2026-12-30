# M5-A1: vdot4/vdot4a vs 优化软件基线（端到端 GEMM 对比）

## 概述

在 M4 Tiny CNN（Conv1/Conv2 im2col+GEMM、Linear GEMM）上做严格的三变体对比：

| 变体 | 实现 | 位置 |
|------|------|------|
| `sw_base` | 优化纯软件 RV32IM 基线：权重预打包为 4×int8 小端字 + 4 路循环展开（每次迭代 16 个 int8 MAC，无朴素三重循环） | `guest/apps/infer/cnn.c` `dot_sw_base()` |
| `vdot4` | `.insn r 0x0B, 0, 0x00, rd, rs1, rs2` + 外部 add 累加 | `dot_vdot4()` |
| `vdot4a` | `.insn r 0x0B, 1, 0x00, rd, rs1, rs2` 破坏性累加 | `dot_vdot4a()` |

三变体共用同一份 im2col 数据流、同一模型/样本，由运行时参数
`cnn_set_kernel(cnn_kernel_t)` 选择（默认 `CNN_KERNEL_SW_BASE`，因此
`infer.elf` 默认推理行为不变）。

## bit-exact 自检

bench 入口 `guest/apps/infer/bench_main.c`（链接为 `build/m5_infer_bench.elf`）
在模拟器内依次用三个变体对相同样本各跑一遍完整推理，逐层比较 FNV-1a
layer hash 与 logits；全部一致才打印 `[m5a1] BITEXACT PASS`，否则打印
MISMATCH 明细并以非零码退出。

## 运行

```sh
make EMU_NO_SDL=1 bench-m5-a1        # 或 check-m5-bench，等价
```

内部执行（脚本 `scripts/regress/run_m5_bench.sh`）：

```sh
./build/mycomputer --headless --stats --cpi-model --custom-ext \
    --inject-keys 1,q -r build/m5_infer_bench.elf \
    -r build/model.bin -r build/mnist_samples.bin build/kernel.elf
```

注意 `--custom-ext` 必须开启，否则 vdot4/vdot4a 编码为非法指令。
`--inject-keys 1,q`：RomFS 中唯一的 .elf 即 bench（数字 1 快速启动），
跑完回到菜单后 q 干净关机。

## 结果落地

脚本把表格写入 `build/m5_a1_bench.md`（每变体 instret/cycle、
cycle/instret、instret/sample、loads/stores、逐层 instret 分解、整程序 stats、
各 `dot_*` kernel 函数的符号代码体积）。代码体积通过 `llvm-nm --print-size`
测量独立符号（`sw_base=808 B`、`vdot4=96 B`、`vdot4a=92 B`，含 `noinline`
保证不被内联合并）。

参考数据（8 样本，--cpi-model --custom-ext，本轮实测）：

| variant | instret | cycle | cycle/instret | loads | stores |
|---------|--------:|------:|--------------:|------:|-------:|
| sw_base | 79,399,385 | 103,326,053 | 1.301 | 14,061,382 | 2,621,418 |
| vdot4   | 46,072,635 | 56,419,702 | 1.225 | 12,000,219 | 560,188 |
| vdot4a  | 43,782,787 | 54,581,570 | 1.247 | 12,000,055 | 560,020 |

vdot4a 相对 sw_base：instret -44.9%，cycle -47.2%。

## 文件

- `guest/apps/infer/cnn.c` / `cnn.h`：内核变体、权重预打包、运行时选择
- `guest/apps/infer/bench_main.c`：bench 入口（bit-exact 自检 + SYS_GET_PERF 采集）
- `scripts/regress/run_m5_bench.sh`：构建产物检查、跑模拟器、校验 PASS、写报告
- `Makefile`：`bench-m5-a1` / `check-m5-bench` 目标；已接入 `all`（`test` 经由 `check-m5` 未含 bench，独立目标）
