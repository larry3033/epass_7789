"""
AVI (RIFF/MJPG) 容器解析 / 板载兼容性校验。

⚠️ 本模块的解析逻辑刻意与固件保持一致，改动时对照：
    main/video/avi_source_flash.c   (flash 内嵌源，XIP 全文件扫描)
    main/video/avi_source_sd.c      (SD 源，fseek/fread 流式扫描)

固件读取方式的关键约定（校验项由此推导）:
    - fps 来自 avih 的 dwMicroSecPerFrame，**不看** strh 的 dwRate/dwScale
    - 视频帧 = movi 内 FourCC 第 3/4 字节为 'dc' 或 'db' 的 chunk（'##dc'/'##db'）
    - 'LIST rec ' 子分组会被递归进入；'##wb' 音频 chunk 被跳过
    - SD 源只在文件**前 64KB** 内查找 movi（avi_source_sd.c 的扫描上限）
    - SD 源单帧上限 64KB（AVI_SD_MAX_FRAME），超限返回 ESP_ERR_INVALID_SIZE
"""
import os
import struct
import sys
from typing import Iterator, Optional, Tuple

from .ffmpeg_tool import TARGET_W, TARGET_H

try:
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')
except Exception:
    pass

# ---- 固件约束 ----
MAX_FRAME_BYTES = 64 * 1024      # AVI_SD_MAX_FRAME（avi_source_sd.c）
MOVI_SEARCH_LIMIT = 65536        # SD 源查找 movi 的扫描上限（avi_source_sd.c）
DEFAULT_FPS = 24                 # MJPEG_DEFAULT_FPS（mjpeg_player.c），avih 缺失时固件的回退值
SANE_FRAME_COUNT = 65535         # 非固件硬限，仅防御性提示（帧数过多 → 文件过大）


class AviParseError(Exception):
    """容器结构无法解析。"""


def _u32(b: bytes, off: int) -> int:
    return struct.unpack_from('<I', b, off)[0]


def _i32(b: bytes, off: int) -> int:
    return struct.unpack_from('<i', b, off)[0]


def _fourcc(b: bytes, off: int) -> bytes:
    return bytes(b[off:off + 4])


def jpeg_scan(data: bytes) -> dict:
    """
    扫描 JPEG 头，返回 {width, height, progressive}。

    - SOF0/SOF1 (0xC0/0xC1) = baseline / extended sequential，固件可解
    - SOF2 (0xC2) = progressive，**esp_new_jpeg 不支持**，必须拦下
    注意 SOF 段字节序是 height 在前、width 在后
    (FF Cn len precision height[2] width[2])，勿搞反。
    """
    result = {'width': None, 'height': None, 'progressive': False}
    i = 2
    n = len(data)
    while i < n - 1:
        if data[i] != 0xFF:
            i += 1
            continue
        marker = data[i + 1]
        if marker == 0xD8 or 0xD0 <= marker <= 0xD7 or marker == 0xFF:
            i += 2
            continue
        if 0x01 < marker < 0xD0:
            if i + 4 > n:
                break
            seg_len = struct.unpack_from('>H', data, i + 2)[0]
            if marker in (0xC0, 0xC1, 0xC2):
                if i + 9 > n:
                    break
                height, width = struct.unpack_from('>HH', data, i + 5)
                result['width'] = width
                result['height'] = height
                result['progressive'] = (marker == 0xC2)
                return result
            i += 2 + seg_len
            continue
        i += 1
    return result


