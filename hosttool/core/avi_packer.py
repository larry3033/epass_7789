"""
AVI (RIFF/MJPG) 打包：视频 / 图片序列 -> 固件可播的 .avi。

设计要点：**容器由 ffmpeg 生成，本模块不手写 RIFF**。
原因是固件从 avih 的 dwMicroSecPerFrame 读取帧率
（见 main/video/avi_source_flash.c 的 parse_hdrl），ffmpeg 的 avi muxer
会正确填这个字段，自己拼容器容易写错且没有收益。

两条路径：
    video_to_avi()   视频 -> crop/scale -> mjpeg 重编码 -> avi
    frames_to_avi()  已有 JPEG 序列 -> -c:v copy 无损封装 -> avi
                     （不重编码，保持图片原样，与旧版打包器行为一致）

产出后一律用 avi_inspect.check_compat() 校验，不合规则删除并报错。
"""
import os
import shutil
import subprocess
import sys
import tempfile
from typing import List, Optional, Tuple

from . import avi_inspect
from .ffmpeg_tool import (FFMPEG_ERR_HINT, FFmpegError, TARGET_H, TARGET_W,
                          build_vf, find_ffmpeg)

try:
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')
except Exception:
    pass

# /sd/<动画名>/loop.avi 全路径字节上限（avi_source_sd.c 的 ctx->path[128]）
PATH_LIMIT = 127

LOOP_NAME = 'loop.avi'
INTRO_NAME = 'intro.avi'


class PackError(Exception):
    """打包失败（含板载兼容性校验失败）。"""


def sd_path_bytes(anim_name: str, file_name: str) -> int:
    """返回该动画在 SD 上的全路径字节数（用于 PATH_LIMIT 校验）。"""
    return len(f'/sd/{anim_name}/{file_name}'.encode('utf-8'))


def _run_ffmpeg(cmd: List[str], desc: str):
    try:
        proc = subprocess.run(cmd, capture_output=True, text=True,
                              encoding='utf-8', errors='replace')
    except FileNotFoundError as e:
        raise PackError(f'{desc}：ffmpeg 未找到（不在 PATH）：{e}') from e
    if proc.returncode != 0:
        tail = '\n  '.join((proc.stderr or '').strip().splitlines()[-8:])
        raise PackError(f'{desc} 失败:\n  {tail}\n  {FFMPEG_ERR_HINT}')
    return proc


def _validate(output_path: str, keep_on_fail: bool = False) -> dict:
    """校验产出的 avi；不合规则删除文件并抛 PackError。返回 check_compat 结果。"""
    compat = avi_inspect.check_compat(output_path)
    if not compat['ok']:
        if not keep_on_fail:
            try:
                os.remove(output_path)
            except OSError:
                pass
        raise PackError('板载兼容性校验失败：\n  ' + '\n  '.join(compat['problems']))
    return compat


def video_to_avi(video_path: str, output_path: str,
                 start: Optional[float] = None, duration: Optional[float] = None,
                 fps: float = 24.0, q: int = 7,
                 crop: Optional[Tuple[int, int, int, int]] = None,
                 fit: bool = True) -> dict:
    """
    视频 -> AVI(MJPEG)，一次 ffmpeg 调用完成裁切/缩放/编码/封装。

    crop=(w,h,x,y) 按框选区域裁切后缩放；fit=True 且无 crop 时等比缩放居中裁切。
    q 为 mjpeg 量化参数 1..31（越小质量越高、单帧越大）。
    返回 avi_inspect.check_compat() 的结果 dict。
    """
    if not find_ffmpeg():
        raise PackError('未找到 ffmpeg（需在 PATH 中），无法生成动画')
    if not os.path.isfile(video_path):
        raise PackError(f'视频文件不存在: {video_path}')

    ffmpeg = find_ffmpeg()
    cmd = [ffmpeg, '-y']
    if start:
        cmd += ['-ss', f'{start:.3f}']        # 放 -i 之前 = 快速定位
    if duration:
        cmd += ['-t', f'{duration:.3f}']
    cmd += ['-i', video_path,
            '-vf', build_vf(crop, fit),
            '-r', f'{fps:g}',
            '-c:v', 'mjpeg',
            '-q:v', str(q),
            '-pix_fmt', 'yuvj420p',   # baseline JPEG 色彩（esp_new_jpeg 不支持 progressive）
            '-an',                    # 去音频：固件跳过 '##wb' chunk，留着纯浪费空间
            '-f', 'avi',
            output_path]
    _run_ffmpeg(cmd, 'ffmpeg 编码 AVI')

    if not os.path.isfile(output_path) or os.path.getsize(output_path) == 0:
        raise PackError('ffmpeg 未产出有效文件（检查开始时间/时长参数）')
    return _validate(output_path)


