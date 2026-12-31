#!/usr/bin/env python3
"""pack_slides.py - Build slides.pack for the MyComputer slide player (M4).

Converts a PDF (via pymupdf/fitz) or a list of PNG/JPG images into 960x540 RGBA
slides, encodes each to standard QOI, and packs them into the binary format of
common/slides_pack.h:

  [0 ..19]    header: magic "SLDP" (LE u32), version, slide_count, width, height
  [20 ..]     entries: u32 LE offset, u32 LE size (one per slide)
  payloads    QOI bytes, each 4-byte aligned

Also supports --demo to generate the built-in demo deck: a witty meta self-intro
("这是一个幻灯片") rendered with Pillow so the project demos out of the box.
"""

import argparse
import random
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


# Arknights-poster palette: low-saturation concrete base + high-purity accents.
BASE = (23, 25, 29, 255)       # charcoal concrete
PANEL = (33, 36, 41, 255)      # raised panel
GRID = (29, 31, 35, 255)       # blueprint hairline
LINE = (52, 56, 63, 255)       # frame hairline
FG = (232, 230, 224, 255)      # ash white
DIM = (150, 152, 156, 255)
DIM2 = (96, 99, 105, 255)
CYAN = (0, 209, 232, 255)      # primary accent
HAZARD = (255, 184, 28, 255)   # warning yellow
CRIMSON = (230, 57, 70, 255)   # sparing red detail

_FONT_PATHS = [
    "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Bold.ttf",
    "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Regular.ttf",
    # Debian-style DejaVu locations for other build machines
    "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf",
]
# CJK-capable faces, tried in order (regenerating slides.pack needs one of them;
# the .pack itself is portable once built). Sharp sans first: matches the
# industrial poster look; the handwriting LXGW face is the last resort.
_FONT_CJK_PATHS = [
    "/usr/share/fonts/google-noto-sans-cjk-vf-fonts/NotoSansCJK-VF.ttc",
    "/usr/share/fonts/google-droid-sans-fonts/DroidSansFallbackFull.ttf",
    str(Path.home() / ".local/share/fonts/LXGWWenKai-Medium.ttf"),
]
_FONT_MONO_PATHS = [
    "/usr/share/fonts/liberation-mono-fonts/LiberationMono-Regular.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
    "/usr/share/fonts/dejavu/DejaVuSansMono.ttf",
]

_FONT_CACHE = {}


def _has_cjk(text):
    return any(ord(ch) >= 0x2E80 for ch in text)


def _font(size, text="", mono=False):
    import glob
    kind = "mono" if mono else ("cjk" if _has_cjk(text) else "latin")
    key = (size, kind)
    if key in _FONT_CACHE:
        return _FONT_CACHE[key]
    if kind == "mono":
        cands = _FONT_MONO_PATHS + glob.glob("/usr/share/fonts/**/DejaVuSansMono.ttf",
                                             recursive=True)
    elif kind == "cjk":
        cands = _FONT_CJK_PATHS + _FONT_PATHS
    else:
        cands = _FONT_PATHS + glob.glob("/usr/share/fonts/**/DejaVuSans-Bold.ttf",
                                        recursive=True)
    for p in cands:
        try:
            f = ImageFont.truetype(p, size)
            _FONT_CACHE[key] = f
            return f
        except OSError:
            continue
    f = ImageFont.load_default(size)
    _FONT_CACHE[key] = f
    return f


def _text(d, xy, s, fill, size):
    d.text(xy, s, fill=fill, font=_font(size, s))


def _mono(d, xy, s, fill, size):
    # Telemetry strings are ASCII; CJK strings fall back to the sans face.
    if _has_cjk(s):
        _text(d, xy, s, fill, size)
        return
    d.text(xy, s, fill=fill, font=_font(size, mono=True))


def _mono_len(d, s, size):
    return d.textlength(s, font=_font(size, mono=True))


