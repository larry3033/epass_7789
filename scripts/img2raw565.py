"""
img2raw565.py - 将任意图片转换为 240x320 RGB565 原始数据

用法:
    python img2raw565.py 输入图片 [输出路径]

输出默认写到当前目录 friend.raw，复制到 SD 卡根目录即可。
需要: pip install pillow
"""
import sys
import os
from PIL import Image

W, H = 240, 320


def rgb888_to_rgb565(r, g, b):
    """24-bit RGB → 16-bit RGB565 (little-endian bytes)"""
    r5 = (r >> 3) & 0x1F
    g6 = (g >> 2) & 0x3F
    b5 = (b >> 3) & 0x1F
    val = (r5 << 11) | (g6 << 5) | b5
    # little-endian: low byte first
    return bytes([val & 0xFF, (val >> 8) & 0xFF])


def convert(in_path, out_path):
    img = Image.open(in_path).convert("RGB")
    img = img.resize((W, H), Image.LANCZOS)

    pixels = img.load()
    data = bytearray(W * H * 2)
    for y in range(H):
        for x in range(W):
            r, g, b = pixels[x, y]
            off = (y * W + x) * 2
            data[off:off + 2] = rgb888_to_rgb565(r, g, b)

    with open(out_path, "wb") as f:
        f.write(data)

    size_kb = len(data) / 1024
    print(f"OK  {in_path} → {out_path}  ({W}x{H} RGB565, {size_kb:.1f} KB)")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)

    in_path = sys.argv[1]
    out_path = sys.argv[2] if len(sys.argv) > 2 else "friend.raw"

    if not os.path.isfile(in_path):
        print(f"ERROR: 文件不存在: {in_path}")
        sys.exit(1)

    convert(in_path, out_path)
