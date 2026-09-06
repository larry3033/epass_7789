# -*- coding: utf-8 -*-
"""Inspect MJPEG container files: frame count, dims, per-frame lengths."""
import os
import struct
import sys

sys.stdout.reconfigure(encoding='utf-8', errors='replace')


def jpeg_dims(data):
    i = 2
    while i < len(data) - 1:
        if data[i] != 0xFF:
            i += 1
            continue
        marker = data[i + 1]
        if marker == 0xD8 or 0xD0 <= marker <= 0xD7:
            i += 2
            continue
        if 0x01 < marker < 0xD0:
            seg_len = struct.unpack('>H', data[i + 2:i + 4])[0]
            if marker in (0xC0, 0xC1, 0xC2):
                return struct.unpack('>HH', data[i + 5:i + 9])
            i += 2 + seg_len
            continue
        i += 1
    return None


def inspect(path):
    with open(path, 'rb') as f:
        data = f.read()
    if len(data) < 4:
        print(f'{path}: too small')
        return
    fc = struct.unpack('<I', data[:4])[0]
    dims = set()
    max_flen = 0
    off = 4
    ok = True
    for i in range(fc):
        if off + 4 > len(data):
            print(f'{path}: truncated at frame {i}')
            ok = False
            break
        flen = struct.unpack('<I', data[off:off + 4])[0]
        off += 4
        if off + flen > len(data):
            print(f'{path}: frame {i} len {flen} overruns file')
            ok = False
            break
        d = jpeg_dims(data[off:off + flen])
        if d:
            dims.add(d)
        max_flen = max(max_flen, flen)
        off += flen
    print(f'{path}: {len(data)} bytes, {fc} frames, dims={dims}, max_flen={max_flen}, intact={ok}')


if __name__ == '__main__':
    targets = sys.argv[1:] or [
        r'C:\Users\zibo9\Desktop\epass\main\assets\intro.mjpeg',
        r'C:\Users\zibo9\Desktop\epass\main\assets\loop.mjpeg',
    ]
    if os.path.isdir('E:'):
        for root, dirs, files in os.walk('E:'):
            if 'System Volume Information' in root:
                continue
            for fn in files:
                if fn.endswith('.mjpeg'):
                    targets.append(os.path.join(root, fn))
    seen = set()
    for t in targets:
        if t in seen:
            continue
        seen.add(t)
        try:
            inspect(t)
        except Exception as e:
            print(f'{t}: ERROR {e}')