def _base(idx):
    """Charcoal concrete: flat base + blueprint grid + film grain + vignette."""
    img = Image.new("RGBA", (WIDTH, HEIGHT), BASE)
    d = ImageDraw.Draw(img)
    for x in range(60, WIDTH, 60):
        d.line([(x, 0), (x, HEIGHT)], fill=GRID, width=1)
    for y in range(60, HEIGHT, 60):
        d.line([(0, y), (WIDTH, y)], fill=GRID, width=1)
    import numpy as np
    arr = np.asarray(img, dtype=np.float32)
    rng = np.random.default_rng(20260430 + idx)
    grain = np.repeat(np.repeat(
        rng.integers(-4, 5, size=(HEIGHT // 2, WIDTH // 2, 1)).astype(np.float32),
        2, axis=0), 2, axis=1)
    yy = np.linspace(-1.0, 1.0, HEIGHT, dtype=np.float32)[:, None]
    xx = np.linspace(-1.0, 1.0, WIDTH, dtype=np.float32)[None, :]
    edge = np.maximum(np.abs(xx), np.abs(yy))
    vig = 1.0 - 0.20 * np.clip((edge - 0.55) / 0.45, 0.0, 1.0)
    arr[..., :3] = np.clip(arr[..., :3] * vig[..., None] + grain, 0, 255)
    return Image.fromarray(arr.astype(np.uint8), "RGBA")


def _brackets(d, x0, y0, x1, y1, ln=16, color=LINE):
    """Mech UI corner brackets around the viewport."""
    for cx, bx in ((x0, 1), (x1, -1)):
        for cy, by in ((y0, 1), (y1, -1)):
            d.line([(cx, cy), (cx + bx * ln, cy)], fill=color, width=2)
            d.line([(cx, cy), (cx, cy + by * ln)], fill=color, width=2)


def _hazard(img, x, y, w, h, step=6):
    """Diagonal warning stripes, pasted as an alpha tile."""
    tile = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    td = ImageDraw.Draw(tile)
    for i in range(-h, w + h, step * 2):
        td.line([(i, h), (i + h, 0)], fill=HAZARD, width=step)
    img.paste(tile, (x, y), tile)


def _barcode(d, x, y, w, h, seed):
    rnd = random.Random(seed)
    cx = x
    while cx < x + w - 3:
        bw = rnd.choice((1, 1, 2, 2, 3))
        d.rectangle([cx, y, min(cx + bw, x + w) - 1, y + h - 1], fill=FG)
        cx += bw + rnd.choice((2, 2, 3, 4))


def _crosshair(d, cx, cy, color, r=9):
    d.line([(cx - r, cy), (cx - 3, cy)], fill=color, width=1)
    d.line([(cx + 3, cy), (cx + r, cy)], fill=color, width=1)
    d.line([(cx, cy - r), (cx, cy - 3)], fill=color, width=1)
    d.line([(cx, cy + 3), (cx, cy + r)], fill=color, width=1)


def _telemetry(d, idx):
    """Top micro-text strip: unit tag left, specs right."""
    d.rectangle([24, 26, 27, 40], fill=CYAN)
    _mono(d, (34, 27), "MYCOMPUTER // MICRO-OS TERMINAL", DIM, 13)
    right = f"RV32IM @ 96MHZ · QOI-540 · SLIDE {idx:02d}/{TOTAL:02d}"
    _mono(d, (936 - _mono_len(d, right, 13), 27), right, DIM2, 13)
    d.line([(24, 52), (936, 52)], fill=LINE, width=1)


def _ghost(d, idx):
    """Huge outline unit number on the right flank."""
    f = _font(158, mono=True)
    d.text((756, 56), f"{idx:02d}", fill=BASE, font=f,
           stroke_width=2, stroke_fill=(70, 74, 82, 255))
    _mono(d, (758, 234), f"UNIT-{idx:02d}", DIM2, 13)


def _progress(d, idx):
    seg_w, gap, y = 16, 6, 497
    for i in range(TOTAL):
        x0 = 936 - (TOTAL - i) * (seg_w + gap) + gap
        if i + 1 == idx:
            d.rectangle([x0, y, x0 + seg_w, y + 5], fill=CYAN)
        else:
            d.rectangle([x0, y, x0 + seg_w, y + 5], outline=DIM2, width=1)


def _chrome(d, idx, footer):
    _telemetry(d, idx)
    _ghost(d, idx)
    _brackets(d, 20, 60, 940, 512)
    _progress(d, idx)
    _barcode(d, 692, 494, 76, 14, seed=777 + idx)
    _mono(d, (24, 494), footer, DIM2, 12)


def _content_slide(idx, title, footer):
    """Common chrome + left-aligned title with cyan tick and hazard underline."""
    img = _base(idx)
    d = ImageDraw.Draw(img)
    _chrome(d, idx, footer)
    d.rectangle([84, 84, 88, 128], fill=CYAN)
    _text(d, (104, 84), title, FG, 42)
    d.rectangle([104, 138, 240, 142], fill=HAZARD)
    return img, d


TOTAL = 6


def _rows_slide(idx, title, rows, footer):
    """Sharp cards: (name, witty description), cyan left edge."""
    img, d = _content_slide(idx, title, footer)
    y = 186
    for name, desc in rows:
        d.rectangle([84, y, 322, y + 58], fill=PANEL, outline=LINE, width=1)
        d.rectangle([84, y, 87, y + 58], fill=CYAN)
        _text(d, (102, y + 16), name, CYAN, 23)
        _text(d, (346, y + 17), desc, FG, 22)
        y += 78
    return img


def _lines_slide(idx, title, lines, footer):
    """Bullets; lines prefixed with '**' get a hazard highlight card."""
    img, d = _content_slide(idx, title, footer)
    y = 190
    for ln in lines:
        hot = ln.startswith("**")
        s = ln[2:] if hot else ln
        if hot:
            d.rectangle([84, y - 8, 706, y + 46], fill=PANEL, outline=LINE, width=1)
            d.rectangle([84, y - 8, 87, y + 46], fill=HAZARD)
            _text(d, (108, y + 4), s, HAZARD, 22)
            _mono(d, (650, y + 6), "ALERT", HAZARD, 12)
        else:
            d.rectangle([104, y + 12, 110, y + 18], fill=CYAN)
            _text(d, (126, y + 4), s, FG, 22)
        y += 74
    return img


def _title_slide():
    img = _base(1)
    d = ImageDraw.Draw(img)
    _telemetry(d, 1)
    _brackets(d, 20, 60, 940, 512)
    # crimson detail: double diagonal slash, right flank
    d.line([(800, 96), (668, 470)], fill=CRIMSON, width=5)
    d.line([(826, 96), (694, 470)], fill=CRIMSON, width=2)
    _crosshair(d, 884, 130, CRIMSON)
    _crosshair(d, 640, 420, DIM2)
    _hazard(img, 24, 470, 912, 8)
    d.rectangle([120, 186, 124, 214], fill=CYAN)
    _mono(d, (134, 188), "PRESENTATION UNIT 01 // DEMO DISC", CYAN, 16)
    _text(d, (118, 232), "这是一个幻灯片", FG, 68)
    _text(d, (122, 330), "正在一台自制 CPU 模拟器里实时播放", DIM, 25)
    d.rectangle([122, 384, 560, 387], fill=LINE)
    d.rectangle([122, 384, 300, 387], fill=CYAN)
    _mono(d, (122, 402), "RV32IM EMU · MICROKERNEL · QOI PLAYER · INT8 CNN", CYAN, 15)
    _text(d, (122, 430), "没有 PowerPoint —— 每一个像素都是它自己画上去的", DIM, 20)
    _barcode(d, 692, 494, 76, 14, seed=101)
    _progress(d, 1)
    _mono(d, (24, 494), "THIS IS A SLIDE. NO POWERPOINT WAS USED.", DIM2, 12)
    return img


def _nesting_slide():
    return _rows_slide(2, "套娃结构图", [
        ("模拟器", "用几千个 switch 语句造出来的一颗 RV32IM CPU"),
        ("内核", "真有系统调用，假有硬件 —— 它自己都发现不了"),
        ("libc + gfx", "没有标准库，于是我们自己就是标准"),
        ("slides.elf", "一个正在播放本幻灯片的幻灯片播放器"),
    ], "每一层都以为自己跑在真电脑上 —— 这就是模拟器的浪漫")


def _cost_slide():
    return _lines_slide(3, "翻一页的代价", [
        "本页共 960 × 540 = 518,400 个像素",
        "每个像素都由模拟出的 CPU 一条指令一条指令地解出来",
        "**底部状态栏的 Decode 指令数，就是这一页的电费单",
        "翻页一次约几百万条指令 —— 请轻拿轻放 ←/→",
    ], "比一页普通 PPT 环保：零 GPU，全靠 CPU 硬扛")


def _cnn_slide():
    return _lines_slide(4, "顺便，里面住着一个神经网络", [
        "INT8 卷积网络，模型仅 25 KB，认识手写数字 0~9",
        "它不知道自己是神经网络，只忠实地做乘法和加法",
        "**在菜单里按 2，可以让它现场表演认数字",
        "认错了别怪它：它的全部人生就是一张 25 KB 的表",
    ], "模型由 tools/export_model.py 训练 —— 它也不知道自己学会了什么")


def _manual_slide():
    return _lines_slide(5, "本机使用说明", [
        "1.  打开窗口 —— 恭喜，你已经开机了",
        "2.  ←/→ 翻页，HOME/END 是瞬移，一页也省不了指令",
        "**3.  ESC 回到菜单，按 2 看神经网络认数字",
        "4.  菜单里按 ESC 是关机：没有电源键，关窗口等于拔插头",
    ], "保修条款：概不保修；出了 bug 请自己看源码 —— 源码就是全部文档")


def _end_slide():
    img = _base(6)
    d = ImageDraw.Draw(img)
    _telemetry(d, 6)
    _brackets(d, 20, 60, 940, 512)
    _hazard(img, 24, 470, 912, 8)
    d.rectangle([120, 176, 124, 204], fill=CYAN)
    _mono(d, (134, 178), "SESSION TERMINATED // THANK YOU", CYAN, 16)
    _text(d, (118, 222), "谢谢观看", FG, 62)
    _text(d, (122, 320), "你刚才看到的一切：一堆数组、几个 if，和一颗被模拟的 CPU", DIM, 24)
    d.rectangle([122, 372, 560, 375], fill=LINE)
    d.rectangle([122, 372, 300, 375], fill=CYAN)
    _mono(d, (122, 392), "EOF · FROM MMIO TO PIXELS, EVERY LINE IS OURS", CYAN, 15)
    _barcode(d, 692, 494, 76, 14, seed=202)
    _progress(d, 6)
    _mono(d, (24, 494), "MYCOMPUTER · POWERED OFF BY REMOVING THE WINDOW.", DIM2, 12)
    return img


def build_demo_slides():
    slides = [
        _title_slide(),
        _nesting_slide(),
        _cost_slide(),
        _cnn_slide(),
        _manual_slide(),
        _end_slide(),
    ]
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
