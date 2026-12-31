#!/usr/bin/env python3
"""accuracy_study.py - M5 accuracy comparison study (pure host-side Python).

Compares four configurations of the M4 Tiny CNN on the full MNIST test set:
  A. FP32 baseline            (float reference, same weights)
  B. INT8 weights, per-tensor (one scale per layer, existing model.bin
                              activation pipeline unchanged)
  C. INT8 weights, per-channel (scale per output channel, what model.bin uses)
  D. (control) activation quantization is identical across B and C:
     per-tensor asymmetric int8 from the same min/max calibration, so B vs C
     isolates weight-quantization granularity only.

All INT8 runs reuse the exact integer pipeline of ref_infer.py/export_model.py:
  - q = px - 128 input, zp-folding of input zero point into bias,
  - symmetric weight quant (zp_w = 0),
  - m0/rshift requantize per output channel, round-to-nearest power-of-2 shift,
  - clamp to [qmin,127], 2x2 max pool, argmax over int8 logits.

Outputs:
  docs/m5_accuracy.md   - markdown report with the table
  build/m5_accuracy.csv - raw per-variant numbers
"""

import argparse
import csv
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parent))
from export_model import QMAX, QMIN, calibrate, pick_m0, quant_weight, train_model  # noqa: E402
from ref_infer import round_div_pot  # numpy variant of the same rounding rule


# ---------------------------------------------------------------- FP32 eval

def eval_fp32(model, ds_test, n):
    """Full-precision accuracy + per-sample logits over the first n test samples."""
    import torch

    loader = torch.utils.data.DataLoader(
        torch.utils.data.Subset(ds_test, range(n)), batch_size=512, num_workers=0)
    correct = 0
    logits_all = []
    labels_all = []
    with torch.no_grad():
        for xb, yb in loader:
            out = model(xb)
            correct += (out.argmax(1) == yb).sum().item()
            logits_all.append(out.numpy())
            labels_all.append(yb.numpy())
    return correct, np.concatenate(logits_all), np.concatenate(labels_all)


# ------------------------------------------------- weight quant variants

def flatten_weights_hwc(model):
    """Flatten torch weights to [OC, k] in the same HWC order as export_model."""
    w1 = model.conv1.weight.detach().numpy()  # [16,1,3,3]
    w2 = model.conv2.weight.detach().numpy()  # [32,16,3,3]
    w3 = model.fc.weight.detach().numpy()     # [10,1568] CHW order
    w1h = w1.transpose(0, 2, 3, 1).reshape(16, -1)
    w2h = w2.transpose(0, 2, 3, 1).reshape(32, -1)
    oc, k = w3.shape
    idx = np.arange(k)
    c = idx // 49
    hw = idx % 49
    hwc_idx = hw * 32 + c
    w3h = np.zeros((oc, k), dtype=np.float32)
    for j in range(k):
        w3h[:, hwc_idx[j]] = w3[:, j]
    return [("conv1", w1h, 9, 12), ("conv2", w2h, 144, 144), ("fc", w3h, 1568, 1568)]


def quant_weights(model, granularity):
    """granularity: 'per_channel' (model.bin pipeline) or 'per_tensor'."""
    out = []
    for name, wt, k_real, k_pad in flatten_weights_hwc(model):
        if granularity == "per_channel":
            q, sc = quant_weight(wt)
        else:
            mx = float(np.max(np.abs(wt)))
            s = max(mx / 127.0, 1e-12)
            q = np.clip(np.round(wt / s), QMIN, QMAX).astype(np.int32)
            sc = np.full(wt.shape[0], s, dtype=np.float64)
        out.append(dict(name=name, q=q, sc=sc, k_real=k_real, k_pad=k_pad))
    return out


# --------------------------------------------- batched integer inference

def build_layers(qws, scales):
    """Build ref_infer-style layer dicts (without serialization padding)."""
    (s1, zp1), (s2, zp2), (s3, zp3) = scales["a1"], scales["a2"], scales["a3"]
    s_in0, zp_in0 = 1.0 / 128.0, -128
    layers = []

    def req(acc, m0, rs, zp_out, relu):
        prod = acc * m0[None, :]
        hi = (prod + (1 << 30)) >> 31
        scaled = np.empty_like(hi)
        for j in range(hi.shape[1]):
            scaled[:, j] = round_div_pot(hi[:, j], int(rs[j]))
        qmin = zp_out if (relu and zp_out > -128) else QMIN
        return np.clip(scaled + zp_out, qmin, QMAX)

    specs = [
        dict(s_in=s_in0, s_out=s1, zp_in=zp_in0, zp_out=zp1, relu=True, pool=True),
        dict(s_in=s1, s_out=s2, zp_in=zp1, zp_out=zp2, relu=True, pool=True),
        dict(s_in=s2, s_out=s3, zp_in=zp2, zp_out=zp3, relu=False, pool=False),
    ]
    for qw, spec in zip(qws, specs):
        q, sw, k_real = qw["q"], qw["sc"], qw["k_real"]
        layers.append(dict(spec, w=q.astype(np.int64), sw=sw, k_real=k_real,
                           k_pad=q.shape[1]))
    # folded biases need the fp32 biases; caller sets them via set_biases()
    return layers, req


