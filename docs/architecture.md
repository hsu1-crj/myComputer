# MyComputer 系统架构

> 规格细节以 `docs/memory_map.md`（地址空间/CLINT/MMIO/CSR/custom-0 编码）与
> `docs/syscall_abi.md`（syscall ABI）为唯一依据；本文给出模块视图与数据流。

## 1. 总体结构

系统分三层：**宿主模拟器**（`emu/`，纯 C11 + SDL2）、**Micro-OS 内核 + 用户应用**
（`guest/`，RV32IM_Zicsr freestanding，编译为 `build/kernel.elf`）以及**只读资产**
（RomFS，宿主启动时经 `-r` 装入 `0x8100_0000`）。无 MMU，M/U 两级特权由总线
地址权限矩阵强制（见 §3）。

```mermaid
flowchart TB
    subgraph HOST["宿主机模拟器 emu/（纯 C11 + SDL2）"]
        MAIN["main.c<br/>CLI 解析 / 主循环<br/>--cpi-model --dcache --custom-ext --stats"]
        CPU["cpu.c<br/>RV32IM_Zicsr 取指-译码-执行<br/>M/U 特权级"]
        CSR["csr.c<br/>mstatus/mie/mip/mepc/mcause/mtval<br/>mcycle·minstret·mloads/mstores"]
        BUS["bus.c<br/>地址译码 + M/U 权限 + 对齐检查<br/>Access/Misaligned Fault (mcause 0-7)"]
        CLINT["clint.c<br/>mtime/mtimecmp @0x0200_0000<br/>mtime += 每 N 条指令"]
        CACHE["cache.c<br/>L1 D-Cache 影子计时模型<br/>写回+写分配, 4/8/16KB×32/64B×1/2/4way<br/>miss → +12 cycle (仅计时)"]
        SDL["dev_sdl.c<br/>960×540 ABGR8888 窗口<br/>UART stdout / KBD / Mouse<br/>F1 统计侧栏"]
        LOADER["loader.c<br/>ELF32 PT_LOAD 加载<br/>内核RAM/用户RAM 越界拒绝"]
        STATS["stats.c<br/>instret/cycle/loads/stores/MIPS<br/>miss_rate / mem_stall"]
    end

    subgraph PHYS["物理内存 bus 地址映射"]
        KRAM["0x8000_0000 内核 RAM 4MB<br/>R/W/X 仅 M"]
        URAM["0x8040_0000 用户 RAM 12MB<br/>R/W/X M+U"]
        MMIO["0x1000_0000 MMIO 寄存器<br/>UART/HALT/HOST_TIME/KBD/MOUSE/FB_*<br/>仅 M"]
        CLINTMM["0x0200_0000 CLINT<br/>仅 M"]
        FB["0x2000_0000 FRAMEBUFFER 4MB<br/>R/W M+U (取指禁止)"]
        ROMFS["0x8100_0000 RomFS 只读 64MB 窗口<br/>R M+U, 写→Fault 7"]
    end

    subgraph GUEST["Guest RV32IM_Zicsr（build/kernel.elf，Micro-OS）"]
        TRAP["trap.S / trap.c<br/>双栈切换 (mscratch)<br/>mcause 分发 / mret trampoline"]
        KERN["kernel.c<br/>菜单 / 自检 / 应用调度<br/>系统调用分发"]
        SYSC["syscall.c<br/>SYS_GET_PERF / sys_exit …<br/>docs/syscall_abi.md"]
        ELFLOAD["elf_load.c<br/>RomFS 零拷贝 ELF 加载到用户 RAM"]
        ROMFSG["romfs.c / common/romfs.h<br/>RFS0 头 + 40B entry, 4KB 对齐"]
        subgraph APPS["用户应用（U 态, 0x8040_0000+）"]
            SLIDES["slides<br/>QOI 幻灯片 + 键盘"]
            INFER["infer<br/>TinyCNN INT8 推理<br/>sw_base/vdot4/vdot4a"]
            FAULT["fault_demo<br/>5 类越权注入自检"]
            M5B["m5bench<br/>Conv2 GEMM 4 配置计时"]
        end
        CRT0["crt0_user.S<br/>用户栈顶 0x8100_0000"]
    end

    ASSETS[["RomFS 资产<br/>slides.pack (QOI) · model.bin (per-channel INT8)<br/>mnist_samples.bin · *.elf"]]
    TESTS[["guest/isa-tests<br/>rv32ui/rv32um/rv32mi + 自写回归<br/>(M1-M5, tohost 退出协议)"]]

    CPU -->|"每条指令 fetch/lw/sw"| BUS
    CPU <--> CSR
    CPU -->|"load/store 探测(计时)"| CACHE
    BUS --> CLINTMM
    BUS --> MMIO
    BUS --> FB
    BUS --> KRAM
    BUS --> URAM
    BUS --> ROMFS
    CLINTMM --> CLINT
    CLINT -->|"mip.MTIP → mcause 0x80000007"| CPU
    MMIO --> SDL
    FB --> SDL
    MAIN --> CPU
    MAIN --> LOADER
    MAIN --> STATS
    LOADER --> KRAM
    LOADER --> URAM
    LOADER -->|"-r 打包"| ROMFS
    ASSETS --> ROMFS
    TESTS -->|"--headless 运行"| MAIN

    KERN --> SYSC
    KERN --> ROMFSG
    ROMFSG -->|"读 0x8100_0000"| ROMFS
    ELFLOAD -->|"ELF→用户RAM"| URAM
    APPS -->|"ecall"| TRAP
    TRAP --> KERN
    TRAP -->|"mret 恢复"| APPS
    APPS -->|"普通 load/store"| BUS
    SLIDES -->|"FB_CTRL 提交"| FB
    INFER -->|"vdot4a custom-0"| CPU
    M5B -->|"mcycle/minstret CSR"| CSR
```

