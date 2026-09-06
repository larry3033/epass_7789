"""
friend.raw 转换：任意图片 -> 240x320 RGB565 小端裸数据。

逻辑源自 scripts/img2raw565.py，扩展 fit 裁剪模式并返回写入字节数。
尺寸与字节序对应固件 main/ui/menu.c 的 LV_COLOR_FORMAT_RGB565。
"""
import sys
from typing import Optional, Tuple

try:
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')
except Exception:
    pass

W, H = 240, 320
RAW_BYTES = W * H * 2  # 153,600


def rgb888_to_rgb565(r: int, g: int, b: int) -> bytes:
    """24-bit RGB -> 16-bit RGB565，返回 2 字节小端（低字节在前）。"""
    r5 = (r >> 3) & 0x1F
    g6 = (g >> 2) & 0x3F
    b5 = (b >> 3) & 0x1F
    val = (r5 << 11) | (g6 << 5) | b5
    return bytes([val & 0xFF, (val >> 8) & 0xFF])


def _prepare_image(img, mode: str = 'crop') -> 'Image.Image':
    """
    把任意图片规整为 240x320。
    mode='crop'   : 等比缩放填满后居中裁切（不畸变，丢边缘）
    mode='stretch': 直接拉伸到 240x320（可能畸变，不丢内容）
    """
    from PIL import Image, ImageOps

    img = img.convert('RGB')
    if mode == 'stretch':
        return img.resize((W, H), Image.LANCZOS)
    # crop: 等比放大到覆盖目标，居中裁切
    target = (W, H)
    scale = max(target[0] / img.width, target[1] / img.height)
    new_w = max(1, round(img.width * scale))
    new_h = max(1, round(img.height * scale))
    resized = img.resize((new_w, new_h), Image.LANCZOS)
    left = (new_w - W) // 2
    top = (new_h - H) // 2
    return resized.crop((left, top, left + W, top + H))


def image_to_raw565(img, out_path: str, mode: str = 'crop') -> int:
    """
    转换并写出 friend.raw。img 为 PIL Image 或文件路径。
    返回写入字节数（应恒为 153,600）。
    """
    from PIL import Image

    if not hasattr(img, 'convert'):
        img = Image.open(img)
    canvas = _prepare_image(img, mode)
    pixels = canvas.load()
    data = bytearray(W * H * 2)
    for y in range(H):
        for x in range(W):
            r, g, b = pixels[x, y]
            off = (y * W + x) * 2
            data[off:off + 2] = rgb888_to_rgb565(r, g, b)
    with open(out_path, 'wb') as f:
        f.write(data)
    return len(data)


def raw565_to_pil(data: bytes, w: int = W, h: int = H):
    """RGB565 小端裸数据 -> PIL RGB 图（预览/调试用）。"""
    from PIL import Image

    if len(data) < w * h * 2:
        raise ValueError(f'数据不足: {len(data)} < {w * h * 2}')
    out = bytearray(w * h * 3)
    for i in range(w * h):
        lo, hi = data[i * 2], data[i * 2 + 1]
        val = hi << 8 | lo
        r = ((val >> 11) & 0x1F) << 3
        g = ((val >> 5) & 0x3F) << 2
        b = (val & 0x1F) << 3
        off = i * 3
        out[off] = r
        out[off + 1] = g
        out[off + 2] = b
    return Image.frombytes('RGB', (w, h), bytes(out))


def convert_file(in_path: str, out_path: str, mode: str = 'crop',
                 expected_bytes: int = RAW_BYTES) -> dict:
    """命令行友好：从文件转换，校验字节数。返回统计 dict。"""
    from PIL import Image

    img = Image.open(in_path)
    written = image_to_raw565(img, out_path, mode)
    img.close()
    ok = written == expected_bytes
    return {'ok': ok, 'bytes': written, 'expected': expected_bytes,
            'out': out_path, 'mode': mode}


if __name__ == '__main__':
    import argparse
    ap = argparse.ArgumentParser(description='图片 -> 240x320 RGB565 friend.raw')
    ap.add_argument('in_path')
    ap.add_argument('out_path', nargs='?', default='friend.raw')
    ap.add_argument('--mode', choices=['crop', 'stretch'], default='crop')
    args = ap.parse_args()
    r = convert_file(args.in_path, args.out_path, args.mode)
    status = 'OK' if r['ok'] else 'ERROR'
    print(f"{status} {args.in_path} -> {r['out']} "
          f"({r['bytes']:,} B, 期望 {r['expected']:,} B, {r['mode']})")
    sys.exit(0 if r['ok'] else 1)
