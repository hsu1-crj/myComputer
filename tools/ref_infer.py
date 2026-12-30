#!/usr/bin/env python3
"""ref_infer.py - Pure integer reference inference for the M4 INT8 Tiny CNN.

Reads build/model.bin and build/mnist_samples.bin (common/model_bin.h) and runs
bit-exact integer inference: im2col with zp_in padding, int8 GEMM, the exact
requantize rule from export_model.py, 2x2 max pool, LUT softmax, argmax.

Prints FNV-1a 32-bit hashes over each layer's int8 output buffer so guest
infer.elf can match them bit-for-bit.

CLI stdout contract (parsed by scripts/regress/run_m4.sh):
  [ref] sample <i>: label=<L> pred=<P> hashes=<h0>,<h1>,<h2>
  [ref] batch: correct=<ok>/<total> accuracy=<NN.NN>%
"""

import argparse
import struct
import sys
from pathlib import Path

import numpy as np

MODEL_MAGIC = 0x314E4E43
SAMPLES_MAGIC = 0x54534E4D

FNV_OFFSET = 2166136261
FNV_PRIME = 16777619


def fnv1a(buf):
    h = FNV_OFFSET
    mask = 0xFFFFFFFF
    for b in buf:
        h = ((h ^ b) * FNV_PRIME) & mask
    return h


def round_div_pot(x, r):
    """Bit-exact rounding right shift matching common/model_bin.h / export_model.py."""
    if r == 0:
        return x
    return (x + (1 << (r - 1)) - np.where(x < 0, 1, 0)) >> r


def load_model(path):
    data = Path(path).read_bytes()
    magic, ver, nl, ih, iw, ic, izp, ncls, total, lut_off = struct.unpack_from("<IIIIIIiIII", data, 0)
    assert magic == MODEL_MAGIC, hex(magic)
    assert total == len(data)
    lut = np.frombuffer(data, dtype="<u2", count=256, offset=lut_off)
    layers = []
    for i in range(nl):
        off = 40 + 68 * i
        (ltype, flags, in_h, in_w, in_c, out_c, kh, kw, pad, k_real, k_pad,
         zp_in, zp_out, w_off, b_off, m0_off, rs_off) = struct.unpack_from("<IIIIIIIIIIIiiIIII", data, off)
        layers.append(dict(
            type=ltype, flags=flags, in_h=in_h, in_w=in_w, in_c=in_c, out_c=out_c,
            kh=kh, kw=kw, pad=pad, k_real=k_real, k_pad=k_pad, zp_in=zp_in,
            zp_out=zp_out,
            w=np.frombuffer(data, dtype=np.int8, count=out_c * k_pad, offset=w_off).reshape(out_c, k_pad),
            bias=np.frombuffer(data, dtype="<i4", count=out_c, offset=b_off).astype(np.int64),
            m0=np.frombuffer(data, dtype="<i4", count=out_c, offset=m0_off).astype(np.int64),
            rshift=np.frombuffer(data, dtype="<i4", count=out_c, offset=rs_off).astype(np.int64),
        ))
    return dict(in_zp=izp, ncls=ncls, layers=layers, lut=lut)


def load_samples(path):
    data = Path(path).read_bytes()
    magic, ver, count, h, w, labels_off, pixels_off = struct.unpack_from("<IIIIIII", data, 0)
    assert magic == SAMPLES_MAGIC, hex(magic)
    labels = np.frombuffer(data, dtype=np.uint8, count=count, offset=labels_off)
    pixels = np.frombuffer(data, dtype=np.uint8, count=count * h * w, offset=pixels_off)
    return labels, pixels.reshape(count, h, w)


def gemm_i8(A, B, k_real):
    """A: [M, k_pad] int32 view, B: [N, k_pad] int64 -> acc [M, N] int64 over k_real cols."""
    k_pad = A.shape[1]
    acc = A @ B.T
    if k_real < k_pad:
        acc = acc - A[:, k_real:] @ B[:, k_real:].T  # zero-pad cols must not contribute
    return acc


def requantize(acc, layer):
    m0 = layer["m0"]
    rs = layer["rshift"]
    prod = acc * m0[None, :]
    ab_x2_hi = (prod + (1 << 30)) >> 31
    scaled = np.empty_like(ab_x2_hi)
    for j in range(ab_x2_hi.shape[1]):
        scaled[:, j] = round_div_pot(ab_x2_hi[:, j], int(rs[j]))
    scaled = scaled.astype(np.int64)
    zp = layer["zp_out"]
    fused_relu = bool(layer["flags"] & 1)
    qmin = zp if (fused_relu and zp > -128) else -128
    q = np.clip(scaled + zp, qmin, 127)
    return q.astype(np.int32)


