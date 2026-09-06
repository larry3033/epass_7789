"""
AVI(MJPEG) 预览 widget：逐帧解码显示（QTimer 步进，Pillow 解码，smooth 缩放）。

帧率**从容器 avih 读取**，与固件 avi_source_*.c 的取值一致（含整数四舍五入），
这样预览的播放速度就是设备上的实际速度。
"""
import os
import sys

from PySide6.QtCore import Qt, QTimer
from PySide6.QtGui import QPainter, QColor
from PySide6.QtWidgets import (QWidget, QVBoxLayout, QHBoxLayout, QPushButton,
                               QLabel, QSlider)

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from core import avi_inspect

try:
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')
except Exception:
    pass

MAX_LOAD_BYTES = 128 * 1024 * 1024  # 内存加载上限


class AviPreview(QWidget):
    def __init__(self, parent=None):
        super().__init__(parent)
        self._frames: list[bytes] = []
        self._idx = 0
        self._fps = float(avi_inspect.DEFAULT_FPS)
        self._playing = False
        self._last_qimage = None

        lay = QVBoxLayout(self)
        lay.setContentsMargins(0, 0, 0, 0)
        lay.setSpacing(4)

        self.canvas = _PreviewCanvas(self)
        self.canvas.setMinimumSize(142, 214)
        self.canvas.setStyleSheet('background:#151515; border:1px solid #444;')
        lay.addWidget(self.canvas, 1)

        row = QHBoxLayout()
        self.play_btn = QPushButton('▶ 播放')
        self.play_btn.setEnabled(False)
        self.play_btn.clicked.connect(self.toggle)
        self.prev_btn = QPushButton('上一帧')
        self.prev_btn.clicked.connect(lambda: self.seek(self._idx - 1))
        self.next_btn = QPushButton('下一帧')
        self.next_btn.clicked.connect(lambda: self.seek(self._idx + 1))
        self.pos_slider = QSlider(Qt.Orientation.Horizontal)
        self.pos_slider.setRange(0, 0)
        self.pos_slider.sliderMoved.connect(lambda v: self.seek(v, from_slider=True))
        self.status_lbl = QLabel('未加载')
        self.status_lbl.setStyleSheet('color:#888;')
        for w in (self.play_btn, self.prev_btn, self.pos_slider, self.next_btn):
            row.addWidget(w)
        lay.addLayout(row)
        lay.addWidget(self.status_lbl)

        self._timer = QTimer(self)
        self._timer.timeout.connect(self._tick)

    # ---- 加载 ----
    def load(self, path: str) -> bool:
        """加载 AVI 容器（帧率取自容器 avih）。返回是否成功。"""
        try:
            size = os.path.getsize(path)
        except OSError as e:
            self._set_status(f'读取失败: {e}')
            return False
        if size > MAX_LOAD_BYTES:
            self._set_status(f'文件过大 ({size/1024/1024:.0f} MB)，超出预览上限')
            return False

        try:
            frames, info = avi_inspect.read_frames(path)
        except (OSError, ValueError, avi_inspect.AviParseError) as e:
            self._set_status(f'解析失败: {e}')
            return False

        if not frames:
            errs = '; '.join(info['errors']) or '容器内无视频帧'
            self._set_status(f'无法预览: {errs}')
            self._frames = []
            self.play_btn.setEnabled(False)
            self.canvas.set_image(None)
            return False

        self._frames = frames
        self._idx = 0
        self._last_qimage = None
        # 与设备一致：用 avih 取整后的 fps 播放
        self._fps = float(info['device_fps'] or avi_inspect.DEFAULT_FPS)
        self._playing = False
        self._timer.stop()
        self.play_btn.setText('▶ 播放')
        self.play_btn.setEnabled(True)
        self.pos_slider.setRange(0, max(0, len(frames) - 1))
        self.pos_slider.setValue(0)
        self._render()
        return True

    def _decode(self, idx: int):
        from core.jpeg import jpeg_bytes_to_qimage
        return jpeg_bytes_to_qimage(self._frames[idx])

    def _render(self):
        if not self._frames:
            self.canvas.set_image(None)
            return
        q = self._decode(self._idx)
        if q is not None:
            self._last_qimage = q
        self.canvas.set_image(self._last_qimage)
        self.status_lbl.setText(
            f'帧 {self._idx + 1}/{len(self._frames)}  {self._fps:g} fps')
        self.pos_slider.blockSignals(True)
        self.pos_slider.setValue(self._idx)
        self.pos_slider.blockSignals(False)

    # ---- 控制 ----
    def toggle(self):
        if not self._frames:
            return
        self._playing = not self._playing
        self.play_btn.setText('⏸ 暂停' if self._playing else '▶ 播放')
        if self._playing:
            self._timer.start(max(1, int(round(1000 / self._fps))))
        else:
            self._timer.stop()

    def seek(self, idx: int, from_slider=False):
        if not self._frames:
            return
        self._idx = max(0, min(idx, len(self._frames) - 1))
        if not self._playing:
            self._render()

    def _tick(self):
        self._idx += 1
        if self._idx >= len(self._frames):
            self._idx = 0  # 循环
        self._render()

    def _set_status(self, text: str):
        self.status_lbl.setText(text)


class _PreviewCanvas(QWidget):
    """自绘预览画布：smooth 缩放显示当前帧。"""

    def __init__(self, parent=None):
        super().__init__(parent)
        self._image = None

    def set_image(self, qimage):
        self._image = qimage
        self.update()

    def paintEvent(self, event):
        painter = QPainter(self)
        painter.fillRect(self.rect(), QColor('#151515'))
        if self._image is None:
            painter.setPen(QColor('#666'))
            painter.drawText(self.rect(), Qt.AlignmentFlag.AlignCenter,
                             '无预览')
            painter.end()
            return
        avail = self.rect().adjusted(4, 4, -4, -4)
        if avail.width() <= 0 or avail.height() <= 0:
            painter.end()
            return
        scale = min(avail.width() / self._image.width(),
                    avail.height() / self._image.height())
        w = round(self._image.width() * scale)
        h = round(self._image.height() * scale)
        target = self._image.scaled(w, h, Qt.AspectRatioMode.IgnoreAspectRatio,
                                    Qt.TransformationMode.SmoothTransformation)
        painter.drawImage((avail.width() - w) // 2, (avail.height() - h) // 2,
                          target)
        painter.end()