def _parse_hdrl(buf: bytes, start: int, size: int) -> dict:
    """
    解析 hdrl 内容（不含 'LIST'/'hdrl' 头），提取 avih 与视频流 strf 信息。

    返回 {us_per_frame, declared_frames, avih_w, avih_h, streams:[...],
          vid_w, vid_h, compression}
    """
    out = {'us_per_frame': None, 'declared_frames': None,
           'avih_w': None, 'avih_h': None, 'streams': [],
           'vid_w': None, 'vid_h': None, 'compression': None}
    cur = start
    end = start + size
    while cur + 8 <= end:
        cid = _fourcc(buf, cur)
        csz = _u32(buf, cur + 4)
        data = cur + 8
        nxt = data + csz + (csz & 1)

        if cid == b'avih' and csz >= 4:
            out['us_per_frame'] = _u32(buf, data)
            if csz >= 20:
                out['declared_frames'] = _u32(buf, data + 16)
            if csz >= 40:
                out['avih_w'] = _u32(buf, data + 32)
                out['avih_h'] = _u32(buf, data + 36)
        elif cid == b'LIST' and csz >= 4 and _fourcc(buf, data) == b'strl':
            out['streams'].append(_parse_strl(buf, data + 4, csz - 4, out))

        cur = nxt
    return out


def _parse_strl(buf: bytes, start: int, size: int, out: dict) -> dict:
    """解析单个 strl（流描述），返回 {type, compression, width, height}。"""
    info = {'type': None, 'compression': None, 'width': None, 'height': None}
    cur = start
    end = start + size
    while cur + 8 <= end:
        cid = _fourcc(buf, cur)
        csz = _u32(buf, cur + 4)
        data = cur + 8
        nxt = data + csz + (csz & 1)

        if cid == b'strh' and csz >= 4:
            info['type'] = _fourcc(buf, data).decode('latin-1')
        elif cid == b'strf' and csz >= 20:
            # BITMAPINFOHEADER: biWidth@4 (i32), biHeight@8 (i32), biCompression@16
            info['width'] = _i32(buf, data + 4)
            info['height'] = abs(_i32(buf, data + 8))   # 负=top-down 位图
            info['compression'] = _fourcc(buf, data + 16).decode('latin-1')

        cur = nxt

    # 第一个视频流的尺寸/编码作为主视频信息
    if info['type'] == 'vids' and out['vid_w'] is None:
        out['vid_w'] = info['width']
        out['vid_h'] = info['height']
        out['compression'] = info['compression']
    return info


