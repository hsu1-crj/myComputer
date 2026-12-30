#!/usr/bin/env python3
"""pack_slides.py - Build slides.pack for the MyComputer slide player (M4).

Converts a PDF (via pymupdf/fitz) or a list of PNG/JPG images into 960x540 RGBA
slides, encodes each to standard QOI, and packs them into the binary format of
common/slides_pack.h:

  [0 ..19]    header: magic "SLDP" (LE u32), version, slide_count, width, height
  [20 ..]     entries: u32 LE offset, u32 LE size (one per slide)
  payloads    QOI bytes, each 4-byte aligned

Also supports --demo to generate 4 crisp presentation slides with Pillow so the
project demos out of the box.
"""

import argparse
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

WIDTH = 960
HEIGHT = 540
MAGIC = 0x50444C53  # "SLDP"
VERSION = 1


def qoi_encode(pixels):
    """Encode a 960x540 RGBA buffer (bytes-like, row-major) to standard QOI."""
    import numpy as np

    arr = np.asarray(pixels, dtype=np.uint8)
    assert arr.shape == (HEIGHT, WIDTH, 4), arr.shape
    px = arr.reshape(-1, 4)
    n = px.shape[0]

    out = bytearray()
    out += b"qoif"
    out += struct.pack(">II", WIDTH, HEIGHT)
    out += bytes((4, 0))  # channels=4, colorspace=0 (sRGB)

    index = [None] * 64
    pr, pg, pb, pa = 0, 0, 0, 255
    run = 0
    i = 0
    r = px[:, 0]
    g = px[:, 1]
    b = px[:, 2]
    a = px[:, 3]
    while i < n:
        cr = int(r[i]); cg = int(g[i]); cb = int(b[i]); ca = int(a[i])
        i += 1
        if cr == pr and cg == pg and cb == pb and ca == pa:
            run += 1
            if run == 62 or i == n:
                out.append(0xC0 | (run - 1))
                run = 0
            continue
        if run:
            out.append(0xC0 | (run - 1))
            run = 0
        idx = (cr * 3 + cg * 5 + cb * 7 + ca * 11) % 64
        if index[idx] == (cr, cg, cb, ca):
            out.append(0x00 | idx)
        elif ca == pa:
            dr = cr - pr; dg = cg - pg; db = cb - pb
            if -2 <= dr <= 1 and -2 <= dg <= 1 and -2 <= db <= 1:
                out.append(0x40 | ((dr + 2) << 4) | ((dg + 2) << 2) | (db + 2))
            elif -32 <= dg <= 31 and -8 <= dr - dg <= 7 and -8 <= db - dg <= 7:
                out.append(0x80 | (dg + 32))
                out.append(((dr - dg + 8) << 4) | (db - dg + 8))
            else:
                out.append(0xFE)
                out += bytes((cr, cg, cb))
        else:
            out.append(0xFF)
            out += bytes((cr, cg, cb, ca))
        index[idx] = (cr, cg, cb, ca)
        pr, pg, pb, pa = cr, cg, cb, ca
    out += b"\x00" * 7 + b"\x01"
    return bytes(out)


BG = (16, 18, 28, 255)
FG = (232, 236, 244, 255)
ACCENT = (86, 156, 214, 255)
ACCENT2 = (78, 201, 176, 255)
DIM = (160, 168, 184, 255)

_FONT_PATHS = [
    "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
]


def _font(size):
    import glob
    cands = _FONT_PATHS + glob.glob("/usr/share/fonts/**/DejaVuSans-Bold.ttf", recursive=True)
    for p in cands:
        try:
            return ImageFont.truetype(p, size)
        except OSError:
            continue
    return ImageFont.load_default(size)


def _canvas():
    img = Image.new("RGBA", (WIDTH, HEIGHT), BG)
    d = ImageDraw.Draw(img)
    d.rectangle([0, 0, 959, 4], fill=ACCENT)
    d.rectangle([0, 536, 959, 539], fill=(40, 44, 60, 255))
    return img, d


def _footer(d, text):
    d.text((24, 508), text, fill=DIM, font=_font(16))


def _title_slide():
    img, d = _canvas()
    d.text((80, 150), "MyComputer", fill=FG, font=_font(72))
    d.text((84, 250), "A tiny RISC-V RV32IM computer, built from scratch", fill=DIM, font=_font(26))
    d.rectangle([84, 310, 500, 314], fill=ACCENT2)
    d.text((84, 340), "ISA emulator - Microkernel OS - QOI slides - INT8 Tiny CNN", fill=ACCENT, font=_font(22))
    d.text((84, 400), "Milestone M4: Slides + Neural Net", fill=ACCENT2, font=_font(24))
    _footer(d, "MyComputer / Milestone M4")
    return img


