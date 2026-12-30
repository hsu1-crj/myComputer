# M6 指令集与全量回归测试报告

> 数据来源：`build/m6_test_results.log`（`make test` 全量回归，2026-12-30 14:25:23–14:25:46 +08，总时长 **23.744 s**，退出码 **0**，全绿）。
> 数字均可溯源到该日志或 `docs/` 既有文档，不另造数据。

---

## 一、总览

| 阶段 | 回归脚本 | PASS | FAIL | TOTAL |
|---|---|---:|---:|---:|
| M0 构建与冒烟 | `check-m0`（Makefile 内联） | — | — | 全部通过（见 §2） |
| M1 ISA + 故障 | `scripts/regress/run_m1.sh` | 69 | 0 | 69 |
| M2 显示外设 | `scripts/regress/run_m2.sh` | 25 | 0 | 25 |
| M3 特权/CLINT/Micro-OS | `scripts/regress/run_m3.sh` | 38 | 0 | 38 |
| M4 CNN 端到端 | `scripts/regress/run_m4.sh` | 14 | 0 | 14 |
| M5 周期模型 + 自定义指令 | `scripts/regress/run_m5.sh` | 5 | 0 | 5 |
| **合计（M1–M5 可数项）** | | **151** | **0** | **151** |

日志末尾：`=== make test exit: 0 | Wed Dec 30 14:25:46 +08 2026 ===`，各阶段均打印 `ALL Mx REGRESSION CHECKS PASSED`。

---

## 二、M0：构建与冒烟验收

验收内容：宿主机与 Guest 两侧 C11 语法检查、ELF 反汇编卫生、入口地址正确性。

日志摘录：

- `[check-m0] OK: build/m0_kernel_smoke.elf (entry=0x80000000, 32-bit RV32IM_Zicsr only, 0 gp refs, 0 soft-arith helpers)`
- `[check-m0] OK: build/m0_user_smoke.elf (entry=0x80400000, 32-bit RV32IM_Zicsr only, 0 gp refs, 0 soft-arith helpers)`
- `[check-m0] All M0 acceptance checks PASSED.`

要点：两枚冒烟 ELF 均为纯 RV32IM_Zicsr（无 gp 相对引用、无软浮点/软除法辅助符号），入口分别落在内核 RAM 基址 `0x8000_0000` 与用户 RAM 基址 `0x8040_0000`（与 `docs/memory_map.md` 一致）。

---

## 三、M1：RV32IM 指令集 + 总线故障模型

**测试构成**（对应日志四段）：

1. Smoke / Demo / `--itrace`：4 项（m0_kernel_smoke 常规与带指令 trace、m1_demo 反汇编卫生与运行）。
2. 官方 **riscv-tests `rv32ui-p-*`**：41 项（排除 `fence_i` 与 `ma_data`）。
3. 官方 **`rv32um-p-*`**（M 扩展）：8 项。
4. 自写回归 `m1_faults/*` + `rv32ui-p-ma_data`（严格对齐口径）：16 项。

自写故障测试逐项（exit 码与 `mcause` 均为预期值）：

| 测试 | 退出码 | mcause | 验证点 |
|---|---:|---:|---|
| rv32ui-p-ma_data (strict-align) | 1 | 4 | 严格对齐下非对齐 load |
| misaligned_fetch | 1 | 0 | 非对齐取指 |
| access_fault_fetch_mmio | 1 | 1 | MMIO 区取指 |
| illegal_opcode / illegal_csr / illegal_csr_write | 1 | 2 | 非法指令 / CSR 访问 |
| misaligned_load_lh / lw，misaligned_store_sh / sw | 1 | 4 / 6 | 数据非对齐 |
| access_fault_load_unmapped / past_ram / mmio_undef | 1 | 5 | 未映射 / 越界 / 未定义 MMIO 读 |
| access_fault_store_unmapped / mmio_undef | 1 | 7 | 未映射 / 未定义 MMIO 写 |
| ebreak_halt | 0 | — | 优雅停机 |

汇总表（日志原文）：Smoke/Demo/itrace 4/0、rv32ui 41/0、rv32um 8/0、m1_faults+ma_data 16/0，**TOTAL 69 PASS / 0 FAIL**。

---

## 四、M2：帧缓冲显示 + QOI + SDL2

**测试构成**：6 段，共 25 项。

