"""
动画制作页：视频（含画面框选）或图片序列 -> AVI(MJPEG) 容器。

生成逻辑跑在后台线程，避免 UI 冻结；signal 回传进度/结果。
"""
import os
import shutil
import sys
import tempfile
import threading

from PySide6.QtCore import QObject, QTimer, Signal
from PySide6.QtWidgets import (QWidget, QVBoxLayout, QHBoxLayout, QGridLayout,
                               QPushButton, QLabel, QLineEdit, QFileDialog,
                               QSpinBox, QDoubleSpinBox, QComboBox, QProgressBar,
                               QRadioButton, QButtonGroup, QMessageBox, QFrame)

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from core import ffmpeg_tool, avi_packer
from widgets.crop_selector import CropSelector
from widgets.avi_preview import AviPreview

DEFAULT_ANIM_NAME = '动画1'
PATH_LIMIT = avi_packer.PATH_LIMIT  # /sd/<名>/loop.avi 全路径字节上限


class _GenerateWorker(QObject):
    done = Signal(dict)
    failed = Signal(str)
    stage = Signal(str)

    def run(self, params: dict):
        tmp = None
        try:
            tmp = tempfile.mkdtemp(prefix='epass_anim_')
            tmp_out = os.path.join(tmp, '_packed.avi')

            if params['mode'] == 'video':
                self.stage.emit('ffmpeg 编码 AVI（裁切/缩放/MJPEG）…')
                compat = avi_packer.video_to_avi(
                    params['video'], tmp_out,
                    start=params['start'] or None,
                    duration=params['duration'] or None,
                    fps=params['fps'], q=params['q'],
                    crop=params['crop'], fit=not params['crop'])
            else:
                self.stage.emit('封装 JPEG 序列为 AVI（无损，不重编码）…')
                compat = avi_packer.frames_to_avi(
                    params['frames_dir'], tmp_out, fps=params['fps'])

            dest_dir = os.path.join(params['output_dir'], params['anim_name'])
            os.makedirs(dest_dir, exist_ok=True)
            dest = os.path.join(dest_dir, params['file_name'])
            shutil.copyfile(tmp_out, dest)

            parsed = compat['parsed']
            self.done.emit({
                'dest': dest,
                'frames': len(parsed['frames']),
                'total_bytes': parsed['size'],
                'device_fps': parsed['device_fps'],
                'compat': compat['info'],
                'warnings': compat['warnings'],
            })
        except Exception as e:  # noqa: BLE001
            self.failed.emit(str(e))
        finally:
            if tmp and os.path.isdir(tmp):
                shutil.rmtree(tmp, ignore_errors=True)


