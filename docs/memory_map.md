# MyComputer 内存映射与硬件规格速查表

> 对应计划书版本：v1.3。随开发阶段同步维护，作为 `common/mmio.h`、`common/romfs.h`、`emu/bus.c` 与 `emu/csr.c` 的唯一规格依据。

---

## 一、全局物理地址空间与 M/U 权限矩阵

系统无 MMU，采用 32 位物理地址空间、小端序（Little-Endian）。总线对每一次取指（**X**）、读（**R**）、写（**W**）均按当前特权级（M / U）进行权限与对齐校验：

| 地址区间（含两端） | 大小 | 区域名称 | M 态权限 | U 态权限 | 越权/未映射异常 | 引入 |
|---|---|---|---|---|---|---|
| `0x0000_0000 ~ 0x01FF_FFFF` | 32 MB | 未映射保留区 | 无 | 无 | Access Fault (`1/5/7`) | M1 |
| `0x0200_0000 ~ 0x0200_FFFF` | 64 KB | **CLINT** 定时器 | R / W | **无** | Access Fault (`1/5/7`) | M3 |
| `0x0201_0000 ~ 0x0FFF_FFFF` | — | 未映射保留区 | 无 | 无 | Access Fault (`1/5/7`) | M1 |
| `0x1000_0000 ~ 0x1FFF_FFFF` | 设备区 | **MMIO 外设寄存器** | R / W | **无** | Access Fault (`1/5/7`) | M1~M4 |
| `0x2000_0000 ~ 0x203F_FFFF` | 4 MB | **FRAMEBUFFER 显存** | R / W | **R / W** | 取指抛 `1` | M2 |
| `0x2040_0000 ~ 0x7FFF_FFFF` | — | 未映射保留区 | 无 | 无 | Access Fault (`1/5/7`) | M1 |
| `0x8000_0000 ~ 0x803F_FFFF` | 4 MB | **内核 RAM** | R / W / X | **无** | Access Fault (`1/5/7`) | M1 |
| `0x8040_0000 ~ 0x80FF_FFFF` | 12 MB | **用户 RAM** | R / W / X | **R / W / X** | — | M3 |
| `0x8100_0000 ~ 0x84FF_FFFF` | 上限 64 MB | **只读资源区 (RomFS)** | R | **R** | 写抛 `7`，取指抛 `1` | M3/M4 |
| `0x8500_0000 ~ 0xFFFF_FFFF` | — | 未映射保留区 | 无 | 无 | Access Fault (`1/5/7`) | M1 |

> **关键说明**：
> - **开机复位地址**：`PC = 0x8000_0000`（M 态）。
> - **内核栈与用户栈**：内核栈顶默认位于内核 RAM 顶部 `0x8040_0000`（向下生长）；用户栈顶默认位于用户 RAM 顶部 `0x8100_0000`（由 `crt0_user.S` 初始化，向下生长）。
> - **只读资源区动态分配**：地址窗口预留 64 MB，宿主机按 `-r` 实际装入总大小（4 KB 向上对齐）动态分配；访问超出实际加载大小的地址（仍在窗口内）视为未映射，抛出 Access Fault。
> - **严格对齐**：半字访问须 2 字节对齐，字访问与取指须 4 字节对齐；违反即抛出 Misaligned 异常（取指 `0` / 读 `4` / 写 `6`），不做硬件拆分。
> - **权限检查优先级**：先检查对齐异常，再检查地址映射与 M/U 权限异常（与 RISC-V 常见实现一致，确保 `rv32mi-p-ma_addr` 行为明确）。

---

## 二、CLINT 寄存器定义（基址 `0x0200_0000`，M 态专用）

所有寄存器均为小端，仅支持 4 字节对齐的 `lw`/`sw` 访问：

| 偏移 | 物理地址 | 名称 | 权限 | 说明 |
|---|---|---|---|---|
| `+0x4000` | `0x0200_4000` | `MTIMECMP_LO` | R/W | 64 位比较值低 32 位；写入后立即重评估 `mip.MTIP` |
| `+0x4004` | `0x0200_4004` | `MTIMECMP_HI` | R/W | 64 位比较值高 32 位；写入后立即重评估 `mip.MTIP` |
| `+0xBFF8` | `0x0200_BFF8` | `MTIME_LO` | R | 64 位单调计数器低 32 位 |
| `+0xBFFC` | `0x0200_BFFC` | `MTIME_HI` | R | 64 位单调计数器高 32 位 |

