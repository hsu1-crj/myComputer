# M6: Windows 交叉编译与打包（跨平台兜底）

## 目的

现场演示机不一定能运行 Linux。M6 提供一条从源码直接产出 Windows x86-64
模拟器的路径，并把模拟器与全部演示资产打成单 zip，复制到任何 Windows
机器解压即可运行，作为 Linux 现场演示的备用方案。

## 构建步骤（在 Fedora 开发机上执行）

1. 安装 mingw64 交叉工具链（仅首次）：

   ```bash
   sudo dnf install -y mingw64-gcc mingw64-SDL2
   ```

2. 确保宿主侧产物已构建（`win-package` 目标会按依赖自动构建缺失项）：

   ```bash
   make -j"$(nproc)" kernel.elf slides.elf infer.elf \
        build/slides.pack build/model.bin build/mnist_samples.bin
   ```

3. 一键交叉编译 + 打包：

   ```bash
   make win-package
   ```

   产物：`build/MyComputer-win64.zip`，内含

   | 文件 | 说明 |
   | --- | --- |
   | `win/MyComputer.exe` | 交叉编译的 RV32IM 模拟器（-O2，已 strip） |
   | `win/SDL2.dll` / `win/SDL3.dll` | SDL2 兼容层与 SDL3 运行时（动态链接随附） |
   | `win/README-win.txt` | Windows 侧快速使用说明 |
   | `slides.pack` / `model.bin` / `mnist_samples.bin` | M4 演示资产 |
   | `kernel.elf` / `slides.elf` / `infer.elf` | 内核与两个用户程序（romfs 镜像） |

## 链接策略（实际探测结果：动态链接 + 随附 DLL）

脚本优先尝试静态链接（sys-root 中存在 `libSDL2.a` 时用
`-Wl,-Bstatic -lSDL2`，exe 单文件自包含）。本机实际探测（sdl2-compat 包，
基于 SDL3）**没有静态库**（无 `libSDL2.a` / `libSDL3.a`，只有
`libSDL2.dll.a`），因此实际走动态链接分支：

- exe 链接 `libSDL2.dll.a`（`file` 确认 PE32+ x86-64）；
- 脚本把 `<sys-root>/mingw/bin/SDL2.dll`（sdl2-compat 层）与
  `SDL3.dll`（compat 底层运行时）一并复制进 `build/win/`；
- 再用 `x86_64-w64-mingw32-objdump -p` 扫描 exe 的 DLL 导入表，凡是
  sys-root/bin 里存在、且不属于 Windows 系统库（kernel32/msvcrt 等）的
  DLL 都随附进包（当前导入表只有 `SDL2.dll` + 系统 DLL，SDL3.dll 由
  SDL2 compat 在运行时 dlopen，已随附）。

exe 的完整依赖因此全部自足于 zip 内。

## 冒烟验证（wine）

开发机 wine 下运行无头模式通过：

```bash
wine build/win/MyComputer.exe --headless --stats --max-insts 100000 \
     -r build/slides.elf -r build/infer.elf -r build/slides.pack \
     -r build/model.bin -r build/mnist_samples.bin build/kernel.elf
```

输出与 Linux 版一致：内核 boot 日志、RomFS 发现 5 个文件、菜单进入，
直至 `--max-insts` 上限正常停机。SDL3 在 wine 下初始化正常。

## Windows 侧使用说明（备用方案流程）

1. 把 `build/MyComputer-win64.zip` 拷贝到 Windows 机器（U 盘/网盘均可），
   解压到任意目录（例如 `C:\MyComputer`）。
2. 打开 `cmd` 或 PowerShell，`cd` 到解压目录，然后：

   ```bat
   cd build
   MyComputer.exe -r slides.elf -r infer.elf -r slides.pack -r model.bin -r mnist_samples.bin kernel.elf
   ```

   即得到与 Linux `make run-m4` 完全相同的窗口演示（幻灯片 + Tiny CNN
   手写数字识别 + 状态栏）。
3. 现场若不适合开窗口，用无头模式做确定性演示：

   ```bat
   MyComputer.exe --headless --stats -r slides.elf -r infer.elf -r slides.pack -r model.bin -r mnist_samples.bin kernel.elf
   ```

   逐条解释终端 boot 日志、RomFS 发现、逐层推理哈希与 instret/cycle
   统计即可；`--dump-fb-seq`、`--inject-keys` 与 Linux 版一致。

### 兜底顺序

1. Linux 开发机现场演示（主）；
2. Windows exe 窗口演示（备用方案，本包）；
3. Windows exe 无头模式 + 预先导出的 `--dump-fb-seq` 帧序列（投影或录屏兜底）。

## 工具链缺失时的行为

未安装 mingw64 工具链时，`make win-package` / `scripts/build_win.sh`
会立即失败并打印安装指引：

```
[build_win] ERROR: 'x86_64-w64-mingw32-gcc' not found.
[build_win] Install the mingw64 cross toolchain first:
  sudo dnf install -y mingw64-gcc mingw64-SDL2
```

不会产生半成品 zip。

## 与 M0-M5 的关系

- 模拟器源码不变：`emu/*.c` 仍是纯 C11 + SDL2，Windows 交叉编译依赖同一
  份代码与同一条命令行接口（`--headless`/`--stats`/`--dump-fb-seq`/
  `--inject-keys`、`-r` romfs），验收语义与 M1-M5 回归一致。
- 宿主 Linux 的回归（`make test`）不受影响；`win-package` 是新增的独立
  产物路径。
