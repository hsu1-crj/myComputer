# MyComputer 系统调用 ABI 与内核陷阱契约

> 对应计划书版本：v1.3。作为 `common/syscall_nums.h`、`guest/os/trap.S`、`guest/os/syscall.c` 与 `guest/common/crt0_user.S` 的唯一接口规格。

---

## 一、调用约定（对齐 RISC-V Linux）

用户态应用（运行在 U 态，`0x8040_0000 ~ 0x80FF_FFFF`）通过执行 `ecall` 指令陷入 M 态内核（`mcause = 8`，Environment call from U-mode）：

| 寄存器 | 用途 | 约定 |
|---|---|---|
| `a7` (`x17`) | 系统调用号 | 见第二节系统调用表 |
| `a0 ~ a5` (`x10 ~ x15`) | 最多 6 个参数 | 32 位标量或用户态指针 |
| `a0` (`x10`) | 返回值 | 非负值表示成功或字节数；负值表示 `-errno` |
| 其他通用寄存器 | 调用者/被调用者状态 | 内核在 trap 帧中完整保存并恢复，除 `a0` 外其余通用寄存器对用户态透明保持不变 |

- 内核处理完 `ecall` 后，将保存的 `mepc` 加 `4`（跳过 4 字节 `ecall` 指令），再经 `mret` 返回 U 态（`sys_exit` 除外，直接进入退回菜单蹦床）。

### 标准错误码（`common/syscall_nums.h`）

| 宏名 | 值 | 含义 |
|---|---|---|
| `SYS_OK` | `0` | 成功 |
| `ENOSYS` | `1` | 未知系统调用号 |
| `EINVAL` | `2` | 非法参数（如空字符串、长度非法） |
| `EFAULT` | `3` | 用户指针越界或落入内核 RAM / MMIO 区 |
| `ENOENT` | `4` | RomFS 中未找到指定资源文件 |

*(系统调用失败时 `a0` 返回 `-ENOSYS`、`-EINVAL`、`-EFAULT`、`-ENOENT`。)*

---

## 二、最小系统调用表

精简原则：去除冗余拷贝接口（`sys_res_open`/`sys_res_read` 合并为零拷贝 `sys_res_find`），去除动态堆接口（应用侧采用静态 `.bss` / 静态 Arena）。

| 调用号 (`a7`) | 名称 | 参数签名 | 返回值 (`a0`) | 说明 |
|---|---|---|---|---|
| `1` | `SYS_WRITE` | `(int fd, const void *buf, uint32_t len)` | 实际写入字节数或 `-errno` | `fd = 1`（stdout）或 `2`（stderr）输出到 UART；内核严格校验 `[buf, buf+len)` |
| `2` | `SYS_EXIT` | `(int code)` | 不返回 | 结束当前用户应用，打印非零退出码（若有），通过统一蹦床安全返回 OS 菜单 |
| `3` | `SYS_FB_FLUSH` | `(void)` | `0` | 触发写 `FB_CTRL = 1`，将 `0x2000_0000` 显存刷新到 SDL2 窗口 |
| `4` | `SYS_READ_KEY` | `(void)` | 32 位事件值 | 非阻塞读取一次 `KBD_EVENT`：`0` 为队列空，否则 `bit31` 按下/抬起 + 低 16 位键码 |
| `5` | `SYS_READ_MOUSE` | `(uint32_t *out_xy, uint32_t *out_btn)` | `0` 或 `-EFAULT` | 读取 `MOUSE_XY` 与 `MOUSE_BTN` 写入用户缓冲（任一指针可为 `NULL` 表示不关心） |
| `6` | `SYS_GET_TIME` | `(uint64_t *out_us)` | `0` 或 `-EFAULT` | 读取 64 位 `HOST_TIME`（宿主机微秒数），**仅用于 UI 节拍** |
| `7` | `SYS_GET_PERF` | `(perf_counters_t *out)` | `0` 或 `-EFAULT` | 填 32 字节 `perf_counters_t`：64 位 `minstret`、64 位 `mcycle`、64 位 `mloads`、64 位 `mstores`（M5 实验采集；M4 之前只定义前两字段） |
| `8` | `SYS_RES_FIND` | `(const char *name, uint32_t *out_addr, uint32_t *out_size)` | `0` 或 `-errno` | 在 RomFS 中按名查找资源，直接返回 `0x8100_0000` 内的**只读物理地址**与字节大小（零拷贝） |