- **递增规则**：`mtime` 每退休 `N` 条指令递增 1（`N` 为模拟器启动参数，默认 `1`），与周期模型和 L1 D-Cache 模型完全解耦，保证实验开关不影响时钟中断频率。
- **中断条件**：当 `mtime >= mtimecmp` 时置位 `mip.MTIP`（bit 7）；写 `mtimecmp` 使其大于 `mtime` 时清零 `mip.MTIP`。当 `mstatus.MIE == 1 && mie.MTIE == 1 && mip.MTIP == 1` 时触发机器时钟中断（`mcause = 0x8000_0007`）。
- **复位默认值**：`mtime = 0`，`mtimecmp = 0xFFFF_FFFF_FFFF_FFFF`（避免开机未配置定时器就误触发中断）。

**RV32 读取 64 位计数器的标准协议**（适用于 `mtime` 与 `HOST_TIME`）：
```c
uint64_t read_u64_mmio(volatile uint32_t *lo, volatile uint32_t *hi) {
    uint32_t h1, l, h2;
    do {
        h1 = *hi;
        l  = *lo;
        h2 = *hi;
    } while (h1 != h2);
    return ((uint64_t)h1 << 32) | l;
}
```

**RV32 安全写入 64 位 `mtimecmp` 协议**（避免高低字更新瞬间误触发中断）：
```c
*MTIMECMP_LO = 0xFFFFFFFFu;
*MTIMECMP_HI = (uint32_t)(val >> 32);
*MTIMECMP_LO = (uint32_t)(val & 0xFFFFFFFFu);
```

---

## 三、MMIO 外设寄存器定义（基址 `0x1000_0000`，M 态专用）

所有寄存器要求 4 字节对齐读写；写入只读寄存器或读取只写寄存器返回 `0`（静默忽略），访问未定义偏移抛出 Access Fault。

| 偏移 | 物理地址 | 名称 | 权限 | 位域与功能说明 | 引入 |
|---|---|---|---|---|---|
| `+0x00` | `0x1000_0000` | `UART_TX` | W | 写入低 8 位（`val & 0xFF`），立即输出 1 字节到宿主机 `stdout` 并刷新（遇 `\n` 或立即 flush） | M1 |
| `+0x04` | `0x1000_0004` | `HALT` | W | 写入任意 32 位值：模拟器优雅停机，退出码取 `val & 0xFF`（测试约定 `0` 为 PASS，非 `0` 为 FAIL） | M1 |
| `+0x08` | `0x1000_0008` | `HOST_TIME_LO` | R | 宿主机自模拟器启动以来的微秒数低 32 位（基于 `SDL_GetPerformanceCounter()` / `timespec_get`） | M2 |
| `+0x0C` | `0x1000_000C` | `HOST_TIME_HI` | R | 宿主机微秒数高 32 位（**仅用于 UI 节拍，严禁用于论文性能实验**） | M2 |
| `+0x10` | `0x1000_0010` | `KBD_EVENT` | R | 键盘事件 FIFO 出队（容量建议 64 条）：`0` 表示队列空；非 `0` 时 `bit31 = 1` 按下 / `0` 抬起，`bits[15:0]` 为键码（恒 ≥ 1） | M2 |
| `+0x14` | `0x1000_0014` | `MOUSE_XY` | R | 当前鼠标在主屏内的坐标：`bits[15:0] = x`（`0..959`），`bits[31:16] = y`（`0..539`） | M4 |
| `+0x18` | `0x1000_0018` | `MOUSE_BTN` | R | 鼠标按键实时状态：`bit0` 左键、`bit1` 右键、`bit2` 中键（`1` 为按下） | M4 |
| `+0x20` | `0x1000_0020` | `FB_CTRL` | W | 写入 `1`：将 `0x2000_0000` 显存区域提交到 SDL2 窗口并刷新显示（若展开侧栏则同步重绘侧栏） | M2 |
| `+0x24` | `0x1000_0024` | `FB_INFO` | R | 只读分辨率信息：`bits[15:0] = 960`（宽），`bits[31:16] = 540`（高） | M2 |