def maxpool2d_i8(x, H, W, C):
    """x: [H, W, C] int32 -> [H//2, W//2, C]."""
    H2, W2 = H // 2, W // 2
    x = x[: H2 * 2, : W2 * 2, :]
    return x.reshape(H2, 2, W2, 2, C).max(axis=(1, 3))


def conv_layer(input_q, layer):
    """input_q: [H, W, C] int32 (values q). Returns [Ho, Wo, OC] int32."""
    H, W, C = input_q.shape
    zp = layer["zp_in"]
    pad = layer["pad"]
    kh = layer["kh"]
    kw = layer["kw"]
    Hp, Wp = H + 2 * pad, W + 2 * pad
    padded = np.full((Hp, Wp, C), zp, dtype=np.int32)
    padded[pad:pad + H, pad:pad + W, :] = input_q
    Ho, Wo = H + 2 * pad - kh + 1, W + 2 * pad - kw + 1
    OC = layer["out_c"]
    k_real = layer["k_real"]
    k_pad = layer["k_pad"]
    Wq = layer["w"].astype(np.int64)  # [OC, k_pad], kh*kw*ic order
    rows = Hp - kh + 1
    cols = Wp - kw + 1
    M = rows * cols
    im = np.zeros((M, k_pad), dtype=np.int32)
    r = 0
    for i in range(rows):
        for j in range(cols):
            patch = padded[i:i + kh, j:j + kw, :]  # [kh,kw,C] HWC order
            # Raw q values: the folded bias already carries -zp_in*sum(W), so
            # zp-padded borders and (q - zp_in) semantics cancel out exactly.
            im[r, :k_real] = patch.reshape(-1)
            r += 1
    acc = gemm_i8(im, Wq, k_real) + layer["bias"][None, :]
    q = requantize(acc, layer)
    return q.reshape(rows, cols, OC)


def linear_layer(input_q, layer):
    x = input_q.reshape(-1).astype(np.int32)  # HWC order, k_real entries
    k_real = layer["k_real"]
    Wq = layer["w"].astype(np.int64)
    acc = x[None, :] @ Wq.T + layer["bias"][None, :]
    q = requantize(acc, layer)
    return q.reshape(1, 1, -1)


def run_sample(model, px):
    zp0 = model["in_zp"]
    q = px.astype(np.int32)[:, :, None] + zp0  # q = px - 128, [H, W, 1]
    hashes = []
    for idx, layer in enumerate(model["layers"]):
        if layer["type"] == 1:
            q = conv_layer(q, layer)
            if layer["flags"] & 2:
                H, W, C = q.shape
                q = maxpool2d_i8(q, H, W, C)
        else:
            q = linear_layer(q, layer)
        hashes.append(fnv1a(q.astype(np.int8).tobytes()))
    logits = q.reshape(-1)
    pred = int(np.argmax(logits))
    return pred, logits, hashes


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", default="../build/model.bin")
    ap.add_argument("--samples", default="../build/mnist_samples.bin")
    ap.add_argument("--count", type=int, default=0, help="0 = all samples")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()

    model = load_model(args.model)
    labels, pixels = load_samples(args.samples)
    n = len(labels) if args.count <= 0 else min(args.count, len(labels))

    correct = 0
    lut = model["lut"]
    for i in range(n):
        pred, logits, hashes = run_sample(model, pixels[i])
        lab = int(labels[i])
        ok = pred == lab
        correct += ok
        print(f"[ref] sample {i + 1}: label={lab} pred={pred} "
              f"hashes={hashes[0]:08x},{hashes[1]:08x},{hashes[2]:08x}")
        if args.verbose:
            d = int(np.max(logits)) - logits
            dd = np.clip(d, 0, 255).astype(np.int64)
            probs = lut[dd].astype(np.int64)
            s = probs.sum()
            pm = ["%d:%.1f%%" % (c, probs[c] * 100.0 / s) for c in range(len(logits))]
            print(f"      softmax(permille-LUT): {' '.join(pm)}", file=sys.stderr)

    acc = correct * 100.0 / n
    print(f"[ref] batch: correct={correct}/{n} accuracy={acc:.2f}%")


if __name__ == "__main__":
    main()