### 关键结构体（`common/syscall_nums.h`）

```c
typedef struct {
    uint64_t instret;   /* 退休指令数 (CSR minstret/minstreth) */
    uint64_t cycle;     /* 估算周期数 (CSR mcycle/mcycleh) */
} perf_counters_t;
```

### 64 位参数与结构体对齐要求
受 `-mstrict-align` 与严格总线对齐约束，所有通过指针回写 `uint32_t` 或 `uint64_t` 的输出缓冲区必须满足 **4 字节对齐**（`perf_counters_t` 内 `uint64_t` 在 `ilp32` ABI 下自然按 4/8 字节对齐，内核按两次 32 位写或确认对齐后写入）；若用户传入非对齐输出指针，内核直接返回 `-EFAULT`，防止在 M 态内核中触发 Misaligned 异常。

---

## 三、用户指针安全校验规则（防越权核心）

由于 M 态内核拥有访问全地址空间的权限，若不校验用户传入的指针，恶意或有 Bug 的 U 态程序可借助 `sys_write(1, 0x80000000, ...)` 窃取内核内存，或借 `sys_read_mouse(0x80001000, ...)` 覆写内核代码。因此 `guest/os/syscall.c` 必须封装两个校验函数并强制在所有指针参数上调用：

1. **可写用户缓冲校验 `check_user_rw(ptr, len, align)`**：
   - 检查对齐：`align > 1` 时 `(ptr & (align - 1)) == 0`；
   - 防回绕溢出：`len <= USER_RAM_SIZE` 且 `ptr >= USER_RAM_BASE` 且 `ptr + len <= USER_RAM_END`（即严格落在 `0x8040_0000 ~ 0x80FF_FFFF` 内）；
   - 否则返回 `-EFAULT`。
2. **只读用户缓冲校验 `check_user_ro(ptr, len)`**：
   - 允许落在 **用户 RAM**（`0x8040_0000 ~ 0x80FF_FFFF`），**或** **RomFS 有效范围**（`0x8100_0000 ~ 0x8100_0000 + romfs_total_size`）；
   - 防回绕溢出；绝不允许落入内核 RAM、CLINT 或 MMIO 区；
   - 否则返回 `-EFAULT`。
3. **只读字符串校验 `check_user_cstr(str, max_len)`**（用于 `sys_res_find` 的 `name`）：
   - 逐字节验证 `str[i]` 处于 `check_user_ro` 合法范围内，直到遇到 `'\0'` 或超过 `max_len`（如 31 字节）；超出长度仍无 `'\0'` 返回 `-EINVAL`，越界返回 `-EFAULT`。

---

## 四、M/U 双栈切换与 Trap 现场保护

### 4.1 `mscratch` 双栈约定
- **运行在 U 态时**：`mscratch` 恒保存当前内核栈顶地址（`KERNEL_STACK_TOP = 0x8040_0000`）；`sp` 为用户栈指针。
- **运行在 M 态时**：`mscratch` 置为 `0`（用于区分陷入来源：若 trap 入口换出的 `sp == 0`，说明陷入发生在 M 态内核内部，应换回原内核 `sp` 并进入内核 Panic，而非覆盖用户栈）。

### 4.2 Trap 入口流程（`guest/os/trap.S`）
```text
trap_entry:
  1. csrrw sp, mscratch, sp       # 交换 sp 与 mscratch
  2. bnez  sp, from_user          # 非 0 -> 来自 U 态，sp 现为内核栈
  3. csrrw sp, mscratch, sp       # 为 0 -> 来自 M 态内核（如内核态时钟中断或内核 Bug）
     j     save_context
from_user:
  # 此时 sp = 内核栈顶，mscratch = 用户 sp
save_context:
  4. addi  sp, sp, -144           # 分配 TrapFrame（31 个通用寄存器 + user_sp + mepc + mstatus + mcause + mtval）
  5. 保存 x1, x3..x31 到 TrapFrame；从 mscratch 读出原用户 sp 存入 TrapFrame，并将 mscratch 清零
  6. 读 mepc/mstatus/mcause/mtval 存入 TrapFrame
  7. call  trap_dispatch(TrapFrame *tf)
  # 返回流程（仅正常返回 U/M 态时到达此处）：
  8. 恢复 mepc、mstatus
  9. 若目标为 U 态（MPP == U）：把内核栈顶写回 mscratch，恢复所有通用寄存器与用户 sp
 10. mret
```

