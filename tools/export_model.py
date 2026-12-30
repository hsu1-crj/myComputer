#!/usr/bin/env python3
"""export_model.py - Train, quantize and export the MNIST Tiny CNN (M4).

Produces:
  build/model.bin          - INT8 Tiny CNN per common/model_bin.h
  build/mnist_samples.bin  - 100 MNIST test samples + labels per common/model_bin.h

Quantization scheme (matches guest infer.elf bit-for-bit):
  - Input : q = px - 128 (S_in = 1/128.0, zp_in = -128); training uses x = px/128.0.
  - Weights: per-channel symmetric int8 (zp_w = 0), scale = max|w|/127.
  - Activations: per-tensor asymmetric int8 [-128,127], min/max calibration,
    post-ReLU buffers for conv layers, raw logits for the linear layer.
  - Offline zero-point folding: bias_folded[oc] = bias_q[oc] - zp_in*sum(W[oc,:k_real]).
  - Requantize per output channel:
      S = S_in * S_w[oc] / S_out
      m0 = round(S * 2^(31 + rshift)) chosen in [2^30, 2^31-1], rshift in 0..30
      prod     = acc * m0                                  (int64)
      ab_x2_hi = (prod + (1<<30)) >> 31                    (arithmetic shift)
      scaled   = round_div_pot(ab_x2_hi, rshift)
      round_div_pot(x, 0) = x
      round_div_pot(x, r) = (x + (1 << (r-1)) - (1 if x < 0 else 0)) >> r   (arithmetic)
      out = clamp(scaled + zp_out, qmin, 127),
      qmin = zp_out if ReLU fused and zp_out > -128 else -128
  - Softmax LUT: lut[d] = round(65535 * exp(-d * S_out)), d in 0..255.
"""

import argparse
import struct
import sys
from pathlib import Path

import numpy as np

MODEL_MAGIC = 0x314E4E43  # "CNN1"
SAMPLES_MAGIC = 0x54534E4D  # "MNST"
VERSION = 1

LAYER_CONV2D = 1
LAYER_LINEAR = 2
FLAG_RELU = 1
FLAG_POOL2X2 = 2

QMIN, QMAX = -128, 127


def round_div_pot(x, r):
    """Bit-exact rounding right shift matching common/model_bin.h."""
    if r == 0:
        return x
    return (x + (1 << (r - 1)) - (1 if x < 0 else 0)) >> r


def train_model(epochs):
    import torch
    import torch.nn as nn
    import torch.nn.functional as F
    from torchvision import datasets, transforms

    torch.manual_seed(42)
    np.random.seed(42)

    class TinyCNN(nn.Module):
        def __init__(self):
            super().__init__()
            self.conv1 = nn.Conv2d(1, 16, 3, padding=1)
            self.conv2 = nn.Conv2d(16, 32, 3, padding=1)
            self.fc = nn.Linear(32 * 7 * 7, 10)

        def forward(self, x):
            x = F.max_pool2d(F.relu(self.conv1(x)), 2)
            x = F.max_pool2d(F.relu(self.conv2(x)), 2)
            return self.fc(x.flatten(1))

    root = str(Path(__file__).resolve().parent.parent / "build" / "data")
    transform = transforms.ToTensor()  # gives x in [0,1] = px/255

    class Px128:
        """x = px / 128.0 so quantization q = round(x*128) - 128 = px - 128 is exact."""

        def __call__(self, img):
            t = transform(img)
            return t * (255.0 / 128.0)

    ds_train = datasets.MNIST(root, train=True, download=True, transform=transforms.Compose([Px128()]))
    ds_test = datasets.MNIST(root, train=False, download=True, transform=transforms.Compose([Px128()]))
    tl = torch.utils.data.DataLoader(ds_train, batch_size=128, shuffle=True, num_workers=0)
    te = torch.utils.data.DataLoader(ds_test, batch_size=512, num_workers=0)

    model = TinyCNN()
    opt = torch.optim.Adam(model.parameters(), lr=1e-3)
    model.train()
    for ep in range(epochs):
        tot = corr = 0
        for xb, yb in tl:
            opt.zero_grad()
            out = model(xb)
            loss = F.cross_entropy(out, yb)
            loss.backward()
            opt.step()
            corr += (out.argmax(1) == yb).sum().item()
            tot += yb.numel()
        print(f"epoch {ep + 1}/{epochs}: train acc {corr / tot:.4f}", file=sys.stderr)

    model.eval()
    corr = tot = 0
    with torch.no_grad():
        for xb, yb in te:
            corr += (model(xb).argmax(1) == yb).sum().item()
            tot += yb.numel()
    print(f"float test accuracy: {corr / tot * 100:.2f}%", file=sys.stderr)
    return model, ds_test


