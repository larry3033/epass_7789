"""
ffmpeg / ffprobe 封装：检测、探元数据、抽帧。

抽帧统一输出 240x320 baseline JPEG（matching 固件 mjpeg_player 的解码约束）。
"""
import os
import shutil
import subprocess
import sys
from typing import Optional, Tuple, List

try:
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')
except Exception:
    pass

TARGET_W, TARGET_H = 240, 320
FFMPEG_ERR_HINT = '（视频路径含中文时若 ffmpeg 失败，可先复制到 ASCII 路径再试）'


class FFmpegError(Exception):
    pass


def find_ffmpeg() -> Optional[str]:
    return shutil.which('ffmpeg')


def find_ffprobe() -> Optional[str]:
    return shutil.which('ffprobe')


def _run(cmd: List[str], desc: str = 'ffmpeg'):
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True,
                              encoding='utf-8', errors='replace')
    except FileNotFoundError as e:
        raise FFmpegError(f'{desc} 未找到（不在 PATH）：{e}') from e
    if proc.returncode != 0:
        tail = (proc.stderr or '').strip().splitlines()
        tail = '\n  '.join(tail[-8:])
        raise FFmpegError(f'{desc} 失败:\n  {tail}')
    return proc


def probe_video(path: str) -> dict:
    """
    用 ffprobe 查视频信息。返回 {width, height, duration, fps, has_video}。
    失败时字段为 None/False，不抛异常（GUI 提示用）。
    """
    ffprobe = find_ffprobe()
    if not ffprobe:
        return {'width': None, 'height': None, 'duration': None,
                'fps': None, 'has_video': False}
    cmd = [ffprobe, '-v', 'error',
           '-select_streams', 'v:0',
           '-show_entries', 'stream=width,height,r_frame_rate,avg_frame_rate,codec_type',
           '-show_entries', 'format=duration',
           '-of', 'json', path]
    try:
        import json
        proc = _run(cmd, 'ffprobe')
        info = json.loads(proc.stdout)
    except Exception:
        return {'width': None, 'height': None, 'duration': None,
                'fps': None, 'has_video': False}

    result = {'width': None, 'height': None, 'duration': None,
              'fps': None, 'has_video': False}
    streams = info.get('streams') or []
    if streams:
        s = streams[0]
        if s.get('codec_type') == 'video':
            result['has_video'] = True
            result['width'] = s.get('width')
            result['height'] = s.get('height')
            # 帧率解析 "24000/1001" -> 23.98
            for key in ('avg_frame_rate', 'r_frame_rate'):
                val = s.get(key)
                if val and '/' in val:
                    num, den = val.split('/')
                    try:
                        den = int(den)
                        if den:
                            result['fps'] = int(num) / den
                            break
                    except ValueError:
                        pass
                elif val:
                    try:
                        result['fps'] = float(val)
                        break
                    except ValueError:
                        pass
    fmt = info.get('format') or {}
    try:
        result['duration'] = float(fmt['duration'])
    except (KeyError, TypeError, ValueError):
        pass
    return result


def extract_first_frame(video_path: str, out_path: str, ts: float = 0.0) -> str:
    """抽指定时刻单帧（保持原始分辨率），用于画面框选。返回输出路径。"""
    ffmpeg = find_ffmpeg()
    if not ffmpeg:
        raise FFmpegError('ffmpeg 未找到（不在 PATH）')
    _run([ffmpeg, '-y', '-ss', f'{ts:.3f}', '-i', video_path,
          '-frames:v', '1', '-q:v', '3', out_path],
         desc='ffmpeg 抽帧')
    return out_path