---

## 五、应用生命周期与异常统一退回菜单蹦床

为了保证演示 `fault_demo.elf`（故意访问 UART、内核 RAM 或写 RomFS）以及正常退出应用（按 `ESC` 调 `sys_exit`）时整个操作系统绝不死锁，内核采用**单栈单任务的统一蹦床**管理应用生命周期：

```text
kernel_main()
  └─> menu_loop()                      # M 态常驻循环，绘制主菜单并等待选择
        └─> run_user_app(elf_name)
              1. romfs_find(elf_name)  # 在 0x8100_0000 找到目标应用 ELF
              2. elf32_load_user()     # 校验所有 PT_LOAD 段均落于 0x8040_0000~0x80FF_FFFF，清零 .bss
              3. 设置内核返回点（保存 callee-saved s0..s11 + ra + sp 到全局 g_menu_ctx）
              4. 配置 mstatus.MPP = U, mstatus.MPIE = 1, mepc = elf_entry, mscratch = KERNEL_STACK_TOP
              5. 设置用户 sp = 0x8100_0000（亦在 crt0_user.S 中再次保证），清零其余寄存器后 mret 进入 U 态！

[运行中遇到以下任一情况]
  - 情况 A：应用调用 sys_exit(code)
  - 情况 B：U 态触发致命同步异常（Instruction/Load/Store Access Fault、Illegal Instruction、Misaligned）
        └─> trap_dispatch() 打印诊断（若是异常，打印 mcause / mepc / mtval 与人类可读原因）
        └─> kernel_return_to_menu(exit_code)
              1. 禁用内核嵌套陷阱标志，重置 mscratch = 0
              2. 从 g_menu_ctx 恢复内核 s0..s11、ra 与干净的内核 sp（类似极简 longjmp）
              3. 返回到 run_user_app() 调用处 -> 回到 menu_loop()！
```

- **时钟中断（`mcause = 0x8000_0007`）**：在 `trap_dispatch` 中累加内核 `tick_count`，重设 `mtimecmp = mtime + TICK_INTERVAL`，然后走正常 `mret` 返回被打断的 U 态指令继续执行，不影响应用运行。

---

## 六、用户态入口与 libc 分层约定

### 6.1 用户态启动汇编（`guest/common/crt0_user.S`）
每个独立应用（`slides.elf`、`infer.elf`、`fault_demo.elf`）链接 `link_user.ld`（基址 `0x8040_0000`）并以 `crt0_user.S` 的 `_start` 为 ELF 入口：
1. 将 `sp` 设置为 `__user_stack_top`（`0x8100_0000`）；
2. 清零 `.bss` 段（`__bss_start` 到 `__bss_end`，与内核 ELF 加载器双重保险）；
3. `call main`；
4. 将 `main` 的返回值（已在 `a0`）直接传入 `a7 = SYS_EXIT`，执行 `ecall`（永不返回）。

### 6.2 `printf` 输出分层
迷你 libc（`guest/common/printf.c`）仅声明外部符号 `void __libc_putchar(char c);`：
- **内核目标**链接 `guest/os/putchar_uart.c`：直接向 `0x1000_0000`（`UART_TX`）写字符；
- **用户应用目标**链接 `guest/common/putchar_sys.c`：缓冲一行（或单字节）通过 `SYS_WRITE(1, buf, len)` 陷入内核输出。

由于内核与应用各自独立链接为不同 ELF，两者完全不会发生符号冲突，且所有应用代码可无差别直接调用 `printf()`。