## 2. 关键设计点

- **总线即安全边界**：`emu/bus.c` 对每次 X/R/W 先查对齐、再查映射与 M/U 权限
  （`docs/memory_map.md` §一），异常经 `mcause`/`mtval` 上报；硬件不做地址拆分。
- **Cache 是纯影子计时模型**：`emu/cache.c` 只保存 tag/valid/dirty/LRU 与统计，
  所有数据访问仍走原总线通路，功能结果与缓存状态无关；不可缓存地址
  （CLINT、MMIO、显存、未映射）复用总线边界直接旁路。无 `--dcache` 时行为与
  M1–M4 逐位一致（M6 回归已验证）。
- **mtime 与性能模型解耦**：CLINT 按"每退休 N 条指令"递增（`--mtime-div`），
  与 `--cpi-model` / `--dcache` 计时互不影响，保证中断频率实验可复现。
- **RomFS 零拷贝**：`emu/loader.c` 与 `guest/os/romfs.c` 共用 `common/romfs.h`
  格式；应用 ELF 直接从 `0x8100_0000` 读取加载到用户 RAM，无宿主文件 I/O。
- **宿主/共享头文件**：`common/`（mmio.h、romfs.h、syscall_nums.h 等）同一份
  头文件被宿主 C11 与 Guest freestanding C11 两侧编译（M0 check 双侧语法检查）。

## 3. M/U 隔离边界（汇总）

| 边界 | 强制机制 | 回归验证 |
|---|---|---|
| U 不可访问 CLINT/MMIO | bus 权限矩阵 → Access Fault (5/7) | m2_faults, fault_demo[1] |
| U 不可读写内核 RAM | bus 权限矩阵 → Access Fault (5) | fault_demo[2] |
| U 不可在内核 RAM 取指 | bus 取指权限 → Access Fault (1) | fault_demo[3] |
| U 不可写 RomFS | bus 写保护 → Access Fault (7) | fault_demo[4] |
| U 不可访问 M 态 CSR | csr.c → Illegal Instruction (2) | fault_demo[5], rv32mi-p-* |
| 应用 ELF 不得落入内核 RAM | emu/loader.c PT_LOAD 校验 | run_m3 加载器拒绝用例 |

## 4. 契约与 ABI 入口

- 系统调用：`docs/syscall_abi.md`（`ecall` → trap.S → syscall.c）。
- MMIO/键码/CLINT 寄存器：`docs/memory_map.md` §二/§三/§四。
- custom-0 `vdot4`/`vdot4a` 编码与周期成本：`docs/memory_map.md` §八。

## 5. 相关图表

- M5-A1 内核对比：`docs/figures/m5_a1_bench.png`
- M5-A2 Cache 扫描：`docs/figures/m5_a2_cache.png`
