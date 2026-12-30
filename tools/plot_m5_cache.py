#!/usr/bin/env python3
"""tools/plot_m5_cache.py - M5-A2 L1 D-Cache sweep comparison figure.

Reads the CSV produced by scripts/regress/run_m5_cache.sh (one emulator run
per (cache geometry, GEMM config) point — per-kernel miss-rate accounting)
and draws, at a fixed representative geometry (32B line, 2-way):
  1. Miss rate vs cache capacity, one series per GEMM config.
  2. Total cycles vs cache capacity, one solid series per GEMM config
     (no-cache cycles as horizontal dashed lines in matching colors).

Usage: python tools/plot_m5_cache.py [csv] [png] [line] [ways]
"""
import csv
import os
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402
from matplotlib.lines import Line2D  # noqa: E402

CFGS = ["naive", "tile", "pack", "vdot4a"]
CAP_KB = [4, 8, 16]


def main() -> int:
    csv_path = sys.argv[1] if len(sys.argv) > 1 else "build/m5_a2_cache.csv"
    png_path = sys.argv[2] if len(sys.argv) > 2 else "build/m5_a2_cache.png"
    line = sys.argv[3] if len(sys.argv) > 3 else "32"
    ways = sys.argv[4] if len(sys.argv) > 4 else "2"
    fixed = f"{line}/{ways}way"  # matches CSV labels "<cap>k/<line>/<ways>way"

    rows: dict[tuple[str, str], dict] = {}
    with open(csv_path, newline="") as f:
        for row in csv.DictReader(f):
            rows[(row["cache"], row["cfg"])] = row

    for cfg in CFGS:
        if ("off", cfg) not in rows:
            print(f"plot_m5_cache: missing off/{cfg} row", file=sys.stderr)
            return 1
    for cap in CAP_KB:
        for cfg in CFGS:
            if (f"{cap}k/{fixed}", cfg) not in rows:
                print(f"plot_m5_cache: missing {cap}k/{fixed}/{cfg} row",
                      file=sys.stderr)
                return 1

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(12.5, 4.8))

    # Panel 1: per-config miss rate at the fixed geometry.
    for cfg in CFGS:
        mr = [float(rows[(f"{cap}k/{fixed}", cfg)]["miss_rate_pct"])
              for cap in CAP_KB]
        ax1.plot(CAP_KB, mr, marker="o", label=cfg)
    ax1.set_xlabel("L1 D-cache capacity (KB)")
    ax1.set_ylabel("miss rate (%)")
    ax1.set_title(f"D-cache miss rate per GEMM config ({fixed})")
    ax1.set_xticks(CAP_KB)
    ax1.legend(fontsize=9)
    ax1.grid(alpha=0.3)

    # Panel 2: per-config cycles at the fixed geometry, with each config's
    # no-cache cycles drawn as a horizontal dashed reference in the same color.
    for cfg in CFGS:
        off_cycle = int(rows[("off", cfg)]["cycle"])
        cyc = [int(rows[(f"{cap}k/{fixed}", cfg)]["cycle"]) for cap in CAP_KB]
        (curve,) = ax2.plot(CAP_KB, cyc, "-", marker="o", label=cfg)
        ax2.axhline(off_cycle, color=curve.get_color(), ls="--", alpha=0.45)
    ax2.set_xlabel("L1 D-cache capacity (KB)")
    ax2.set_ylabel("cycles")
    ax2.set_title(f"Conv2 GEMM cycles per config ({fixed})")
    ax2.set_xticks(CAP_KB)
    ax2.set_xlim(3.5, 16.5)
    handles, labels = ax2.get_legend_handles_labels()
    handles.append(Line2D([0], [0], color="gray", ls="--", alpha=0.6))
    labels.append("no-cache (same cfg)")
    ax2.legend(handles, labels, fontsize=8)
    ax2.grid(alpha=0.3)

    fig.tight_layout()
    os.makedirs(os.path.dirname(png_path) or ".", exist_ok=True)
    fig.savefig(png_path, dpi=150)
    print(f"[plot_m5_cache] wrote {png_path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