> **SDL2 侧栏鼠标坐标过滤铁律**：当用户按 `F1` 展开右侧 `320×540` 实时统计侧栏（窗口尺寸变为 `1280×540`）时，`emu/dev_sdl.c` 必须拦截并丢弃 `x >= 960` 或 `y >= 540` 的鼠标移动与点击事件（保持 `MOUSE_XY` 在合法范围，且侧栏区点击不置位 `MOUSE_BTN`），防止 Guest 绘板越界写显存。`F1` 键由宿主机截获用于切换侧栏，不推入 `KBD_EVENT` FIFO。

---

## 四、自定义键码表（`common/mmio.h`）

规则：**所有有效键码恒 ≥ 1**，保证 `KBD_EVENT == 0` 唯一表示队列为空。`bit31 = 1` 为按下（`KEY_DOWN_MASK = 0x80000000u`），`bit31 = 0` 为抬起。

| 键码范围 / 值 | 按键含义 | 说明 |
|---|---|---|
| `0` | 无事件（保留） | 仅用于表示 FIFO 空 |
| `0x08` | `KEY_BACKSPACE` | 退格 |
| `0x09` | `KEY_TAB` | Tab |
| `0x0D` | `KEY_ENTER` | 回车 |
| `0x1B` | `KEY_ESC` | 返回菜单 / 退出应用 |
| `0x20 ~ 0x7E` | 可打印 ASCII（小写字母、数字、空格、标点） | 如 `'0'`=`0x30`、`'1'`=`0x31`、`'a'`=`0x61`、`KEY_SPACE`=`0x20` |
| `0x100` | `KEY_UP` | 方向键上 |
| `0x101` | `KEY_DOWN` | 方向键下 |
| `0x102` | `KEY_LEFT` | 方向键左（幻灯片上一页 / 上一个样本） |
| `0x103` | `KEY_RIGHT` | 方向键右（幻灯片下一页 / 下一个样本） |
| `0x104` | `KEY_PAGEUP` | PageUp |
| `0x105` | `KEY_PAGEDOWN` | PageDown |
| `0x106` | `KEY_HOME` | Home（跳至首页） |
| `0x107` | `KEY_END` | End（跳至末页） |

---

## 五、显存布局（`0x2000_0000`，M/U 态均 R/W）

- **分辨率**：默认 `960 × 540`（16:9），线性行主序存储。
- **像素格式**：每像素 4 字节，内存地址从低到高依次为 `R, G, B, A`（与 QOI 解码输出字节序一致）；在小端 32 位整数视图下为 `0xAABBGGRR`，宿主机端对应 `SDL_PIXELFORMAT_ABGR8888`。
- **字节计算**：像素 `(x, y)` 位于 `0x2000_0000 + (y * 960 + x) * 4`，总有效显存 `960 × 540 × 4 = 2,073,600` 字节（约 1.98 MB，远小于 4 MB 映射上限）。

---

## 六、只读资源区 RomFS 格式（`0x8100_0000`，M/U 态均只读）

模拟器启动时通过多个 `-r <path>`（或 `-r <name>=<path>`）参数在 `0x8100_0000` 自动生成以下紧凑只读结构，宿主机侧 `emu/loader.c` 与端侧内核共用 `common/romfs.h`：

```c
#define ROMFS_MAGIC 0x30534652u /* 小端 "RFS0" */

typedef struct {
    uint32_t magic;        /* ROMFS_MAGIC */
    uint32_t version;      /* 当前为 1 */
    uint32_t file_count;   /* 资源条目数量 */
    uint32_t total_size;   /* RomFS 有效总字节数（4KB 对齐） */
} romfs_header_t;          /* 16 字节 */

typedef struct {
    char     name[32];     /* 以 '\0' 结尾的 ASCII 文件名（如 "slides.elf"） */
    uint32_t offset;       /* 相对 0x8100_0000 的字节偏移（4KB 对齐） */
    uint32_t size;         /* 文件真实字节大小 */
} romfs_entry_t;           /* 40 字节 */
```

- **对齐规则**：`Header + file_count × Entry` 向上 4 KB 对齐后，依次摆放各文件 payload，每个文件起始地址均 **4 KB 对齐**（确保 `model.bin` 权重、`slides.pack` 与 ELF 镜像天然满足 4 字节/页对齐）。
- **典型挂载文件**：`slides.elf`、`infer.elf`、`fault_demo.elf`、`slides.pack`、`model.bin`、`mnist_samples.bin`。

---

## 七、必须实现的 CSR 清单（M3 引入）

未列出的 CSR 编号（以及 U 态试图读写任何 M 态 CSR）均抛出 Illegal Instruction 异常（`mcause = 2`）。