def _arch_slide():
    img, d = _canvas()
    d.text((80, 40), "Architecture", fill=FG, font=_font(48))
    rows = [
        ("apps", "slides player / MNIST infer (guest ELF, rv32im)"),
        ("libc + gfx", "freestanding syscalls, framebuffer drawing"),
        ("kernel", "syscalls, traps, ROM FS, UART console"),
        ("emulator", "RV32IM interpreter, SDL2 / no-SDL backends"),
    ]
    y = 140
    f = _font(26)
    for name, desc in rows:
        d.rounded_rectangle([80, y, 280, y + 52], 8, fill=(36, 40, 56, 255), outline=ACCENT)
        d.text((100, y + 12), name, fill=ACCENT2, font=f)
        d.text((300, y + 12), desc, fill=FG, font=_font(22))
        y += 84
    _footer(d, "Layered from hardware up: emulator -> kernel -> libc -> apps")
    return img


def _cnn_slide():
    img, d = _canvas()
    d.text((80, 40), "Tiny CNN (INT8)", fill=FG, font=_font(48))
    lines = [
        "Input   28x28x1  int8  (px - 128, zp_in = -128)",
        "Conv1   1->16  3x3 pad=1 + ReLU + MaxPool2x2 -> 14x14x16",
        "Conv2   16->32 3x3 pad=1 + ReLU + MaxPool2x2 -> 7x7x32",
        "Linear  1568->10 -> int8 logits",
        "Softmax via 256-entry uint16 exp LUT",
        "",
        "Bit-exact requantize: acc*m0 >> 31, round-to-nearest shift",
        "Model size: ~25 KB  -  runs fully on emulated RV32IM",
    ]
    y = 130
    for ln in lines:
        color = ACCENT2 if ln.startswith(("Conv", "Linear")) else FG
        d.text((90, y), ln, fill=color, font=_font(23))
        y += 46
    _footer(d, "Trained and quantized by tools/export_model.py")
    return img


def _demo_slide():
    img, d = _canvas()
    d.text((80, 40), "Live Demo", fill=FG, font=_font(48))
    d.text((90, 140), "1.  Boot kernel.elf on the RV32IM emulator", fill=FG, font=_font(28))
    d.text((90, 200), "2.  Flip through slides.pack (QOI, 960x540)", fill=FG, font=_font(28))
    d.text((90, 260), "3.  Run infer.elf: digit recognition, in-guest", fill=FG, font=_font(28))
    d.text((90, 320), "4.  Match FNV-1a layer hashes against ref_infer.py", fill=ACCENT2, font=_font(28))
    d.text((90, 400), "One machine, no OS underneath, everything ours.", fill=DIM, font=_font(24))
    _footer(d, "MyComputer / Milestone M4")
    return img


def build_demo_slides():
    slides = [_title_slide(), _arch_slide(), _cnn_slide(), _demo_slide()]
    for s in slides:
        assert s.size == (WIDTH, HEIGHT)
    return slides


def main():
    ap = argparse.ArgumentParser(description="Pack slides into slides.pack")
    ap.add_argument("inputs", nargs="*", help="PDF or PNG/JPG image files")
    ap.add_argument("--demo", action="store_true", help="Generate 4 built-in demo slides")
    ap.add_argument("-o", "--output", required=True, help="Output .pack path")
    args = ap.parse_args()

    if args.demo:
        images = build_demo_slides()
    else:
        if not args.inputs:
            ap.error("provide input files or --demo")
        images = load_inputs(args.inputs)

    out = Path(args.output)
    out.parent.mkdir(parents=True, exist_ok=True)

    payloads = [qoi_encode(img) for img in images]
    count = len(payloads)

    header = struct.pack("<IIIII", MAGIC, VERSION, count, WIDTH, HEIGHT)
    entries = bytearray()
    offset = 20 + 8 * count
    blobs = bytearray()
    for p in payloads:
        entries += struct.pack("<II", offset, len(p))
        blobs += p
        pad = (-len(p)) % 4
        blobs += b"\x00" * pad
        offset += len(p) + pad

    out.write_bytes(header + bytes(entries) + bytes(blobs))
    print(f"wrote {out}: {count} slides, {offset} bytes")


def load_inputs(paths):
    images = []
    for p in paths:
        pp = Path(p)
        if pp.suffix.lower() == ".pdf":
            import fitz
            doc = fitz.open(p)
            for page in doc:
                zoom = 2.0
                m = fitz.Matrix(zoom, zoom)
                pix = page.get_pixmap(matrix=m, alpha=False)
                img = Image.frombytes("RGB", (pix.width, pix.height), pix.samples)
                images.append(resize_to_slide(img))
            doc.close()
        else:
            img = Image.open(p).convert("RGBA")
            images.append(resize_to_slide(img))
    return images


def resize_to_slide(img):
    img = img.convert("RGBA")
    if img.size != (WIDTH, HEIGHT):
        img.thumbnail((WIDTH, HEIGHT), Image.LANCZOS)
        canvas = Image.new("RGBA", (WIDTH, HEIGHT), (16, 16, 24, 255))
        x = (WIDTH - img.width) // 2
        y = (HEIGHT - img.height) // 2
        canvas.paste(img, (x, y))
        img = canvas
    return img


if __name__ == "__main__":
    sys.exit(main() or 0)
