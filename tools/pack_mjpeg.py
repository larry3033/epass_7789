#!/usr/bin/env python3
"""将一组 JPEG 帧打包为长度前缀容器，供 MJPEG 播放器内嵌 flash 使用。

格式：
  offset 0 : u32 frame_count (小端)
  每个帧   : u32 frame_len + jpeg_bytes

用法：
  python tools/pack_mjpeg.py "frame_*.jpg" main/assets/test_anim.mjpeg
"""
import glob
import struct
import sys


def main():
    if len(sys.argv) < 3:
        print("usage: pack_mjpeg.py <frame_glob> <output.mjpeg>")
        sys.exit(1)

    frame_glob = sys.argv[1]
    out_path = sys.argv[2]

    files = sorted(glob.glob(frame_glob))
    if not files:
        print("no frames matched:", frame_glob)
        sys.exit(1)

    out = bytearray()
    out += struct.pack("<I", len(files))
    total = 0
    for f in files:
        data = open(f, "rb").read()
        out += struct.pack("<I", len(data))
        out += data
        total += len(data)

    with open(out_path, "wb") as fp:
        fp.write(out)

    print(f"packed {len(files)} frames -> {out_path} ({total} bytes data, {len(out)} bytes total)")


if __name__ == "__main__":
    main()
