#!/usr/bin/env bash
# scripts/regress/run_m5_cache.sh - M5-A2 L1 D-Cache model sweep (simulator side).
#
# Runs guest/apps/m5bench (Conv2 GEMM workload, ~39 KB working set > max
# modelled L1 of 16 KB) over four GEMM configs (naive / tile / pack / vdot4a)
# and a 4/8/16 KB x 32/64 B x 1/2/4-way sweep, with --cpi-model --custom-ext.
#
# Each (geometry, config) point is a SEPARATE emulator process running the
# per-kernel build m5bench_<cfg>.elf (-DM5BENCH_ONLY), so the emulator
# --stats miss_rate / mem_stall describe that kernel alone (startup overhead
# is included and identical across geometries). instret/cycle come from the
# same process's emulator totals.
#
# Outputs:
#   build/m5_a2_cache.csv          raw per-run rows
#   build/m5_a2_cache.md           markdown summary tables
#   build/m5_a2_cache.png          comparison figure (tools/plot_m5_cache.py)
#
# Usage: scripts/regress/run_m5_cache.sh   (or: make EMU_NO_SDL=1 bench-m5-a2)

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

EMU="${EMU:-build/mycomputer}"
RUN_TIMEOUT="${RUN_TIMEOUT:-300}"
PLOT="tools/plot_m5_cache.py"
OUT_CSV="build/m5_a2_cache.csv"
OUT_MD="build/m5_a2_cache.md"

CFGS=(naive tile pack vdot4a)
REF_CHECKSUM=""

if [ ! -x "$EMU" ]; then
    echo "[run_m5_cache] FATAL: missing $EMU (build first: make EMU_NO_SDL=1)" >&2
    exit 1
fi
for cfg in "${CFGS[@]}"; do
    if [ ! -f "build/m5bench_${cfg}.elf" ]; then
        echo "[run_m5_cache] FATAL: missing build/m5bench_${cfg}.elf (make EMU_NO_SDL=1)" >&2
        exit 1
    fi
done

mkdir -p build
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "cache,cfg,instret,cycle,loads,stores,miss_rate_pct,mem_stall" > "$OUT_CSV"

# run_one <cache-label> <cfg> [emu-args...]
#   cache-label: "off" or "<cap>/<line>/<ways>way"
run_one() {
    local label="$1" cfg="$2"
    shift 2
    local elf="build/m5bench_${cfg}.elf"
    local rc=0
    env -u DISPLAY -u WAYLAND_DISPLAY timeout "$RUN_TIMEOUT" \
        "$EMU" --headless --cpi-model --custom-ext --stats "$@" \
        "$elf" > "$TMP_DIR/out.log" 2> "$TMP_DIR/err.log" || rc=$?
    if [ "$rc" -ne 0 ] || ! grep -Fq "[m5bench] ALL CONFIGS BIT-EXACT" "$TMP_DIR/out.log"; then
        echo "[run_m5_cache] FAIL: run '$label/$cfg' rc=$rc" >&2
        cat "$TMP_DIR/out.log" "$TMP_DIR/err.log" >&2
        exit 1
    fi

    # Parse the emulator stats line; missing fields are a hard error (no
    # silent zeros — a stats-line format change must fail the sweep loudly).
    local stats
    stats="$(grep -E '^\[emu\] stats: ' "$TMP_DIR/err.log" | tail -n 1)"
    if [ -z "$stats" ]; then
        echo "[run_m5_cache] FAIL: no [emu] stats line for '$label/$cfg'" >&2
        cat "$TMP_DIR/err.log" >&2
        exit 1
    fi
    local ins cyc lds sts mr ms
    ins="$(sed -nE 's/.*instret=([0-9]+).*/\1/p' <<<"$stats")"
    cyc="$(sed -nE 's/.* cycle=([0-9]+).*/\1/p' <<<"$stats")"
    lds="$(sed -nE 's/.* loads=([0-9]+).*/\1/p' <<<"$stats")"
    sts="$(sed -nE 's/.* stores=([0-9]+).*/\1/p' <<<"$stats")"
    # D-cache counters print on their own " dcache=..." line (dcache_print_stats).
    local dline
    dline="$(grep -E ' dcache=' "$TMP_DIR/err.log" | tail -n 1 || true)"
    mr="$(sed -nE 's/.* miss_rate=([0-9.]+)%.*/\1/p' <<<"$dline")"
    ms="$(sed -nE 's/.* mem_stall=([0-9]+).*/\1/p' <<<"$dline")"
    for v in "$ins" "$cyc" "$lds" "$sts"; do
        if [ -z "$v" ]; then
            echo "[run_m5_cache] FAIL: unparsable stats line for '$label/$cfg': $stats" >&2
            exit 1
        fi
    done
    # No --dcache => no miss_rate/mem_stall fields; mark them explicitly.
    [ -n "$mr" ] || mr="NA"
    [ -n "$ms" ] || ms="NA"

    # Cross-process bit-exactness: all 76 runs (all configs, all geometries)
    # must produce the exact same output checksum as the first run.
    local ck
    ck="$(sed -nE 's/.*checksum=(0x[0-9a-fA-F]+).*/\1/p' "$TMP_DIR/out.log" | tail -n 1)"
    if [ -z "$ck" ]; then
        echo "[run_m5_cache] FAIL: no checksum line for '$label/$cfg'" >&2
        exit 1
    fi
    if [ -z "$REF_CHECKSUM" ]; then
        REF_CHECKSUM="$ck"
    elif [ "$ck" != "$REF_CHECKSUM" ]; then
        echo "[run_m5_cache] FAIL: checksum mismatch at '$label/$cfg' ($ck != $REF_CHECKSUM)" >&2
        exit 1
    fi

    echo "$label,$cfg,$ins,$cyc,$lds,$sts,$mr,$ms" >> "$OUT_CSV"
    echo "[run_m5_cache] done: $label/$cfg (instret=$ins cycle=$cyc miss_rate=${mr}% mem_stall=$ms)"
}