def build_vf(crop: Optional[Tuple[int, int, int, int]] = None,
             fit: bool = True) -> str:
    """
    构造 filter 串，输出 240x320。
    - crop=(w,h,x,y)：先裁框选区域，再缩放到 240x320
      （框选比例 == 240:320 时无变形；否则按比例差被拉伸，这是调用方的选择）
    - fit=True 且无 crop：等比缩放铺满 + 居中裁切（cover，不畸变）
    - 都不满足：直接拉伸缩放到 240x320

    ⚠️ fit 分支必须用 force_original_aspect_ratio=**increase**（缩放到"铺满"，
    两边都 ≥ 目标，再由 crop 裁掉多出的部分）。曾误用 decrease：那是"缩进框内"，
    1920x1080 会先被缩成 240x135，紧接着 crop=240:320 要从 135 的高度里裁 320，
    ffmpeg 直接报 -22 Invalid argument 且不产出任何帧 —— 所有横向视频在没有手动
    框选时都会生成失败。
    """
    if crop:
        w, h, x, y = crop
        return f"crop={w}:{h}:{x}:{y},scale={TARGET_W}:{TARGET_H}"
    if fit:
        return (f"scale={TARGET_W}:{TARGET_H}:force_original_aspect_ratio=increase,"
                f"crop={TARGET_W}:{TARGET_H}")
    return f"scale={TARGET_W}:{TARGET_H}"


def extract_frames(video_path: str, out_dir: str,
                   start: Optional[float] = None, duration: Optional[float] = None,
                   fps: float = 24.0, q: int = 7,
                   crop: Optional[Tuple[int, int, int, int]] = None,
                   fit: bool = True,
                   max_frames: Optional[int] = None,
                   file_prefix: str = 'frame_') -> List[str]:
    """
    从视频抽帧为 240x320 baseline JPEG，写入 out_dir。
    返回排序后的帧文件路径列表。ffmpeg 用零填充命名（frame_00000.jpg）。
    """
    ffmpeg = find_ffmpeg()
    if not ffmpeg:
        raise FFmpegError('ffmpeg 未找到（不在 PATH）')
    if not os.path.isdir(out_dir):
        os.makedirs(out_dir, exist_ok=True)

    vf = build_vf(crop, fit)
    cmd = [ffmpeg, '-y']
    if start:
        cmd += ['-ss', f'{start:.3f}']
    if duration:
        cmd += ['-t', f'{duration:.3f}']
    cmd += ['-i', video_path,
            '-vf', vf,
            '-r', f'{fps:g}',
            '-q:v', str(q),
            '-pix_fmt', 'yuvj420p',  # baseline JPEG 色彩
            '-start_number', '0']
    if max_frames:
        cmd += ['-frames:v', str(max_frames)]
    cmd += [os.path.join(out_dir, file_prefix + '%05d.jpg')]

    proc = subprocess.run(cmd, capture_output=True, text=True,
                          encoding='utf-8', errors='replace')
    if proc.returncode != 0:
        tail = '\n  '.join((proc.stderr or '').strip().splitlines()[-8:])
        raise FFmpegError(f'ffmpeg 抽帧失败:\n  {tail}\n  {FFMPEG_ERR_HINT}')

    frames = sorted(f for f in os.listdir(out_dir) if f.lower().endswith('.jpg'))
    if not frames:
        raise FFmpegError('ffmpeg 未产出任何帧（检查时间段/时长参数）')
    return [os.path.join(out_dir, f) for f in frames]


if __name__ == '__main__':
    import argparse
    ap = argparse.ArgumentParser(description='ffmpeg 探测/抽帧工具')
    sub = ap.add_subparsers(dest='cmd')

    p_probe = sub.add_parser('probe')
    p_probe.add_argument('video')

    p_frames = sub.add_parser('extract')
    p_frames.add_argument('video')
    p_frames.add_argument('out_dir')
    p_frames.add_argument('--start', type=float, default=None)
    p_frames.add_argument('--duration', type=float, default=None)
    p_frames.add_argument('--fps', type=float, default=24.0)
    p_frames.add_argument('--q', type=int, default=7)
    p_frames.add_argument('--crop', default=None,
                          help='w:h:x:y 框选区域')
    p_frames.add_argument('--no-fit', action='store_true')
    args = ap.parse_args()

    if args.cmd == 'probe':
        info = probe_video(args.video)
        print(info)
    elif args.cmd == 'extract':
        crop = None
        if args.crop:
            try:
                w, h, x, y = (int(v) for v in args.crop.split(':'))
                crop = (w, h, x, y)
            except ValueError:
                print('ERROR: --crop 需为 w:h:x:y')
                sys.exit(1)
        files = extract_frames(args.video, args.out_dir, start=args.start,
                               duration=args.duration, fps=args.fps, q=args.q,
                               crop=crop, fit=not args.no_fit)
        print(f"OK: {len(files)} 帧 -> {args.out_dir}")
    else:
        ap.print_help()
