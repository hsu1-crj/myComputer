#!/usr/bin/env bash
# scripts/build_win.sh - Cross-compile the emulator for Windows x86-64 with
# mingw64 and stage build/win/ ready for zipping:
#
#   build/win/MyComputer.exe     the emulator (--headless/--stats/--dump-fb-seq
#                                supported; SDL2 window mode included when
#                                mingw64-SDL2 is available)
#   build/win/SDL2.dll           only when dynamic linking is used
#   build/win/README-win.txt     quick usage notes for the demo machine
#
# Linking strategy (first available wins):
#   1. static:  -static-libs... full static link against libSDL2.a (single exe,
#               no DLLs to ship) — preferred;
#   2. dynamic: link against libSDL2.dll.a and ship SDL2.dll next to the exe.
#
# Requires: x86_64-w64-mingw32-gcc and (for window mode) mingw64-SDL2:
#   sudo dnf install -y mingw64-gcc mingw64-SDL2

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

CC="${CC:-x86_64-w64-mingw32-gcc}"
OUT_DIR="build/win"
EXE="$OUT_DIR/MyComputer.exe"

EMU_SRCS="emu/bus.c emu/cache.c emu/clint.c emu/cpu.c emu/csr.c emu/dev_sdl.c emu/loader.c emu/main.c emu/stats.c"

need() {
	if ! command -v "$1" >/dev/null 2>&1; then
		echo "[build_win] ERROR: '$1' not found." >&2
		echo "[build_win] Install the mingw64 cross toolchain first:" >&2
		echo "  sudo dnf install -y mingw64-gcc mingw64-SDL2" >&2
		exit 1
	fi
}

need "$CC"
need "$(echo "$CC" | sed 's/-gcc$/-strip/')"

SDL2_PREFIX="$(x86_64-w64-mingw32-pkg-config --variable=prefix SDL2 2>/dev/null || true)"
[ -z "$SDL2_PREFIX" ] && SDL2_PREFIX="/usr/x86_64-w64-mingw32/sys-root/mingw"

CFLAGS="-std=c11 -O2 -Wall -Wextra -Icommon -I$SDL2_PREFIX/include/SDL2"
LIBS="-L$SDL2_PREFIX/lib -lSDL2 -mwindows"

# Decide static vs dynamic: prefer a real static libSDL2.a.
if [ -f "$SDL2_PREFIX/lib/libSDL2.a" ]; then
	LINK_MODE="static"
	LIBS="-L$SDL2_PREFIX/lib -Wl,-Bstatic -lSDL2 -Wl,-Bdynamic -mwindows -static-libgcc"
else
	if [ ! -f "$SDL2_PREFIX/lib/libSDL2.dll.a" ]; then
		echo "[build_win] ERROR: no libSDL2.a or libSDL2.dll.a under $SDL2_PREFIX/lib." >&2
		echo "[build_win] Install mingw64 SDL2 first:" >&2
		echo "  sudo dnf install -y mingw64-gcc mingw64-SDL2" >&2
		exit 1
	fi
	LINK_MODE="dynamic"
fi

echo "[build_win] link mode: $LINK_MODE (SDL2 prefix: $SDL2_PREFIX)"
mkdir -p "$OUT_DIR"

echo "[build_win] compiling emu/*.c -> $EXE"
# keeps the Win32 code paths explicit if any host code grows
# platform branches; the emulator sources are otherwise plain C11 + SDL2.
"$CC" $CFLAGS $EMU_SRCS $LIBS -o "$EXE"
x86_64-w64-mingw32-strip "$EXE"

if [ "$LINK_MODE" = "dynamic" ]; then
	# Ship the runtime DLLs next to the exe so the zip is self-contained.
	# SDL2.dll is the sdl2-compat layer and itself loads SDL3.dll.
	for dll in SDL2.dll SDL3.dll; do
		if [ -f "$SDL2_PREFIX/bin/$dll" ]; then
			cp -f "$SDL2_PREFIX/bin/$dll" "$OUT_DIR/$dll"
		else
			echo "[build_win] WARNING: $SDL2_PREFIX/bin/$dll not found; exe may not run." >&2
		fi
	done
	# Copy any other non-system DLL the exe imports (e.g. libwinpthread-1.dll).
	for dep in $(x86_64-w64-mingw32-objdump -p "$EXE" | sed -n 's/.*DLL Name: \([A-Za-z0-9._-]*\.dll\)$/\1/pi'); do
		case "$(echo "$dep" | tr '[:upper:]' '[:lower:]')" in
			ntdll.dll|kernel32.dll|user32.dll|gdi32.dll|shell32.dll|advapi32.dll|ws2_32.dll|ole32.dll|oleaut32.dll|imm32.dll|version.dll|setupapi.dll|winmm.dll|comdlg32.dll|rpcrt4.dll|bcrypt.dll|ucrtbase.dll|msvcrt.dll) ;;
			*)	if [ -f "$SDL2_PREFIX/bin/$dep" ]; then
					cp -f "$SDL2_PREFIX/bin/$dep" "$OUT_DIR/$dep"
					echo "[build_win] shipped extra DLL: $dep"
				else
					echo "[build_win] WARNING: exe imports $dep but no DLL found in sys-root." >&2
				fi ;;
		esac
	done
else
	rm -f "$OUT_DIR"/SDL*.dll
fi

cat > "$OUT_DIR/README-win.txt" <<EOF
MyComputer (RV32IM Micro-OS emulator) - Windows x86-64 build
============================================================

Files
  MyComputer.exe   the emulator (SDL2 window + headless modes)
  SDL2.dll/SDL3.dll SDL2 compat + SDL3 runtime, present in dynamic-link
                   builds only; keep them next to MyComputer.exe

Quick start (windowed demo, same as the Linux run)
  MyComputer.exe -r build\slides.elf -r build\infer.elf -r build\slides.pack -r build\model.bin -r build\mnist_samples.bin build\kernel.elf

Headless / scripted use (no window; deterministic logs)
  MyComputer.exe --headless --stats -r build\slides.elf ... build\kernel.elf

Notes
  - The romfs (-r) files shipped in this zip live under build\ next to this
    README; run from the folder that contains them (or give full paths).
  - Keyboard, framebuffer and shutdown behaviour are identical to the Linux
    build; see docs/m6_windows.md for the full cross-platform fallback workflow
    (use this exe when the demo machine cannot run Linux).
EOF

echo "[build_win] staged: $(ls "$OUT_DIR")"