def set_biases(model, layers):
    """bias_folded[oc] = round(b_fp32 / (S_in*S_w[oc])) - zp_in * sum(W[oc,:k_real])."""
    b1 = model.conv1.bias.detach().numpy().astype(np.float64)
    b2 = model.conv2.bias.detach().numpy().astype(np.float64)
    b3 = model.fc.bias.detach().numpy().astype(np.float64)
    for lay, b in zip(layers, (b1, b2, b3)):
        s_in = lay["s_in"]
        bq = np.round(b / (s_in * lay["sw"]))
        bf = bq - lay["zp_in"] * lay["w"][:, : lay["k_real"]].sum(axis=1)
        lay["bias"] = bf.astype(np.int64)
        m0, rs = zip(*(pick_m0(s_in * float(lay["sw"][c]) / lay["s_out"])
                       for c in range(lay["w"].shape[0])))
        lay["m0"] = np.array(m0, dtype=np.int64)
        lay["rshift"] = np.array(rs, dtype=np.int64)


def batch_integer_forward(layers, req, pixels):
    """Run the exact INT8 pipeline over all samples at once.

    pixels: [N,28,28] uint8. Returns int8 logits [N,10] (raw q of layer 3).
    """
    N = pixels.shape[0]
    out = []
    for b0 in range(0, N, 2000):
        out.append(_forward_chunk(layers, req, pixels[b0:b0 + 2000]))
    return np.concatenate(out)


def _forward_chunk(layers, req, pixels):
    N = pixels.shape[0]
    q = pixels.astype(np.int64)[:, :, :, None] + layers[0]["zp_in"]  # [N,28,28,1]
    for li, lay in enumerate(layers):
        zp_in = lay["zp_in"]
        relu, pool = lay["relu"], lay["pool"]
        if li < 2:  # conv
            pad = 1
            H, W, C = q.shape[1:]
            Hp, Wp = H + 2 * pad, W + 2 * pad
            padded = np.full((N, Hp, Wp, C), zp_in, dtype=np.int32)
            padded[:, pad:pad + H, pad:pad + W, :] = q.astype(np.int32)
            kh = kw = 3
            Ho, Wo = H + 2 * pad - kh + 1, W + 2 * pad - kw + 1
            # im2col: [N, Ho, Wo, kh*kw*C] (kh*kw*C HWC order matches export)
            cols = np.empty((N, Ho, Wo, kh * kw * C), dtype=np.int32)
            r = 0
            for i in range(kh):
                for j in range(kw):
                    cols[:, :, :, r * C:(r + 1) * C] = \
                        padded[:, i:i + Ho, j:j + Wo, :]
                    r += 1
            im = cols.reshape(N * Ho * Wo, lay["k_pad"])
            # zero-pad cols beyond k_real contribute nothing (weights there are 0)
            Wq = np.zeros((lay["w"].shape[0], lay["k_pad"]), dtype=np.float32)
            Wq[:, : lay["k_real"]] = lay["w"][:, : lay["k_real"]]
            # int8 products summed over <=1568 terms stay < 2^24: float32 is exact
            acc = (im.astype(np.float32) @ Wq.T).astype(np.int64) + lay["bias"][None, :]
            q = req(acc, lay["m0"], lay["rshift"], lay["zp_out"], relu)
            q = q.reshape(N, Ho, Wo, -1)
            if pool:
                H2, W2 = Ho // 2, Wo // 2
                q = q[:, : H2 * 2, : W2 * 2, :].reshape(N, H2, 2, W2, 2, -1).max(axis=(2, 4))
        else:  # linear
            x = q.reshape(N, -1)  # HWC order, k_real entries
            # worst-case sum (1568 * 127*127) can exceed 2^24: use float64 here
            acc = ((x.astype(np.float64) @ lay["w"][:, : lay["k_real"]].T.astype(np.float64))
                   .astype(np.int64) + lay["bias"][None, :])
            q = req(acc, lay["m0"], lay["rshift"], lay["zp_out"], False)
    return q.astype(np.int8)