| CSR 编号 | 名称 | 权限 | 说明 |
|---|---|---|---|
| `0x300` | `mstatus` | M R/W | 实现 `MIE`(bit 3)、`MPIE`(bit 7)、`MPP`(bits 12:11，仅支持 `0`=U、`3`=M，写入非法值按 WARL 合法化) |
| `0x301` | `misa` | M RO | 固定返回 `0x4010_1100`（MXL=1 RV32，扩展位 I[8]、M[12]、U[20]）；写入忽略（WARL） |
| `0x304` | `mie` | M R/W | 至少实现 `MTIE`(bit 7) |
| `0x305` | `mtvec` | M R/W | 陷阱入口基址，仅支持 Direct 模式（bits 1:0 强制清零） |
| `0x340` | `mscratch` | M R/W | 陷阱双栈切换用（常态保存内核栈指针） |
| `0x341` | `mepc` | M R/W | 异常/中断返回 PC（低 2 位强制清零，因无 C 扩展） |
| `0x342` | `mcause` | M R/W | 异常/中断原因码（最高位 `1` 为中断、`0` 为异常） |
| `0x343` | `mtval` | M R/W | 故障虚拟/物理地址（Access/Misaligned）或非法指令机器码 |
| `0x344` | `mip` | M RO | 至少反映 `MTIP`(bit 7，由 CLINT 实时驱动) |
| `0xB00` / `0xB80` | `mcycle` / `mcycleh` | M R/W | 64 位估算周期计数器。默认（未开 `--cpi-model`）每条退休指令 +1（等于 `minstret`，M1-M4 口径）；开启 `--cpi-model` 后按 M5 顺序核周期模型累加（ALU 1、mul 3、div 32、CSR 2、load/store 1+缺失惩罚（Wave 2 前默认 0）、taken 分支 / `jal` / `jalr` +3） |
| `0xB02` / `0xB82` | `minstret` / `minstreth` | M R/W | 64 位退休指令计数器 |
| `0xB04` / `0xB84` | `mloads` / `mloadsh` | M RO | 64 位退休 load 计数（M5，模拟器维护，`SYS_GET_PERF` 与 `--stats` 同源） |
| `0xB05` / `0xB85` | `mstores` / `mstoresh` | M RO | 64 位退休 store 计数（M5，同上） |
| `0xF14` | `mhartid` | M RO | 硬件线程号，固定返回 `0`（写入抛 Illegal Instruction） |

> **注**：关于 `rv32mi-p-*` 测试：官方原版 `p` 宏会初始化 `medeleg`/`satp`/`pmp*`，与 `rv32mi-p-illegal` 对未实现 CSR 抛异常的要求冲突。M3 为 `rv32mi-p-{illegal,mcsr,ma_addr,scall,sbreak}` 提供精简版 `riscv_test.h`（保留 `mtvec`/`mret`/`tohost` 陷阱流，仅移除无 S 态/无 PMP 的启动配置）。

---

## 八、M5 自定义扩展指令编码约定（`custom-0`）

占用 RISC-V 标准预留的 `custom-0` opcode（`0b0001011 = 0x0B`），R-type 编码，内联汇编使用 `.insn r 0x0B, funct3, funct7, rd, rs1, rs2`：

| 指令 | opcode | funct3 | funct7 | 读端口 | 精确语义（小端打包 4 × `int8_t`） |
|---|---|---|---|---|---|
| `vdot4` | `0x0B` | `0x0` | `0x00` | 2 (`rs1, rs2`) | `rd = Σ_{k=0..3} (int32_t)(int8_t)(rs1 >> 8k) * (int32_t)(int8_t)(rs2 >> 8k)` |
| `vdot4a` | `0x0B` | `0x1` | `0x00` | 3 (`rs1, rs2, rd`) | `rd = rd + Σ_{k=0..3} (int32_t)(int8_t)(rs1 >> 8k) * (int32_t)(int8_t)(rs2 >> 8k)` |

- 当 `rd == x0` 时结果照常丢弃（遵循 RISC-V `x0` 恒零规则）。
- 仅在模拟器传入 CLI 开关 `--custom-ext` 时启用；默认关闭时执行上述编码抛出 Illegal Instruction 异常（`mcause = 2`，`mtval` = 指令机器码）。
- 周期成本：`vdot4` / `vdot4a` 按 1 周期（ALU 级）计入 `--cpi-model` 模型的 `mcycle`。