- ELF / 宿主 C11 卫生（4 项）：`emu/*.c/*.h` 17 文件纯 C11，4 处 `fopen` 全为二进制模式。
- `m2_faults/*`（6 项）：显存取指（mcause=1, mtval=0x20000000）、显存非对齐 lw/sw（4/6）、MMIO 字节读（5, mtval=0x10000010）、MMIO 字节写（7, mtval=0x10000020）、MMIO 读写语义（exit 0）。
- headless m2_demo + 帧校验（9 项）：`--inject-keys right,right,left,esc`，产出 4 帧 P6 960×540（每帧 1555215 字节）；三场景 SHA-256 前缀 `36b85bb10a09 / ec1d931a417f / 8cc69f97131d` 互不相同；frame003（left→scene1）与 frame001 哈希一致（`ec1d931a417f`）；扩展按键序列 `2,space,pgup,3,1,q` 跨进程字节级确定性通过。
- m2_bench（4 项）：QOI 压缩 488849 字节（原始的 23%），解码 checksum `cb44212a` OK；单页解码 **82.50 ms**；整程序 stats `instret=215571593 cycle=215571593 loads=9550796 stores=11047849 wall_us=1395116`，**MIPS=154.52**（验收线 ≥ 25.0）。
- SDL2 动态链接 + `SDL_VIDEODRIVER=dummy` 启动（2 项）。
- M1 兼容（无显示环境 lazy SDL init，1 项）。

汇总：**25 PASS / 0 FAIL**。

---

## 五、M3：机器特权级、CLINT、Micro-OS 与 M/U 隔离

**测试构成**：5 段，共 38 项。

1. ELF 卫生 + 零堆检查（4 项）：kernel.elf / fault_demo.elf 无任何 `kmalloc/kfree/malloc/free` 符号。
2. 官方 **`rv32mi-p-*`**：5 core（illegal、mcsr、ma_addr、scall、sbreak）+ 7 bonus（shamt、ma_fetch、lh/lw/sh/sw-misaligned、instret_overflow），共 **12 项全 exit 0**。
3. CLINT/CSR/Bus 单元测试（3 项）：`m3_clint_test` 默认 `--mtime-div 1` 通过；`--mtime-div 4` 时 `mtime_delta div1=331 vs div4=83`（≈4 倍分频，符合 `docs/memory_map.md` 的 mtime 递增规则）。
4. Micro-OS 端到端隔离与恢复（14 项）：
   - 5 次注入故障全部被 OS 捕获并经 trampoline 恢复：U 态写 UART（mcause=7, mtval=0x10000000）、读内核 RAM（5, 0x80000000）、内核 RAM 取指（1, mepc=0x80000000）、写 RomFS（7, 0x81000000）、U 态读 CSR（Illegal Instruction, mcause=2）；**recovery 5/5**。
   - RomFS 零拷贝自检 **43/43**（fault_demo.elf @ 0x81001000，25860 B）；干净 `sys_exit(0)` 返回菜单；OS 运行期间 CLINT `timer_ticks=123`。
   - headless 14 帧 960×540，菜单帧 SHA-256 前缀 `4bab27bcae1d…`、自检帧 `f53e8620e93c…`。
   - 加载器安全：拒绝 PT_LOAD 落入内核 RAM 的恶意 ELF；零 `-r` 空 RomFS 可正常启动。
5. 负面 CLI/RomFS 检查（5 项）：缺失宿主文件 exit 1、重名 exit 1、文件名 >31 字符 exit 1、`--mtime-div 0` 与非数字 exit 2。

汇总：**38 PASS / 0 FAIL**。

---

## 六、M4：Tiny CNN 端到端闭环（bit-exact）

**测试构成**：5 段，共 14 项。

- 资产头校验（slides.pack / model.bin / mnist_samples.bin）通过。
- 宿主 emu 纯 C11 / 零 POSIX 卫生通过。
- `tools/ref_infer.py` 参考精度：**99/100（≥95 达标）**。
- 端到端闭环：Micro-OS 引导（RomFS 发现 2 个应用 + 3 个资产）→ slides.elf QOI 解码（按键 right,right,left 验证 slide 1 与 3）→ infer.elf 批量推理 **100 样本**，逐层 FNV 哈希与 ref_infer **bit-exact（100/100）**，设备精度等于参考精度（99 = 99）。
- 帧缓冲：9 帧 P6 全部落盘，SHA-256 **9 帧 8 个不同**（重复帧为 `19fdf7b04b02…`，对应重复场景），日志逐帧列出完整哈希。
- trampoline 恢复 + 干净关机通过；无 M4 资产与缺失 RomFS 文件的负面检查通过。

汇总：**14 PASS / 0 FAIL**。