def calibrate(model, ds_test, n_cal=400):
    """Collect min/max of each post-activation buffer over calibration samples."""
    import torch

    scales = {}
    mins = {k: np.inf for k in ("a1", "a2", "a3")}
    maxs = {k: -np.inf for k in ("a1", "a2", "a3")}
    loader = torch.utils.data.DataLoader(
        torch.utils.data.Subset(ds_test, range(n_cal)), batch_size=128, num_workers=0
    )
    with torch.no_grad():
        for xb, _ in loader:
            import torch.nn.functional as F
            h1 = F.max_pool2d(F.relu(model.conv1(xb)), 2)
            h2 = F.max_pool2d(F.relu(model.conv2(h1)), 2)
            h3 = model.fc(h2.flatten(1))
            for name, h in (("a1", h1), ("a2", h2), ("a3", h3)):
                mins[name] = min(mins[name], h.min().item())
                maxs[name] = max(maxs[name], h.max().item())
    for name in ("a1", "a2", "a3"):
        lo = min(0.0, mins[name]) if name != "a3" else mins[name]
        hi = maxs[name]
        scale = max((hi - lo) / 255.0, 1e-12)
        zp = int(np.round(-128.0 - lo / scale))
        zp = max(QMIN, min(QMAX, zp))
        scales[name] = (scale, zp)
        print(f"calib {name}: min={lo:.4f} max={hi:.4f} S={scale:.6f} zp={zp}", file=sys.stderr)
    return scales


def quant_weight(wt):
    """Per-channel symmetric int8. wt: numpy [OC, K] -> (q [OC,K], scales [OC])."""
    mx = np.max(np.abs(wt), axis=1)
    sc = np.maximum(mx / 127.0, 1e-12)
    q = np.clip(np.round(wt / sc[:, None]), QMIN, QMAX).astype(np.int32)
    return q, sc


def pick_m0(s):
    """Choose (m0, rshift) with m0 in [2^30, 2^31-1], m0 ~= s * 2^(31+rshift)."""
    for rshift in range(0, 31):
        m0 = int(np.round(s * float(1 << (31 + rshift))))
        if m0 < (1 << 30):
            continue
        if m0 > ((1 << 31) - 1):
            break
        return m0, rshift
    raise ValueError(f"cannot represent scale {s}")


