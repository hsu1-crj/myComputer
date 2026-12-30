# M5-A2: L1 Data-Cache Model & GEMM Blocking Sweep (Simulator Side)

## 1. Cache model (emu/cache.c/.h)

Configurable L1 D-Cache *timing model* for the emulator:

```
./build/mycomputer --headless --cpi-model --dcache 8k,64,4 --stats build/m5bench.elf
```

- Geometry: capacity 4/8/16 KB, line 32/64 B, associativity 1/2/4 way
  (`--dcache <cap>,<line>,<ways>`, e.g. `--dcache 8k,64,4`).
- **Default off**: with no `--dcache` flag there is no cache model and the miss
  penalty is never charged; behaviour is bit-identical to M1-M4.
- The model is a *shadow timing model*: it keeps tag/valid/dirty/LRU state and
  statistics only, while every data access still goes through the existing bus
  path. Functional results therefore never depend on cache state.
- On every retired `load`/`store` the CPU probes the model
  (`dcache_access()`); a hit costs nothing, a miss charges
  `CPI_DCACHE_MISS_PENALTY = 12` cycles into `mcycle` (the Wave-1 placeholder,
  now owned by `cache.h`). Non-cacheable addresses — CLINT, MMIO region,
  framebuffer, unmapped (everything below `KERNEL_RAM_BASE`) — bypass the cache
  entirely, reusing the bus address-map boundaries.

### Write policy: write-back + write-allocate

Rationale:

1. The M5 workloads (Conv2 im2col + GEMM) stream stores into compact output
   tiles that are consumed again later; write-back keeps that store traffic
   on-chip, exactly like a real E31/Ibex-class L1D, and matches the in-order
   core cycle model.
2. Write-through would serialize every store to memory, making the store cost
   independent of locality and thereby hiding the very tiling effects that
   M5-A2 is designed to expose.

Dirty lines are counted as `writebacks` on victim eviction (no extra latency is
modelled for the writeback itself; the 12-cycle penalty already dominates).

### Replacement

- 1-way: direct-mapped.
- 2-way: true LRU (one victim bit per set).
- 4-way: tree pseudo-LRU (3-bit per-set state, `plru_pick` / `plru_touch`).

## 2. Workload bench (guest/apps/m5bench)

Kernel-mode bench replicating the M4 TinyCNN **Conv2** layer shape —
im2col `A[196x144]`, weights `W[32x144]`, output `Y[196x32]`, ≈ 39 KB working
set, deliberately larger than the biggest modelled L1 (16 KB). Four GEMM
configurations are timed with the guest's `mcycle`/`minstret` CSRs:

| cfg | description |
|---|---|
| `naive` | infer-style row × output-channel × K loop, 4-wide unroll |
| `tile` | row-block (16) × output-channel-block (8) loop tiling |
| `pack` | tiling + K-major packed weight panels（按 OB=8 输出通道交织权重，激活按字节读取） |
| `vdot4a` | tiling + packing + custom-0 `vdot4a` microkernel (`.insn r 0x0B,1,0x00`, needs `--custom-ext`) |

All four must produce a bit-exact output tensor (identical K accumulation
order); a mismatch halts with a non-zero exit code.

## 3. Sweep automation

- `make EMU_NO_SDL=1 bench-m5-a2` → `scripts/regress/run_m5_cache.sh`：每个
  (Cache 几何 × GEMM 配置) 单独启动一次模拟器进程（`-DM5BENCH_ONLY` 单配置 ELF），
  共 4 个无 Cache 基线 + 4/8/16 KB × 32/64 B × 1/2/4-way × 4 配置 = **76 次独立运行**。
  因此 `--stats` 的 `miss_rate` / `mem_stall` 属于该 kernel 自身，不再把整轮均值
  复制给四个配置。
- 脚本跨全部 76 个进程比对输出 `checksum`，任一不一致或 stats 解析失败即非零退出；
  绘图命令失败同样在 `set -e` 下直接失败。
- 自动产物：`build/m5_a2_cache.csv`（76 行）、`build/m5_a2_cache.md`（逐配置表格）
  与 `build/m5_a2_cache.png`（固定 32B/2way 下的各配置 miss rate 与 cycles，虚线为同配置
  无 Cache 基线，绘图脚本 `tools/plot_m5_cache.py`）。

## 4. Architecture findings (per-kernel runs)

无 Cache 时四配置指令数：naive ≈ 20.23 M、tile ≈ 20.28 M、pack ≈ 13.74 M、
vdot4a ≈ 7.35 M（4 次迭代总计），vdot4a 相对 naive 减少约 63% 指令数。
按 kernel 独立测量后，小容量直接映射下的冲突缺失差异显现出来：

| cache | naive miss | tile miss | pack miss | vdot4a miss |
|---|---:|---:|---:|---:|
| 4k/32B/1way | 1.14% | 0.83% | 1.17% | 5.32% |
| 16k/64B/4way | 0.05% | 0.05% | 0.09% | 0.46% |

`vdot4a` 内核每次迭代在栈上重打包 `aw`/`ww` 面板，在 4 KB/32 B/1-way 下产生明显
额外冲突缺失（5.32%，高于 naive 的 1.14%）；容量与相联度升到 16 KB/64 B/4-way 后，
四种实现缺失率全部降到 0.5% 以下，计算指令数优势转化为端到端周期优势
（4k/32/1way 下 vdot4a cycle ≈ 12.25 M vs naive ≈ 31.60 M）。完整数据见
`build/m5_a2_cache.csv` 与 `build/m5_a2_cache.md`。