---

## 七、M5：周期模型 + 自定义 INT8 指令

**测试构成**：4 段，共 5 项。

- `m5_vdot.elf` 构建 `-Werror` 干净，纯 RV32IM_Zicsr。
- 默认（无 `--custom-ext`）模式下 `vdot4/vdot4a` 触发 Illegal Instruction（mcause=2，mtval=指令机器码），符合 `docs/memory_map.md` §八。
- `--custom-ext` 模式：**vdot4 bit-exact 256/256** 对 C 参考 + vdot4a 链式累加 + `x0` 丢弃语义。
- 周期模型：默认口径 `cycle == instret`（215571578），load/store 计数 9550794 / 11047847；`--cpi-model` 下 `instret=215571624 cycle=289006812`（cycle > instret，CPI ≈ 1.34）。

汇总：**5 PASS / 0 FAIL**。

---

## 八、M5 实验数据交叉引用（非 make test，但同属 M6 验收输入）

### A1：vdot4/vdot4a vs 软件基线（`build/m5_a1_bench.md`，2026-12-30T03:09:29Z，8 样本）

| variant | instret | cycle | cycle/instret | loads | stores |
|---|---:|---:|---:|---:|---:|
| sw_base | 79,399,385 | 103,326,053 | 1.301 | 14,061,382 | 2,621,418 |
| vdot4 | 46,072,635 | 56,419,702 | 1.225 | 12,000,219 | 560,188 |
| vdot4a | 43,782,787 | 54,581,570 | 1.247 | 12,000,055 | 560,020 |

vdot4a 相对 sw_base：instret **−44.9%**，cycle **−47.2%**；内核符号体积 808 / 96 / 92 B。图：`docs/figures/m5_a1_bench.png`。

### A2：L1 D-Cache 扫描（`build/m5_a2_cache.csv`，76 次独立运行，本轮重跑复现）

无 Cache 基线（cycle）：naive 30,587,422 / tile 30,653,100 / pack 22,855,515 / vdot4a 10,836,006。代表性几何（32B/2way 见图；两端几何摘录）：

| cache | naive cycle (miss%) | tile | pack | vdot4a |
|---|---|---|---|---|
| 4k/32/1way | 31,597,042 (1.14%) | 31,386,396 (0.83%) | 23,456,475 (1.17%) | 12,247,134 (5.32%) |
| 16k/64/4way | 30,628,006 (0.05%) | 30,695,700 (0.05%) | 22,899,255 (0.09%) | 10,958,910 (0.46%) |

小容量直接映射下 vdot4a 的栈上面板重打包引入冲突缺失（5.32%）；16 KB/64 B/4-way 后全部 ≤0.46%，vdot4a 恢复端到端周期优势（10.96 M vs naive 30.63 M）。图：`docs/figures/m5_a2_cache.png`。

### 精度研究（`docs/m5_accuracy.md`）

MNIST 全测试集 10000 张：FP32 基线 98.59%，per-tensor / per-channel INT8 均 98.53%（差距 0.06 pp），逐样本不一致 8 vs 6，`model.bin` 沿用 per-channel。

---

## 九、结论

1. **指令集正确性**：官方 riscv-tests `rv32ui-p-*` 41 项、`rv32um-p-*` 8 项、`rv32mi-p-*` 12 项（5 core + 7 bonus）全部通过，覆盖 RV32IM_Zicsr 全部实现指令与 M 态 CSR/陷阱行为。
2. **故障模型完备**：自写 m1_faults（16 项）+ m2_faults（6 项）覆盖全部 7 类异常（mcause 0–7）及 MMIO 读写语义，exit 码与 mtval 逐项符合 `docs/memory_map.md` 规格。
3. **特权级与隔离**：M/U 权限矩阵的 5 类越权注入全部被捕获并经 trampoline 恢复（5/5），ELF 加载器拒绝越权 PT_LOAD，RomFS 负面输入全部被拒绝。
4. **端到端 bit-exact**：M4 设备端 100 样本逐层哈希与宿主参考完全一致；M5 vdot4 256/256 向量点积 bit-exact；QOI 解码 checksum 一致；帧序列哈希跨进程确定。
5. **性能与模型**：实测 154.52 MIPS（验收线 25）；`--cpi-model` 与 `--dcache` 影子计时模型功能位精确（无 flag 时与 M1–M4 行为逐位一致，A2 扫描 checksum 跨 76 进程一致）。
6. **总计 151 项可数回归 0 失败**，`make test` 23.744 s 全绿，M6 验收通过。