def parse(path: str) -> dict:
    """
    完整解析 AVI 容器（整文件读入内存；动画一般 < 10MB）。

    返回 dict：
        size, movi_offset, us_per_frame, avih_fps, device_fps,
        declared_frames, frames [(offset, length)], dims set,
        max_frame_len, min_frame_len, compression, has_audio,
        progressive_frames [idx], intact, errors
    """
    size = os.path.getsize(path)
    result = {
        'path': path, 'size': size, 'movi_offset': None,
        'us_per_frame': None, 'avih_fps': None, 'device_fps': None,
        'declared_frames': None, 'frames': [], 'dims': set(),
        'max_frame_len': 0, 'min_frame_len': 0, 'compression': None,
        'has_audio': False, 'progressive_frames': [],
        'intact': True, 'errors': [],
    }
    with open(path, 'rb') as f:
        buf = f.read()

    if len(buf) < 12 or _fourcc(buf, 0) != b'RIFF' or _fourcc(buf, 8) != b'AVI ':
        result['intact'] = False
        result['errors'].append('不是 RIFF/AVI 文件（固件 avi_parse 会返回 INVALID_ARG）')
        result['dims'] = []
        return result

    # RIFF 声明的内容结束位置；越界时退回实际文件大小
    riff_end = 8 + _u32(buf, 4)
    if not (12 < riff_end <= len(buf)):
        riff_end = len(buf)

    # ---- 顶层遍历 ----
    cur = 12
    movi_start = movi_end = None
    hdrl = {}
    while cur + 8 <= riff_end:
        cid = _fourcc(buf, cur)
        csz = _u32(buf, cur + 4)
        data = cur + 8
        nxt = data + csz + (csz & 1)
        if cid == b'LIST' and csz >= 4:
            ltype = _fourcc(buf, data)
            if ltype == b'hdrl':
                hdrl = _parse_hdrl(buf, data + 4, csz - 4)
            elif ltype == b'movi' and movi_start is None:
                movi_start = data + 4
                movi_end = min(nxt, len(buf))
        cur = nxt

    result['us_per_frame'] = hdrl.get('us_per_frame')
    result['declared_frames'] = hdrl.get('declared_frames')
    result['compression'] = hdrl.get('compression')
    result['has_audio'] = any(s['type'] == 'auds' for s in hdrl.get('streams', []))

    us = result['us_per_frame']
    if us:
        result['avih_fps'] = 1000000.0 / us
        # 复刻固件的整数四舍五入 (avi_source_flash.c:77)：设备实际按这个值限速
        result['device_fps'] = (1000000 + us // 2) // us
    else:
        result['device_fps'] = DEFAULT_FPS

    if movi_start is None:
        result['intact'] = False
        result['errors'].append('找不到 movi LIST（固件会返回 ESP_FAIL）')
        result['dims'] = []
        return result
    result['movi_offset'] = movi_start

    # ---- 扫描 movi 内视频帧（与固件同规则）----
    frames = []
    cur = movi_start
    while cur + 8 <= movi_end:
        cid = _fourcc(buf, cur)
        csz = _u32(buf, cur + 4)
        payload = cur + 8
        nxt = payload + csz + (csz & 1)

        # 'LIST rec ' 子分组：跳过 12 字节头继续扫（固件同样处理）
        if cid == b'LIST' and csz >= 4 and _fourcc(buf, payload) == b'rec ':
            cur = payload + 4
            continue

        # 视频帧：'##dc'（压缩）或 '##db'（未压缩）
        if cid[2:3] == b'd' and cid[3:4] in (b'c', b'b') and csz > 0:
            if payload + csz > len(buf):
                result['intact'] = False
                result['errors'].append(
                    f'帧 {len(frames)} (len {csz}) 超出文件末尾，容器截断')
                break
            frames.append((payload, csz))
        cur = nxt

    result['frames'] = frames
    if frames:
        lens = [n for _o, n in frames]
        result['max_frame_len'] = max(lens)
        result['min_frame_len'] = min(lens)

    # ---- 逐帧检查尺寸一致性与 progressive ----
    for idx, (off, ln) in enumerate(frames):
        head = buf[off:off + min(ln, 4096)]      # 只需 SOF 段，头部足够
        scan = jpeg_scan(head)
        if scan['width'] and scan['height']:
            result['dims'].add((scan['width'], scan['height']))
        else:
            result['errors'].append(f'帧 {idx}: 无法解析 JPEG 尺寸')
        if scan['progressive']:
            result['progressive_frames'].append(idx)

    result['dims'] = sorted(result['dims'])
    return result


def iter_frames(path: str) -> Iterator[Tuple[int, int, int]]:
    """逐帧遍历，yield (index, offset, length)。容器无法解析时抛 AviParseError。"""
    r = parse(path)
    if not r['intact'] and not r['frames']:
        raise AviParseError('; '.join(r['errors']) or '容器无法解析')
    for i, (off, ln) in enumerate(r['frames']):
        yield i, off, ln


def read_frames(path: str) -> Tuple[list, dict]:
    """读出所有帧的 JPEG 字节（预览用）。返回 (frames: list[bytes], info: dict)。"""
    r = parse(path)
    with open(path, 'rb') as f:
        buf = f.read()
    return [buf[off:off + ln] for off, ln in r['frames']], r


def check_compat(path: str) -> dict:
    """
    按固件要求校验，返回 {ok, problems[], warnings[], info, parsed}。

    problems = 会导致设备播放失败的硬性问题
    warnings = 能播但不理想（尺寸不匹配 / 含音频 / avih 缺 fps 等）
    """
    r = parse(path)
    problems, warnings = [], []

    if not r['intact']:
        problems.extend(r['errors'])
    elif r['errors']:
        warnings.extend(r['errors'])

    if r['compression'] and r['compression'].upper() not in ('MJPG', 'JPEG'):
        problems.append(
            f"视频编码为 {r['compression']!r}，固件只解 MJPEG（strf.biCompression 需为 'MJPG'）")

    frames = r['frames']
    if not frames:
        problems.append('movi 内没有视频帧（未找到 ##dc / ##db chunk）')
    if len(frames) > SANE_FRAME_COUNT:
        warnings.append(f'帧数 {len(frames)} 过多，文件会非常大')

    if r['max_frame_len'] > MAX_FRAME_BYTES:
        problems.append(
            f"单帧最大 {r['max_frame_len']:,} 字节 > 固件上限 {MAX_FRAME_BYTES:,}"
            f"（SD 源会返回 ESP_ERR_INVALID_SIZE）。请调大质量参数 q:v 降低码率")

    if r['movi_offset'] is not None and r['movi_offset'] > MOVI_SEARCH_LIMIT:
        problems.append(
            f"movi 位于偏移 {r['movi_offset']:,}，超出 SD 源的 {MOVI_SEARCH_LIMIT:,} "
            f"字节查找上限（设备会报 'no movi LIST'）")

    if r['progressive_frames']:
        n = len(r['progressive_frames'])
        head = r['progressive_frames'][:5]
        problems.append(
            f'有 {n} 帧是 progressive JPEG（帧 {head}…），esp_new_jpeg 只支持 '
            f'baseline。请用 -pix_fmt yuvj420p 重新编码')

    dims = r['dims']
    if len(dims) > 1:
        problems.append(f'帧尺寸不一致 {dims}，播放器按固定尺寸分配缓冲，必须统一')
    elif len(dims) == 1:
        w, h = dims[0]
        if (w, h) != (TARGET_W, TARGET_H):
            warnings.append(
                f'帧尺寸 {w}×{h} 与屏幕 {TARGET_W}×{TARGET_H} 不一致，'
                f'画面会被拉伸或裁切')

    if not r['us_per_frame']:
        warnings.append(f'avih 缺少 dwMicroSecPerFrame，设备将回退 {DEFAULT_FPS}fps')
    if r['has_audio']:
        warnings.append('容器含音频流，固件会跳过（白占空间，建议用 -an 去掉）')
    if r['declared_frames'] is not None and frames and \
            r['declared_frames'] != len(frames):
        warnings.append(
            f"avih 声明 {r['declared_frames']} 帧，实际扫到 {len(frames)} 帧"
            f"（固件靠扫描结果播放，仅日志会显示声明值）")

    fps_txt = f"{r['device_fps']}fps"
    if r['avih_fps'] and abs(r['avih_fps'] - r['device_fps']) > 0.05:
        fps_txt = f"{r['avih_fps']:.2f}fps → 设备取整按 {r['device_fps']}fps"

    info = (f"{len(frames)} 帧, {fps_txt}, 尺寸 {dims}, "
            f"单帧最大 {r['max_frame_len']:,} B, 共 {r['size']:,} B")
    return {'ok': not problems, 'problems': problems, 'warnings': warnings,
            'info': info, 'parsed': r}


if __name__ == '__main__':
    import argparse
    ap = argparse.ArgumentParser(description='检查 AVI(MJPEG) 容器的板载兼容性')
    ap.add_argument('path', nargs='+')
    args = ap.parse_args()
    rc = 0
    for p in args.path:
        if not os.path.isfile(p):
            print(f'{p}: 不存在')
            rc = 1
            continue
        c = check_compat(p)
        print(f"{p}\n  {'OK  ' if c['ok'] else 'FAIL'} {c['info']}")
        for pr in c['problems']:
            print(f'    ✗ {pr}')
        for w in c['warnings']:
            print(f'    ! {w}')
        if not c['ok']:
            rc = 1
    sys.exit(rc)