class AnimTab(QWidget):
    firstFrameReady = Signal(object, bool, int)   # (QImage, keep_box, req_id)
    firstFrameError = Signal(str)

    _Q_TIP = ('mjpeg 量化（1 最好文件大，31 最差文件小）。'
              '若提示单帧超 64KB，调大此值')

    def __init__(self, parent=None):
        super().__init__(parent)
        self._first_frame_path = None
        self._video_probe = None
        self._busy = False
        self._frame_req = 0            # 抽帧请求序号，用于丢弃乱序返回的旧结果
        self.firstFrameReady.connect(self.setFirstFrame)
        self.firstFrameError.connect(self.setFirstFrameError)

        # 「开始(秒)」防抖：连续调节时只在停手 300ms 后抽一帧
        self._frame_timer = QTimer(self)
        self._frame_timer.setSingleShot(True)
        self._frame_timer.timeout.connect(self._reload_crop_frame)

        root = QHBoxLayout(self)
        root.setSpacing(12)

        # ---------- 左列：输入 + 参数 + 框选 ----------
        left = QVBoxLayout()
        left.setSpacing(8)

        # 输入类型
        type_row = QHBoxLayout()
        self.rb_video = QRadioButton('视频文件')
        self.rb_images = QRadioButton('图片序列目录')
        self.rb_video.setChecked(True)
        group = QButtonGroup(self)
        group.addButton(self.rb_video)
        group.addButton(self.rb_images)
        self.rb_video.toggled.connect(self._on_mode_toggled)
        type_row.addWidget(self.rb_video)
        type_row.addWidget(self.rb_images)
        type_row.addStretch(1)
        left.addLayout(type_row)

        # 视频选择行
        self.video_row = QHBoxLayout()
        self.video_edit = QLineEdit()
        self.video_edit.setPlaceholderText('选择视频文件（.mp4/.avi 等）')
        self.video_btn = QPushButton('浏览…')
        self.video_btn.clicked.connect(self._pick_video)
        self.video_row.addWidget(self.video_edit, 1)
        self.video_row.addWidget(self.video_btn)
        left.addLayout(self.video_row)

        # 图片序列选择行（默认隐藏）
        self.images_row = QHBoxLayout()
        self.images_edit = QLineEdit()
        self.images_edit.setPlaceholderText('选择含 .jpg 帧的目录（需零填充命名）')
        self.images_btn = QPushButton('浏览…')
        self.images_btn.clicked.connect(self._pick_images_dir)
        self.images_row.addWidget(self.images_edit, 1)
        self.images_row.addWidget(self.images_btn)
        self.images_row.itemAt(0).widget().setVisible(False)
        self.images_row.itemAt(1).widget().setVisible(False)
        left.addLayout(self.images_row)

        # 视频信息
        self.src_info = QLabel('')
        self.src_info.setStyleSheet('color:#888;')
        left.addWidget(self.src_info)

        # 画面框选（含 142×428 实时预览）
        self.crop_selector = CropSelector(self)
        self.crop_selector.setMinimumHeight(300)
        left.addWidget(self.crop_selector, 1)

        # 参数网格
        grid = QGridLayout()
        grid.setSpacing(6)
        self.fps_spin = QDoubleSpinBox()
        self.fps_spin.setRange(1, 60)
        self.fps_spin.setValue(24)
        self.fps_spin.setSingleStep(1)
        self.q_spin = QSpinBox()
        self.q_spin.setRange(1, 31)
        self.q_spin.setValue(7)
        self.q_spin.setToolTip(self._Q_TIP)
        self.start_spin = QDoubleSpinBox()
        self.start_spin.setRange(0, 99999)
        self.start_spin.setValue(0)
        self.start_spin.setSingleStep(0.5)
        self.start_spin.setDecimals(1)
        self.start_spin.setToolTip('框选画面会跟着跳到这一时刻，避免拿第 0 帧框后面的内容')
        self.start_spin.valueChanged.connect(self._on_start_changed)
        self.dur_spin = QDoubleSpinBox()
        self.dur_spin.setRange(0, 99999)
        self.dur_spin.setValue(0)
        self.dur_spin.setSingleStep(0.5)
        self.dur_spin.setDecimals(1)
        self.dur_spin.setToolTip('0 = 到视频结尾')
        grid.addWidget(QLabel('帧率 fps'), 0, 0)
        grid.addWidget(self.fps_spin, 0, 1)
        grid.addWidget(QLabel('质量 q:v'), 0, 2)
        grid.addWidget(self.q_spin, 0, 3)
        grid.addWidget(QLabel('开始(秒)'), 1, 0)
        grid.addWidget(self.start_spin, 1, 1)
        grid.addWidget(QLabel('时长(秒)'), 1, 2)
        grid.addWidget(self.dur_spin, 1, 3)
        left.addLayout(grid)

        # 输出设置
        out_frame = QFrame()
        out_frame.setFrameShape(QFrame.Shape.StyledPanel)
        out_lay = QGridLayout(out_frame)
        out_lay.setSpacing(6)

        out_dir_row = QHBoxLayout()
        self.out_dir_edit = QLineEdit()
        self.out_dir_edit.setPlaceholderText('输出目录（可指向 SD 卡盘符，如 E:\\)')
        self.out_dir_btn = QPushButton('浏览…')
        self.out_dir_btn.clicked.connect(self._pick_out_dir)
        out_dir_row.addWidget(self.out_dir_edit, 1)
        out_dir_row.addWidget(self.out_dir_btn)
        out_lay.addWidget(QLabel('输出目录'), 0, 0)
        out_lay.addLayout(out_dir_row, 0, 1)

        self.anim_name_edit = QLineEdit(DEFAULT_ANIM_NAME)
        self.anim_name_edit.setToolTip('目录名 = 菜单显示名；/sd/<名>/loop.avi 全路径需 ≤127 字节')
        self.anim_name_edit.textChanged.connect(self._update_dest_preview)
        out_lay.addWidget(QLabel('动画目录名'), 1, 0)
        out_lay.addWidget(self.anim_name_edit, 1, 1)

        self.file_type = QComboBox()
        self.file_type.addItem('loop.avi（循环动画）', avi_packer.LOOP_NAME)
        self.file_type.addItem('intro.avi（入场动画，播 1 次后切 loop）',
                               avi_packer.INTRO_NAME)
        self.file_type.currentIndexChanged.connect(self._update_dest_preview)
        out_lay.addWidget(QLabel('文件类型'), 2, 0)
        out_lay.addWidget(self.file_type, 2, 1)
        left.addWidget(out_frame)

        # 目标路径预览
        self.dest_preview = QLabel('')
        self.dest_preview.setStyleSheet('color:#777;')
        self.dest_preview.setWordWrap(True)
        left.addWidget(self.dest_preview)

        # 生成按钮 + 进度
        btn_row = QHBoxLayout()
        self.gen_btn = QPushButton('生成动画')
        self.gen_btn.clicked.connect(self._generate)
        self.gen_btn.setMinimumHeight(34)
        self.progress = QProgressBar()
        self.progress.setRange(0, 100)
        self.progress.setValue(0)
        self.progress.setTextVisible(True)
        btn_row.addWidget(self.gen_btn)
        btn_row.addWidget(self.progress, 1)
        left.addLayout(btn_row)

        self.status_lbl = QLabel('')
        self.status_lbl.setStyleSheet('color:#4c4;')
        self.status_lbl.setWordWrap(True)
        left.addWidget(self.status_lbl)

        root.addLayout(left, 3)

        # ---------- 右列：预览 ----------
        right = QVBoxLayout()
        preview_title = QLabel('生成结果预览')
        preview_title.setStyleSheet('font-weight:bold; color:#ddd;')
        right.addWidget(preview_title)
        self.preview = AviPreview(self)
        right.addWidget(self.preview, 1)
        root.addLayout(right, 2)

        # worker
        self._worker = _GenerateWorker()
        self._worker.done.connect(self._on_done)
        self._worker.failed.connect(self._on_failed)
        self._worker.stage.connect(self._on_stage)

    # ---- 模式切换 ----
    def _on_mode_toggled(self):
        video_mode = self.rb_video.isChecked()
        for i in range(self.images_row.count()):
            self.images_row.itemAt(i).widget().setVisible(not video_mode)
        for i in range(self.video_row.count()):
            self.video_row.itemAt(i).widget().setVisible(video_mode)
        self.crop_selector.setVisible(video_mode)
        # 图片序列走 -c:v copy 无损封装，不重编码 → q:v / 裁切 / 时间段都不起作用
        for w in (self.q_spin, self.start_spin, self.dur_spin):
            w.setEnabled(video_mode)
        self.q_spin.setToolTip(
            self._Q_TIP if video_mode
            else '图片序列为无损封装（不重编码），质量参数不起作用')

    # ---- 选择 ----
    def _pick_video(self):
        path, _ = QFileDialog.getOpenFileName(
            self, '选择视频', '', '视频 (*.mp4 *.avi *.mkv *.mov *.wmv);;所有文件 (*)')
        if not path:
            return
        self.video_edit.setText(path)
        self._load_video(path)

    def _load_video(self, path: str):
        self._video_probe = ffmpeg_tool.probe_video(path)
        p = self._video_probe
        if not p['has_video']:
            self.src_info.setText('未探测到视频流')
            return
        info = f"源 {p['width']}×{p['height']}"
        if p['fps']:
            info += f"  {p['fps']:.2f}fps"
        if p['duration']:
            info += f"  {p['duration']:.0f}s"
        self.src_info.setText(info)
        if not ffmpeg_tool.find_ffmpeg():
            self.src_info.setText(info + '  （⚠️ ffmpeg 未找到，无法抽帧）')
            return
        self._request_crop_frame(ts=self.start_spin.value(), keep_box=False)

    def _on_start_changed(self, _value: float):
        """「开始(秒)」变化 → 防抖后把框选画面换到该时刻（保留已框区域）。"""
        if not self.rb_video.isChecked():
            return
        if not os.path.isfile(self.video_edit.text().strip()):
            return
        if not ffmpeg_tool.find_ffmpeg():
            return
        self._frame_timer.start(300)   # 连续调节时只在停手后抽一帧

    def _reload_crop_frame(self):
        self._request_crop_frame(ts=self.start_spin.value(), keep_box=True)

    def _request_crop_frame(self, ts: float, keep_box: bool):
        path = self.video_edit.text().strip()
        if not os.path.isfile(path):
            return
        self._frame_req += 1
        req = self._frame_req
        self.status_lbl.setText(f'加载 {ts:.1f}s 处画面…')
        t = threading.Thread(target=self._load_crop_frame,
                             args=(path, ts, keep_box, req), daemon=True)
        t.start()

    def _load_crop_frame(self, path: str, ts: float, keep_box: bool, req: int):
        try:
            # 每个请求独立临时文件，避免并发抽帧互相覆盖
            tmp = os.path.join(tempfile.gettempdir(),
                               f'epass_cropframe_{req}.jpg')
            ffmpeg_tool.extract_first_frame(path, tmp, ts=ts)
            from core.jpeg import image_path_to_qimage
            qimg = image_path_to_qimage(tmp)
            try:
                os.remove(tmp)
            except OSError:
                pass
            if qimg is not None:
                self.firstFrameReady.emit(qimg, keep_box, req)
            else:
                self.firstFrameError.emit('画面解码失败')
        except Exception as e:
            self.firstFrameError.emit(str(e))

    def setFirstFrame(self, qimg, keep_box: bool = False, req: int = 0):
        # 丢弃过期结果：快速拖动「开始」时 ffmpeg 可能乱序返回
        if req and req != self._frame_req:
            return
        p = self._video_probe or {}
        self.crop_selector.set_frame(qimg, p.get('width') or qimg.width(),
                                     p.get('height') or qimg.height(),
                                     keep_box=keep_box)
        self.status_lbl.setText('')

    def setFirstFrameError(self, msg):
        self.status_lbl.setText(f'画面加载失败: {msg}')

    def _pick_images_dir(self):
        d = QFileDialog.getExistingDirectory(self, '选择帧目录')
        if d:
            self.images_edit.setText(d)

    def _pick_out_dir(self):
        d = QFileDialog.getExistingDirectory(self, '选择输出目录')
        if d:
            self.out_dir_edit.setText(d)

    def _update_dest_preview(self, *args):
        out = self.out_dir_edit.text().strip()
        name = self.anim_name_edit.text().strip()
        fname = self.file_type.currentData()
        if not out or not name or not fname:
            self.dest_preview.setText('')
            return
        dest = os.path.join(out, name, fname)
        # 字节长度校验（模拟 /sd/<名>/<fname>）
        on_sd = f'/sd/{name}/{fname}'.encode('utf-8')
        warn = '  ⚠️ 路径超限' if len(on_sd) > PATH_LIMIT else ''
        self.dest_preview.setText(f'将生成: {dest}{warn}')

    # ---- 生成 ----
    def _generate(self):
        if self._busy:
            return
        try:
            params = self._collect_params()
        except ValueError as e:
            QMessageBox.warning(self, '参数错误', str(e))
            return

        self._busy = True
        self.gen_btn.setEnabled(False)
        self.progress.setRange(0, 0)
        self.status_lbl.setText('准备中…')
        t = threading.Thread(target=self._worker.run, args=(params,), daemon=True)
        t.start()

    def _collect_params(self) -> dict:
        mode = 'video' if self.rb_video.isChecked() else 'images'
        q = self.q_spin.value()
        fps = self.fps_spin.value()

        if mode == 'video':
            video = self.video_edit.text().strip()
            if not os.path.isfile(video):
                raise ValueError('请选择有效的视频文件')
            if not ffmpeg_tool.find_ffmpeg():
                raise ValueError('未找到 ffmpeg（需在 PATH 中），无法抽帧。'
                                '可改用图片序列输入。')
            crop = self.crop_selector.get_crop()
            start = self.start_spin.value()
            duration = self.dur_spin.value()
        else:
            frames_dir = self.images_edit.text().strip()
            if not os.path.isdir(frames_dir):
                raise ValueError('请选择有效的图片序列目录')
            jpgs = [f for f in os.listdir(frames_dir) if f.lower().endswith('.jpg')]
            if not jpgs:
                raise ValueError(f'目录中无 .jpg 帧: {frames_dir}')
            video = frames_dir
            crop, start, duration = None, None, None
            # 提示用户图片模式不校验单帧尺寸上限，但打包会校验

        out_dir = self.out_dir_edit.text().strip()
        if not out_dir:
            raise ValueError('请选择输出目录')
        name = self.anim_name_edit.text().strip()
        if not name:
            raise ValueError('请输入动画目录名')
        if name in ('.', '..'):
            raise ValueError('动画目录名非法')
        fname = self.file_type.currentData()
        on_sd = f'/sd/{name}/{fname}'.encode('utf-8')
        if len(on_sd) > PATH_LIMIT:
            raise ValueError(
                f'目录名过长：/sd/{name}/{fname} 共 {len(on_sd)} 字节，'
                f'固件上限 {PATH_LIMIT} 字节。请缩短目录名。')

        return {'mode': mode, 'video': video, 'fps': fps, 'q': q,
                'crop': crop, 'start': start, 'duration': duration,
                'frames_dir': None if mode == 'video' else video,
                'output_dir': out_dir, 'anim_name': name, 'file_name': fname}

    # ---- worker 回调 ----
    def _on_stage(self, msg: str):
        self.status_lbl.setText(msg)

    def _on_done(self, stats: dict):
        self._busy = False
        self.gen_btn.setEnabled(True)
        self.progress.setRange(0, 100)
        self.progress.setValue(100)
        msg = (f"✅ 生成完成：{stats['frames']} 帧, "
               f"{stats['total_bytes']/1024:.0f} KB, 设备按 {stats['device_fps']}fps 播放\n"
               f"{stats['compat']}\n→ {stats['dest']}")
        if stats['warnings']:
            msg += '\n⚠️ ' + '\n⚠️ '.join(stats['warnings'])
        self.status_lbl.setText(msg)
        # 加载预览（帧率由容器 avih 决定，与设备一致）
        self.preview.load(stats['dest'])

    def _on_failed(self, msg: str):
        self._busy = False
        self.gen_btn.setEnabled(True)
        self.progress.setRange(0, 100)
        self.progress.setValue(0)
        self.status_lbl.setText('')
        QMessageBox.critical(self, '生成失败', msg)