echo "[run_m5_cache] baseline (dcache off), per config"
for cfg in "${CFGS[@]}"; do
    run_one "off" "$cfg"
done

for cap in 4k 8k 16k; do
    for line in 32 64; do
        for ways in 1 2 4; do
            for cfg in "${CFGS[@]}"; do
                run_one "${cap}/${line}/${ways}way" "$cfg" "--dcache" "${cap},${line},${ways}"
            done
        done
    done
done

# ---------------------------------------------------------------------------
# Markdown report
# ---------------------------------------------------------------------------
{
    echo "# M5-A2 L1 D-Cache sweep (Conv2 GEMM workload, m5bench)"
    echo ""
    echo "Guest: \`guest/apps/m5bench\` — Conv2 im2col+GEMM (M=196, K=144, OC=32,"
    echo "working set ≈ 39 KB > largest modelled L1 of 16 KB), 4 iterations per config."
    echo ""
    echo "Every (cache, config) point is a separate emulator process running the"
    echo "single-kernel build \`build/m5bench_<cfg>.elf\` (\`-DM5BENCH_ONLY\`), so"
    echo "each row's miss rate / mem stall describe that kernel alone. Each run"
    echo "includes identical startup overhead (LCG init + weight packing). All"
    echo "runs are cross-checked to produce the identical output checksum."
    echo ""
    echo "Command: \`./build/mycomputer --headless --cpi-model --custom-ext \\"
    echo "          [--dcache <cap>,<line>,<ways>] --stats build/m5bench_<cfg>.elf\`"
    echo "Miss penalty: ${PENALTY:-12} cycles/miss (CPI_DCACHE_MISS_PENALTY),"
    echo "write-back + write-allocate, LRU (2-way) / tree-PLRU (4-way)."
    echo ""
    echo "## No cache (off)"
    echo ""
    echo "| config | instret | cycle | loads | stores |"
    echo "|---|---|---|---|---|"
    awk -F, '$1=="off" {printf "| %s | %s | %s | %s | %s |\n", $2,$3,$4,$5,$6}' "$OUT_CSV"
    echo ""
    for cfg in "${CFGS[@]}"; do
        echo "## $cfg"
        echo ""
        echo "| cache | instret | cycle | miss rate % | mem stall cycles |"
        echo "|---|---|---|---|---|"
        awk -F, -v c="$cfg" '$1!="off" && $2==c {printf "| %s | %s | %s | %s | %s |\n", $1,$3,$4,$7,$8}' "$OUT_CSV"
        echo ""
    done
    echo "Figure: build/m5_a2_cache.png (tools/plot_m5_cache.py)."
} > "$OUT_MD"

echo "[run_m5_cache] wrote $OUT_CSV and $OUT_MD"

# Plot under the tools/ Python environment (uv, per repo convention).
if command -v uv > /dev/null 2>&1; then
    (cd tools && uv run python plot_m5_cache.py ../build/m5_a2_cache.csv ../build/m5_a2_cache.png)
else
    python3 "$PLOT" "$OUT_CSV" "build/m5_a2_cache.png"
fi
echo "[run_m5_cache] wrote build/m5_a2_cache.png"

echo "[run_m5_cache] M5-A2 CACHE SWEEP PASSED."
