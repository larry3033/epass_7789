"""
mp42mjpeg.py - Pack extracted JPEG frames into epass MJPEG container.

Container format (little-endian):
  offset 0 : u32 frame_count
  each frame : u32 frame_len + jpeg_bytes

Usage:
  python scripts/mp42mjpeg.py temp_intro/ main/assets/intro.mjpeg
  python scripts/mp42mjpeg.py temp_loop/ main/assets/loop.mjpeg
"""
import os, struct, sys

def pack(frames_dir: str, output_path: str):
    # Collect sorted frame files
    files = sorted(
        [f for f in os.listdir(frames_dir) if f.endswith('.jpg')]
    )
    if not files:
        print(f"ERROR: no .jpg files in {frames_dir}")
        sys.exit(1)

    with open(output_path, 'wb') as out:
        # u32 frame_count (little-endian)
        out.write(struct.pack('<I', len(files)))

        total_data = 0
        for fname in files:
            fpath = os.path.join(frames_dir, fname)
            with open(fpath, 'rb') as f:
                data = f.read()
            # u32 frame_len + jpeg_bytes
            out.write(struct.pack('<I', len(data)))
            out.write(data)
            total_data += len(data)

        total_size = out.tell()
        overhead = total_size - total_data
        print(f"  frames: {len(files)}")
        print(f"  data:   {total_data:,} bytes ({total_data/1024:.0f} KiB)")
        print(f"  total:  {total_size:,} bytes ({total_size/1024:.0f} KiB)")
        print(f"  oh:     {overhead} bytes")
        print(f"  -> {output_path}")

if __name__ == '__main__':
    if len(sys.argv) != 3:
        print("Usage: python mp42mjpeg.py <frames_dir> <output.mjpeg>")
        sys.exit(1)
    pack(sys.argv[1], sys.argv[2])