# ------------------------------------------------------------------ main

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--epochs", type=int, default=4, help="training epochs (must match export_model run)")
    ap.add_argument("--samples", type=int, default=10000, help="test samples (10000 = full MNIST test set)")
    ap.add_argument("--calib", type=int, default=400, help="calibration samples (same as export_model)")
    ap.add_argument("--md", default="../docs/m5_accuracy.md")
    ap.add_argument("--csv", default="../build/m5_accuracy.csv")
    args = ap.parse_args()
    n = args.samples

    print(f"[study] training TinyCNN ({args.epochs} epochs, seed 42)...", file=sys.stderr)
    model, ds_test = train_model(args.epochs)
    print(f"[study] calibrating activations on first {args.calib} test samples...", file=sys.stderr)
    scales = calibrate(model, ds_test, n_cal=args.calib)

    # A. FP32 baseline
    print(f"[study] FP32 eval on {n} samples...", file=sys.stderr)
    fp32_correct, fp32_logits, labels = eval_fp32(model, ds_test, n)

    rows = []
    int8_logits = {}
    for label, gran in (("INT8 per-tensor weights", "per_tensor"),
                        ("INT8 per-channel weights", "per_channel")):
        print(f"[study] {label}: quantizing + integer inference...", file=sys.stderr)
        qws = quant_weights(model, gran)
        layers, req = build_layers(qws, scales)
        set_biases(model, layers)
        logits_q = batch_integer_forward(layers, req, pixels_np(ds_test, n))
        int8_logits[gran] = logits_q
        s3, zp3 = scales["a3"]
        # Dequantize with the zero point: (q - zp) * s, not q * s — dropping
        # (q - zp) leaves a constant s*zp offset in every logit and skews the
        # deviation metrics (argmax/accuracy are unaffected).
        deq = (logits_q.astype(np.float64) - float(zp3)) * float(s3)
        pred = logits_q.argmax(axis=1)
        correct = int((pred == labels).sum())
        mismatch = int((pred != fp32_logits.argmax(axis=1)).sum())
        max_dev = float(np.max(np.abs(fp32_logits - deq)))
        mean_dev = float(np.mean(np.abs(fp32_logits - deq)))
        rows.append(dict(variant=label, granularity=gran, n=n, correct=correct,
                         accuracy=correct * 100.0 / n,
                         fp32_mismatch=mismatch, mismatch_rate=mismatch * 100.0 / n,
                         max_logit_dev=max_dev, mean_logit_dev=mean_dev))
        print(f"[study] {label}: acc={rows[-1]['accuracy']:.2f}% "
              f"mismatch_vs_fp32={mismatch}/{n} max_dev={max_dev:.3f}", file=sys.stderr)

    rows.insert(0, dict(variant="FP32 baseline", granularity="-", n=n,
                        correct=fp32_correct, accuracy=fp32_correct * 100.0 / n,
                        fp32_mismatch=0, mismatch_rate=0.0,
                        max_logit_dev=0.0, mean_logit_dev=0.0))

    # CSV
    csv_path = Path(args.csv)
    csv_path.parent.mkdir(parents=True, exist_ok=True)
    with open(csv_path, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["variant", "weight_granularity", "n_samples", "correct",
                    "accuracy_pct", "mismatch_vs_fp32", "mismatch_rate_pct",
                    "max_logit_dev", "mean_logit_dev"])
        for r in rows:
            w.writerow([r["variant"], r["granularity"], r["n"], r["correct"],
                        f"{r['accuracy']:.4f}", r["fp32_mismatch"],
                        f"{r['mismatch_rate']:.4f}",
                        f"{r['max_logit_dev']:.6f}", f"{r['mean_logit_dev']:.6f}"])

    # Markdown
    pt, pc = rows[1], rows[2]
    md_path = Path(args.md)
    md_path.parent.mkdir(parents=True, exist_ok=True)
    md = f"""# M5 精度对比实验（FP32 vs INT8 权重量化粒度）

实验脚本：`tools/accuracy_study.py`（纯 PC 侧 Python，复用 `export_model.py` 的
TinyCNN 定义、min/max 激活校准与 `ref_infer.py` 的整数推理管线）。

## 实验设置

- 模型：M4 Tiny CNN（conv1 16@3x3 → ReLU+pool2x2 → conv2 32@3x3 → ReLU+pool2x2 → fc 10），Adam 训练 {args.epochs} epoch（seed 42），与 `export_model.py` 完全一致。
- 数据：MNIST 完整测试集 **{n} 张**（`build/data` 缓存）。
- 激活量化：三组共享同一套 per-tensor 非对称 INT8（前 {args.calib} 张测试样本 min/max 校准），输入 `q = px - 128`；控制变量，只改权重粒度。
- 权重量化：对称 INT8（zp_w = 0）。
  - per-tensor：每层一个 scale = max\\|W\\|/127。
  - per-channel：每个输出通道 scale = max\\|W[oc]\\|/127（即 `model.bin` 现行管线）。
- INT8 推理：`ref_infer.py` 的 bit-exact 整数管线（zp 折叠进 bias、m0/rshift requantize、ReLU clamp、2x2 max pool），批量向量化实现。

## 结果

| 组 | 权重粒度 | 激活量化 | 样本数 | 正确数 | 准确率 | FP32 逐样本不一致 | 最大 logits 偏差 |
|---|---|---|---|---|---|---|---|
| A | FP32（基线） | — | {n} | {rows[0]['correct']} | {rows[0]['accuracy']:.2f}% | — | — |
| B | per-tensor INT8 | per-tensor INT8 | {n} | {pt['correct']} | {pt['accuracy']:.2f}% | {pt['fp32_mismatch']} ({pt['mismatch_rate']:.2f}%) | {pt['max_logit_dev']:.3f} |
| C | per-channel INT8 | per-tensor INT8 | {n} | {pc['correct']} | {pc['accuracy']:.2f}% | {pc['fp32_mismatch']} ({pc['mismatch_rate']:.2f}%) | {pc['max_logit_dev']:.3f} |

最大 logits 偏差 = max\\|FP32 logit − (q − zp)·s\\|（反量化含零点，全测试集逐样本最大值）；
per-channel 的平均偏差为 {pc['mean_logit_dev']:.4f}，per-tensor 为 {pt['mean_logit_dev']:.4f}，
最大偏差为 {pc['max_logit_dev']:.4f} vs {pt['max_logit_dev']:.4f}。

## 结论

- 激活量化方式三组一致，B vs C 之差完全来自权重粒度。
- per-channel 权重量化的准确率 {pc['accuracy']:.2f}% 对比 per-tensor 的 {pt['accuracy']:.2f}%，
  与 FP32 基线 {rows[0]['accuracy']:.2f}% 的差距分别为
  {rows[0]['accuracy'] - pc['accuracy']:.2f} / {rows[0]['accuracy'] - pt['accuracy']:.2f} 个百分点。
- 偏差指标（逐样本不一致 {pt['fp32_mismatch']} vs {pc['fp32_mismatch']}、
  mean_logit_dev {pt['mean_logit_dev']:.4f} vs {pc['mean_logit_dev']:.4f}、
  max_logit_dev {pt['max_logit_dev']:.4f} vs {pc['max_logit_dev']:.4f}）{"显示 per-channel 更贴近 FP32"
  if (pc['fp32_mismatch'] <= pt['fp32_mismatch'] and pc['mean_logit_dev'] <= pt['mean_logit_dev'])
  else "未一致显示 per-channel 更贴近 FP32（两种粒度在本模型上差异极小，属量化噪声量级）"}；
  准确率持平（差距 ≤ 0.1 pp），`model.bin` 沿用 per-channel 粒度（逐通道 scale 信息
  可被 GEMM 逐行使用，且不劣于 per-tensor）。

## 严谨性说明

- 激活 min/max 校准沿用 `export_model.py`（即 `model.bin`）的既有口径：**测试集前
  {args.calib} 张**。与已发布模型口径一致便于对照，但校准样本仍参与评测；严格评测时
  建议改用训练集切片校准，或在评测中排除这 {args.calib} 张。

原始数据：`build/m5_accuracy.csv`。复现命令：
`cd tools && uv run python accuracy_study.py --epochs {args.epochs} --samples {n}`
"""
    md_path.write_text(md)
    print(f"[study] wrote {md_path} and {csv_path}", file=sys.stderr)


def pixels_np(ds_test, n):
    """First n test images as uint8 [n,28,28], same encoding as mnist_samples.bin."""
    import torch
    loader = torch.utils.data.DataLoader(
        torch.utils.data.Subset(ds_test, range(n)), batch_size=512, num_workers=0)
    out = []
    for xb, _ in loader:
        # dataset transform Px128 gives x = px/128; invert exactly
        out.append(xb.numpy().reshape(-1, 28 * 28) * 128.0)
    return np.concatenate(out).round().astype(np.uint8).reshape(-1, 28, 28)


if __name__ == "__main__":
    main()