def export(model, scales, ds_test, out_dir, n_samples=100):
    import torch
    import torch.nn.functional as F

    out_dir.mkdir(parents=True, exist_ok=True)

    w1 = model.conv1.weight.detach().numpy()  # [16,1,3,3]
    b1 = model.conv1.bias.detach().numpy()
    w2 = model.conv2.weight.detach().numpy()  # [32,16,3,3]
    b2 = model.conv2.bias.detach().numpy()
    w3 = model.fc.weight.detach().numpy()  # [10,1568] CHW-flattened input
    b3 = model.fc.bias.detach().numpy()

    # HWC flatten for convs: [oc, kh, kw, ic]
    w1h = w1.transpose(0, 2, 3, 1).reshape(16, -1)
    w2h = w2.transpose(0, 2, 3, 1).reshape(32, -1)
    # HWC flatten for linear: torch CHW index (c*7+h)*7+w -> HWC (h*7+w)*32+c
    oc, k = w3.shape
    idx = np.arange(k)
    c = idx // 49
    hw = idx % 49
    hwc_idx = hw * 32 + c  # HWC position of CHW position idx
    w3h = np.zeros((oc, k), dtype=np.float32)
    for j in range(k):
        w3h[:, hwc_idx[j]] = w3[:, j]

    s_in0 = 1.0 / 128.0
    zp_in0 = -128
    (s1, zp1), (s2, zp2), (s3, zp3) = scales["a1"], scales["a2"], scales["a3"]

    qw1, sw1 = quant_weight(w1h)
    qw2, sw2 = quant_weight(w2h)
    qw3, sw3 = quant_weight(w3h)

    layers = []

    def make_layer(ltype, flags, in_h, in_w, in_c, out_c, kh, kw, pad, k_real, k_pad,
                   zp_in, zp_out, qw, sw, bf, s_out):
        return dict(type=ltype, flags=flags, in_h=in_h, in_w=in_w, in_c=in_c, out_c=out_c,
                    kh=kh, kw=kw, pad=pad, k_real=k_real, k_pad=k_pad, zp_in=zp_in,
                    zp_out=zp_out, w=qw.astype(np.int8), bias=bf, m0=[], rshift=[],
                    s_out=s_out, sw=sw)

    # Layer 1: Conv1
    biasq1 = np.round(b1 / (s_in0 * sw1)).astype(np.int64)
    bf1 = biasq1 - zp_in0 * qw1[:, :9].sum(axis=1)
    m0_1, rs_1 = zip(*(pick_m0(s_in0 * sw1[c] / s1) for c in range(16)))
    layers.append(make_layer(LAYER_CONV2D, FLAG_RELU | FLAG_POOL2X2, 28, 28, 1, 16,
                             3, 3, 1, 9, 12, zp_in0, zp1, qw1, sw1, bf1, s1))
    # Layer 2: Conv2
    biasq2 = np.round(b2 / (s1 * sw2)).astype(np.int64)
    bf2 = biasq2 - zp1 * qw2[:, :144].sum(axis=1)
    m0_2, rs_2 = zip(*(pick_m0(s1 * sw2[c] / s2) for c in range(32)))
    layers.append(make_layer(LAYER_CONV2D, FLAG_RELU | FLAG_POOL2X2, 14, 14, 16, 32,
                             3, 3, 1, 144, 144, zp1, zp2, qw2, sw2, bf2, s2))
    # Layer 3: Linear
    biasq3 = np.round(b3 / (s2 * sw3)).astype(np.int64)
    bf3 = biasq3 - zp2 * qw3.sum(axis=1)
    m0_3, rs_3 = zip(*(pick_m0(s2 * sw3[c] / s3) for c in range(10)))
    layers.append(make_layer(LAYER_LINEAR, 0, 1, 1, 1568, 10, 1, 1, 0, 1568, 1568,
                             zp2, zp3, qw3, sw3, bf3, s3))

    # fix up m0/rshift arrays
    for lay, (m0s, rss) in zip(layers, ((m0_1, rs_1), (m0_2, rs_2), (m0_3, rs_3))):
        lay["m0"] = np.array(m0s, dtype=np.int32)
        lay["rshift"] = np.array(rss, dtype=np.int32)

    # Zero-pad weight rows to k_pad (cols [k_real, k_pad) = 0)
    for lay in layers:
        if lay["w"].shape[1] < lay["k_pad"]:
            lay["w"] = np.pad(lay["w"], ((0, 0), (0, lay["k_pad"] - lay["w"].shape[1])),
                              constant_values=0)
    for lay in layers:
        assert lay["w"].shape == (lay["out_c"], lay["k_pad"])

    # Softmax LUT
    lut = np.array([round(65535.0 * np.exp(-d * s3)) for d in range(256)], dtype=np.uint16)
    lut[0] = 65535

    # ---- serialize model.bin ----
    num_layers = 3
    header_size = 40
    descs_size = 68 * num_layers
    lut_size = 512
    offset = header_size + descs_size
    layers_off = header_size
    softmax_lut_off = offset
    offset += lut_size

    blobs = bytearray()
    for lay in layers:
        for key in ("w", "bias", "m0", "rshift"):
            if key == "w":
                arr = lay[key].astype(np.int8)
            else:
                arr = lay[key].astype("<i4")  # int32 on the wire, always
            pad = (-arr.nbytes) % 4
            lay[key + "_off"] = offset
            blobs += arr.tobytes()
            blobs += b"\x00" * pad
            offset += arr.nbytes + pad
    total_size = offset

    hdr = struct.pack("<IIIIIIiIII",
                      MODEL_MAGIC, VERSION, num_layers, 28, 28, 1,
                      zp_in0, 10, total_size, softmax_lut_off)
    assert len(hdr) == 40
    desc_bytes = bytearray()
    for lay in layers:
        d = struct.pack("<IIIIIIIIIIIiiIIII",
                        lay["type"], lay["flags"], lay["in_h"], lay["in_w"], lay["in_c"],
                        lay["out_c"], lay["kh"], lay["kw"], lay["pad"], lay["k_real"],
                        lay["k_pad"], lay["zp_in"], lay["zp_out"], lay["w_off"],
                        lay["bias_off"], lay["m0_off"], lay["rshift_off"])
        assert len(d) == 68
        desc_bytes += d
    model_bin = hdr + bytes(desc_bytes) + lut.tobytes() + bytes(blobs)
    assert len(model_bin) == total_size
    (out_dir / "model.bin").write_bytes(model_bin)
    print(f"wrote {out_dir / 'model.bin'}: {total_size} bytes", file=sys.stderr)

    # ---- serialize mnist_samples.bin ----
    from torchvision import datasets, transforms
    ds = datasets.MNIST(str(out_dir / "data"), train=False, download=True,
                        transform=transforms.ToTensor())
    pick = list(range(n_samples))
    pixels = bytearray()
    labels = bytearray()
    for i in pick:
        img, lab = ds[i]
        px = (img.numpy().reshape(28 * 28) * 255.0).round().astype(np.uint8)
        pixels += px.tobytes()
        labels.append(int(lab))
    while len(labels) % 4:
        labels.append(0)
    labels_off = 28
    pixels_off = labels_off + len(labels)
    sh = struct.pack("<IIIIIII", SAMPLES_MAGIC, VERSION, n_samples, 28, 28,
                     labels_off, pixels_off)
    assert len(sh) == 28
    (out_dir / "mnist_samples.bin").write_bytes(sh + bytes(labels) + bytes(pixels))
    print(f"wrote {out_dir / 'mnist_samples.bin'}: {pixels_off + len(pixels)} bytes",
          file=sys.stderr)
    return layers, lut, s3, ds


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--epochs", type=int, default=4)
    ap.add_argument("--out-dir", "--out", dest="out", default="../build")
    args = ap.parse_args()
    model, ds_test = train_model(args.epochs)
    scales = calibrate(model, ds_test)
    export(model, scales, ds_test, Path(args.out))


if __name__ == "__main__":
    main()