def _stage_sequence(frames_dir: str, work_dir: str) -> Tuple[str, int]:
    """
    把目录内 .jpg 按名称排序复制成连续命名 f_%05d.jpg（ffmpeg image2 需要
    printf 式序列；原文件名可以是任意排序命名，与旧版打包器行为一致）。

    返回 (输入 pattern, 帧数)。
    """
    files = sorted(f for f in os.listdir(frames_dir) if f.lower().endswith('.jpg'))
    if not files:
        raise PackError(f'没有找到 .jpg 帧文件: {frames_dir}')

    for i, name in enumerate(files):
        shutil.copyfile(os.path.join(frames_dir, name),
                        os.path.join(work_dir, f'f_{i:05d}.jpg'))
    return os.path.join(work_dir, 'f_%05d.jpg'), len(files)


def frames_to_avi(frames_dir: str, output_path: str, fps: float = 24.0) -> dict:
    """
    已有 JPEG 序列 -> AVI(MJPEG)，用 -c:v copy 无损封装（不重编码）。

    帧按文件名排序。图片本身的尺寸/质量原样保留，因此若图片不是 240×320
    或单帧超 64KB，会在 check_compat 阶段被拦下并提示。
    """
    if not find_ffmpeg():
        raise PackError('未找到 ffmpeg（需在 PATH 中），无法封装动画')
    if not os.path.isdir(frames_dir):
        raise PackError(f'帧目录不存在: {frames_dir}')

    ffmpeg = find_ffmpeg()
    work = tempfile.mkdtemp(prefix='epass_seq_')
    try:
        pattern, count = _stage_sequence(frames_dir, work)
        cmd = [ffmpeg, '-y',
               '-f', 'image2',
               '-framerate', f'{fps:g}',
               '-i', pattern,
               '-c:v', 'copy',     # 直接把 JPEG 码流塞进 movi，不重编码
               '-an',
               '-f', 'avi',
               output_path]
        _run_ffmpeg(cmd, f'ffmpeg 封装 {count} 帧为 AVI')
    finally:
        shutil.rmtree(work, ignore_errors=True)

    if not os.path.isfile(output_path) or os.path.getsize(output_path) == 0:
        raise PackError('ffmpeg 未产出有效文件')
    return _validate(output_path)


if __name__ == '__main__':
    import argparse
    ap = argparse.ArgumentParser(
        description='生成固件可播的 AVI(MJPEG) 动画')
    sub = ap.add_subparsers(dest='cmd', required=True)

    p_v = sub.add_parser('video', help='视频 -> avi')
    p_v.add_argument('video')
    p_v.add_argument('output')
    p_v.add_argument('--start', type=float, default=None)
    p_v.add_argument('--duration', type=float, default=None)
    p_v.add_argument('--fps', type=float, default=24.0)
    p_v.add_argument('--q', type=int, default=7, help='mjpeg 量化 1..31')
    p_v.add_argument('--crop', default=None, help='w:h:x:y 裁切区域')
    p_v.add_argument('--no-fit', action='store_true',
                     help='不等比缩放，直接拉伸到 %dx%d' % (TARGET_W, TARGET_H))

    p_f = sub.add_parser('frames', help='JPEG 序列目录 -> avi（无损封装）')
    p_f.add_argument('frames_dir')
    p_f.add_argument('output')
    p_f.add_argument('--fps', type=float, default=24.0)

    args = ap.parse_args()
    try:
        if args.cmd == 'video':
            crop = None
            if args.crop:
                try:
                    w, h, x, y = (int(v) for v in args.crop.split(':'))
                    crop = (w, h, x, y)
                except ValueError:
                    print('ERROR: --crop 需为 w:h:x:y')
                    sys.exit(1)
            c = video_to_avi(args.video, args.output, start=args.start,
                             duration=args.duration, fps=args.fps, q=args.q,
                             crop=crop, fit=not args.no_fit)
        else:
            c = frames_to_avi(args.frames_dir, args.output, fps=args.fps)
    except (PackError, FFmpegError) as e:
        print(f'ERROR: {e}')
        sys.exit(1)
    print(f"OK: {c['info']} -> {args.output}")
    for w in c['warnings']:
        print(f'  ! {w}')
