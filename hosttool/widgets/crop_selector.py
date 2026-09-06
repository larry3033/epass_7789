"""
画面框选 widget：视频首帧上的可交互裁切框 + 142×428 实时预览。

交互
  - 框内拖动      移动选框
  - 8 个手柄拖动  缩放选框
  - 框外拖动      重新画框
  - 滚轮          以中心为基准放大/缩小选框
  - 方向键        微调位置（Shift 加速 10×；需先点一下画面取得焦点）

等比 / 变形
  设备输出恒为 142×428，ffmpeg 实际执行 `crop=w:h:x:y,scale=142:428`。
  因此"不变形"等价于**把选框锁定在 142:428 比例**——scale 只是纯缩放；
  解锁后任意比例的选框会在 scale 时被拉伸，右侧预览会如实呈现这个变形。

坐标
  选框 `_box` 始终存**源视频像素坐标**，与控件尺寸无关，所以窗口缩放、
  重新布局都不会让选框漂移。显示坐标仅在绘制/命中测试时换算。
"""
import os
import sys

from PySide6.QtCore import Qt, Signal, QRect, QPoint, QSize
from PySide6.QtGui import QImage, QPainter, QPen, QColor, QBrush
from PySide6.QtWidgets import (QWidget, QVBoxLayout, QPushButton, QHBoxLayout,
                               QLabel, QRadioButton, QButtonGroup, QSizePolicy)

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from core.ffmpeg_tool import TARGET_W, TARGET_H
from widgets.preview_canvas import PreviewCanvas

TARGET_ASPECT = TARGET_W / TARGET_H   # 142/428 ≈ 0.3318（宽/高）

MIN_BOX_PX = 16      # 选框最小边（源像素）
PAD = 4              # 画布内边距
HANDLE_PX = 9        # 手柄命中/绘制尺寸（显示像素）
WHEEL_STEP = 1.08    # 滚轮每档缩放系数

# 手柄名 -> (相对 x 权重, 相对 y 权重)，0=左/上 0.5=中 1=右/下
HANDLES = {
    'nw': (0.0, 0.0), 'n': (0.5, 0.0), 'ne': (1.0, 0.0),
    'w':  (0.0, 0.5),                  'e':  (1.0, 0.5),
    'sw': (0.0, 1.0), 's': (0.5, 1.0), 'se': (1.0, 1.0),
}
_CURSORS = {
    'nw': Qt.CursorShape.SizeFDiagCursor, 'se': Qt.CursorShape.SizeFDiagCursor,
    'ne': Qt.CursorShape.SizeBDiagCursor, 'sw': Qt.CursorShape.SizeBDiagCursor,
    'n':  Qt.CursorShape.SizeVerCursor,   's':  Qt.CursorShape.SizeVerCursor,
    'w':  Qt.CursorShape.SizeHorCursor,   'e':  Qt.CursorShape.SizeHorCursor,
}


class CropSelector(QWidget):
    cropChanged = Signal(object)  # None 或 (w, h, x, y) 源像素

    def __init__(self, parent=None):
        super().__init__(parent)
        self._src_w = 0
        self._src_h = 0

        lay = QVBoxLayout(self)
        lay.setContentsMargins(0, 0, 0, 0)
        lay.setSpacing(4)

        self.info_lbl = QLabel('选择视频后加载首帧，可拖动/缩放选框')
        self.info_lbl.setStyleSheet('color:#888;')
        lay.addWidget(self.info_lbl)

        # ---- 画面 + 实时预览并排 ----
        mid = QHBoxLayout()
        mid.setSpacing(8)

        self.canvas = _Canvas(self)
        self.canvas.setMinimumSize(200, 220)
        self.canvas.setStyleSheet('background:#202020; border:1px solid #444;')
        mid.addWidget(self.canvas, 3)

        prev_col = QVBoxLayout()
        prev_col.setSpacing(2)
        prev_title = QLabel(f'实时预览 {TARGET_W}×{TARGET_H}')
        prev_title.setStyleSheet('color:#aaa; font-size:11px;')
        prev_title.setAlignment(Qt.AlignmentFlag.AlignHCenter)
        prev_col.addWidget(prev_title)
        self.live = PreviewCanvas(self, placeholder='等待首帧')
        self.live.setMinimumWidth(76)
        self.live.setSizePolicy(QSizePolicy.Policy.Preferred,
                                QSizePolicy.Policy.Expanding)
        prev_col.addWidget(self.live, 1)
        self.distort_lbl = QLabel('')
        self.distort_lbl.setStyleSheet('color:#888; font-size:11px;')
        self.distort_lbl.setAlignment(Qt.AlignmentFlag.AlignHCenter)
        self.distort_lbl.setWordWrap(True)
        prev_col.addWidget(self.distort_lbl)
        mid.addLayout(prev_col, 1)

        lay.addLayout(mid)

        # ---- 等比 / 变形 + 重置 ----
        row = QHBoxLayout()
        self.rb_lock = QRadioButton(f'等比（锁定 {TARGET_W}:{TARGET_H}，不变形）')
        self.rb_free = QRadioButton('自由框选（拉伸变形）')
        self.rb_lock.setChecked(True)
        self.rb_lock.setToolTip('选框比例锁死为屏幕比例，画面不会被拉伸')
        self.rb_free.setToolTip('选框任意比例，缩放到 142×428 时会变形')
        grp = QButtonGroup(self)
        grp.addButton(self.rb_lock)
        grp.addButton(self.rb_free)
        self.rb_lock.toggled.connect(self._on_lock_toggled)
        row.addWidget(self.rb_lock)
        row.addWidget(self.rb_free)
        row.addStretch(1)
        self.reset_btn = QPushButton('重置（居中铺满）')
        self.reset_btn.setEnabled(False)
        self.reset_btn.clicked.connect(self.reset_crop)
        row.addWidget(self.reset_btn)
        lay.addLayout(row)

        self.canvas.boxChanged.connect(self._on_box_changed)

    # ---- 数据 ----
    def set_frame(self, qimage: QImage, src_w: int, src_h: int,
                  keep_box: bool = False):
        """
        设置框选用的画面与源视频像素尺寸。

        keep_box=True 且源尺寸未变时保留当前选框（用于「开始时间」变化后换帧，
        不能把用户已经框好的区域重置掉）；否则初始化为居中铺满。
        """
        src_w = src_w or qimage.width()
        src_h = src_h or qimage.height()
        prev = None
        if keep_box and (src_w, src_h) == (self._src_w, self._src_h):
            prev = self.canvas.box()

        self._src_w = src_w
        self._src_h = src_h
        self.reset_btn.setEnabled(True)
        self.canvas.set_frame(qimage, src_w, src_h,
                              locked=self.rb_lock.isChecked())
        self.canvas.set_box(prev if prev is not None else self._auto_box())

    def reset_crop(self):
        """回到居中铺满（与 ffmpeg 自动裁切结果一致）。"""
        if self._src_w:
            self.canvas.set_box(self._auto_box())

    # 兼容旧接口名
    clear_crop = reset_crop

    def _auto_box(self) -> QRect:
        """居中、按屏幕比例铺满的最大选框（等价于 scale+crop 自动裁切）。"""
        if self._src_w / self._src_h > TARGET_ASPECT:
            h = float(self._src_h)
            w = h * TARGET_ASPECT
        else:
            w = float(self._src_w)
            h = w / TARGET_ASPECT
        return QRect(round((self._src_w - w) / 2), round((self._src_h - h) / 2),
                     round(w), round(h))

    def get_crop(self):
        """返回源像素 (w, h, x, y)；无首帧/无选框时 None（交给 ffmpeg 自动裁切）。"""
        box = self.canvas.box()
        if box is None or self._src_w == 0:
            return None
        x = max(0, min(box.x(), self._src_w - 1))
        y = max(0, min(box.y(), self._src_h - 1))
        w = max(1, min(box.width(), self._src_w - x))
        h = max(1, min(box.height(), self._src_h - y))
        if w < MIN_BOX_PX or h < MIN_BOX_PX:
            return None
        return (w, h, x, y)

    def _on_lock_toggled(self, locked: bool):
        self.canvas.set_locked(locked)
        if locked:
            # 切回等比时把当前框就地矫正为 142:428（保持中心）
            self.canvas.enforce_aspect()

    def _on_box_changed(self, box):
        """选框每次变化（含拖拽中）都刷新预览与提示。"""
        c = self.get_crop()
        if c is None:
            self.live.clear()
            self.distort_lbl.setText('')
            self.info_lbl.setText(f'源 {self._src_w}×{self._src_h}')
            self.cropChanged.emit(None)
            return

        w, h, x, y = c
        self.info_lbl.setText(
            f'源 {self._src_w}×{self._src_h}　选框 {w}×{h} @({x},{y})')
        self.live.set_qimage(self.canvas.render_result(w, h, x, y))
        self.distort_lbl.setText(self._distort_text(w, h))
        self.cropChanged.emit(c)

    def _distort_text(self, w: int, h: int) -> str:
        """选框比例与屏幕比例的偏差描述。"""
        a = w / h
        ratio = a / TARGET_ASPECT
        if abs(ratio - 1.0) < 0.005:
            return '✓ 无变形'
        if ratio > 1:
            return f'⚠️ 横向压缩 {ratio:.2f}×\n（选框比屏幕宽）'
        return f'⚠️ 横向拉伸 {1/ratio:.2f}×\n（选框比屏幕窄）'


class _Canvas(QWidget):
    """自绘画布：首帧 + 可拖动/缩放的裁切框（框外压暗）。"""

    boxChanged = Signal(object)   # QRect（源像素）或 None

    def __init__(self, parent=None):
        super().__init__(parent)
        self._image: QImage | None = None
        self._src_w = 0
        self._src_h = 0
        self._box: QRect | None = None
        self._locked = True

        self._mode = None          # None | 'new' | 'move' | 'resize'
        self._handle = None
        self._press_src = None     # 按下时的源坐标
        self._press_box = None     # 按下时的选框快照

        self.setMouseTracking(True)
        self.setFocusPolicy(Qt.FocusPolicy.ClickFocus)

    # ---- 状态 ----
    def set_frame(self, qimage, src_w, src_h, locked=True):
        self._image = qimage
        self._src_w = src_w
        self._src_h = src_h
        self._locked = locked
        self._box = None
        self.update()

    def set_locked(self, locked: bool):
        self._locked = locked

    def box(self):
        return self._box

    def set_box(self, box, emit=True):
        self._box = box
        self.update()
        if emit:
            self.boxChanged.emit(self._box)

    def enforce_aspect(self):
        """把当前框按屏幕比例矫正（保持中心），用于切回等比模式。"""
        if self._box is None:
            return
        b = self._box
        cx, cy = b.x() + b.width() / 2, b.y() + b.height() / 2
        # 以面积近似不变的方式取等比尺寸
        w = (b.width() * b.height() * TARGET_ASPECT) ** 0.5
        h = w / TARGET_ASPECT
        self.set_box(self._clamp(cx - w / 2, cy - h / 2, w, h))

    # ---- 坐标换算 ----
    def _image_rect(self) -> QRect:
        if self._image is None:
            return QRect()
        avail = self.rect().adjusted(PAD, PAD, -PAD, -PAD)
        if avail.width() <= 0 or avail.height() <= 0:
            return QRect()
        scale = min(avail.width() / self._image.width(),
                    avail.height() / self._image.height())
        w = round(self._image.width() * scale)
        h = round(self._image.height() * scale)
        return QRect(avail.x() + (avail.width() - w) // 2,
                     avail.y() + (avail.height() - h) // 2, w, h)

    def _src_to_disp(self, r: QRect) -> QRect:
        ir = self._image_rect()
        if ir.isEmpty() or not self._src_w:
            return QRect()
        sx, sy = ir.width() / self._src_w, ir.height() / self._src_h
        return QRect(ir.x() + round(r.x() * sx), ir.y() + round(r.y() * sy),
                     max(1, round(r.width() * sx)), max(1, round(r.height() * sy)))

    def _disp_to_src(self, p: QPoint):
        ir = self._image_rect()
        if ir.isEmpty() or not self._src_w:
            return None
        sx, sy = self._src_w / ir.width(), self._src_h / ir.height()
        return ((p.x() - ir.x()) * sx, (p.y() - ir.y()) * sy)

    def _clamp(self, x, y, w, h) -> QRect:
        """限制尺寸/位置到画面内；等比模式下按比例整体缩小，不破坏宽高比。"""
        min_w, min_h = MIN_BOX_PX, MIN_BOX_PX
        if self._locked:
            min_h = MIN_BOX_PX / TARGET_ASPECT   # 窄边是宽，保证高也够
        w = max(w, min_w)
        h = max(h, min_h)
        if self._locked:
            s = min(1.0, self._src_w / w, self._src_h / h)
            w *= s
            h *= s
        else:
            w = min(w, self._src_w)
            h = min(h, self._src_h)
        x = min(max(x, 0.0), self._src_w - w)
        y = min(max(y, 0.0), self._src_h - h)
        return QRect(round(x), round(y), round(w), round(h))

    # ---- 命中测试 ----
    def _hit_handle(self, pos: QPoint):
        if self._box is None:
            return None
        d = self._src_to_disp(self._box)
        for name, (fx, fy) in HANDLES.items():
            hx = d.x() + fx * d.width()
            hy = d.y() + fy * d.height()
            if abs(pos.x() - hx) <= HANDLE_PX and abs(pos.y() - hy) <= HANDLE_PX:
                return name
        return None

    # ---- 绘制 ----
    def paintEvent(self, event):
        painter = QPainter(self)
        painter.fillRect(self.rect(), QColor('#202020'))
        if self._image is None:
            painter.setPen(QColor('#666'))
            painter.drawText(self.rect(), Qt.AlignmentFlag.AlignCenter,
                             '选择视频后\n加载首帧预览')
            painter.end()
            return

        ir = self._image_rect()
        painter.setRenderHint(QPainter.RenderHint.SmoothPixmapTransform)
        painter.drawImage(ir, self._image)

        if self._box is None:
            painter.end()
            return

        d = self._src_to_disp(self._box)

        # 框外压暗，让保留区域一眼可辨
        shade = QColor(0, 0, 0, 120)
        painter.setPen(Qt.PenStyle.NoPen)
        painter.setBrush(QBrush(shade))
        painter.drawRect(QRect(ir.x(), ir.y(), ir.width(), d.y() - ir.y()))
        painter.drawRect(QRect(ir.x(), d.y() + d.height(), ir.width(),
                               ir.y() + ir.height() - (d.y() + d.height())))
        painter.drawRect(QRect(ir.x(), d.y(), d.x() - ir.x(), d.height()))
        painter.drawRect(QRect(d.x() + d.width(), d.y(),
                               ir.x() + ir.width() - (d.x() + d.width()), d.height()))

        # 三分线（构图辅助）
        painter.setBrush(Qt.BrushStyle.NoBrush)
        painter.setPen(QPen(QColor(255, 255, 255, 60), 1))
        for i in (1, 2):
            gx = d.x() + d.width() * i / 3
            gy = d.y() + d.height() * i / 3
            painter.drawLine(round(gx), d.y(), round(gx), d.y() + d.height())
            painter.drawLine(d.x(), round(gy), d.x() + d.width(), round(gy))

        # 选框
        painter.setPen(QPen(QColor(0, 230, 118), 2))
        painter.drawRect(d)

        # 手柄
        painter.setPen(QPen(QColor(20, 20, 20), 1))
        painter.setBrush(QBrush(QColor(0, 230, 118)))
        half = HANDLE_PX // 2
        for fx, fy in HANDLES.values():
            hx = d.x() + fx * d.width()
            hy = d.y() + fy * d.height()
            painter.drawRect(QRect(round(hx) - half, round(hy) - half,
                                   HANDLE_PX, HANDLE_PX))
        painter.end()

    # ---- 鼠标 ----
    def mousePressEvent(self, event):
        if self._image is None or event.button() != Qt.MouseButton.LeftButton:
            return
        pos = event.position().toPoint()
        src = self._disp_to_src(pos)
        if src is None:
            return
        self._press_src = src
        self._press_box = QRect(self._box) if self._box else None

        handle = self._hit_handle(pos)
        if handle:
            self._mode, self._handle = 'resize', handle
        elif self._box and self._src_to_disp(self._box).contains(pos):
            self._mode = 'move'
        else:
            self._mode = 'new'
            self.set_box(self._clamp(src[0], src[1], MIN_BOX_PX,
                                     MIN_BOX_PX / TARGET_ASPECT if self._locked
                                     else MIN_BOX_PX))

    def mouseMoveEvent(self, event):
        pos = event.position().toPoint()

        if self._mode is None:
            # 悬停光标反馈
            h = self._hit_handle(pos)
            if h:
                self.setCursor(_CURSORS[h])
            elif self._box and self._src_to_disp(self._box).contains(pos):
                self.setCursor(Qt.CursorShape.SizeAllCursor)
            else:
                self.setCursor(Qt.CursorShape.CrossCursor)
            return

        src = self._disp_to_src(pos)
        if src is None or self._press_src is None:
            return

        if self._mode == 'move' and self._press_box:
            dx = src[0] - self._press_src[0]
            dy = src[1] - self._press_src[1]
            self.set_box(self._clamp(self._press_box.x() + dx,
                                     self._press_box.y() + dy,
                                     self._press_box.width(),
                                     self._press_box.height()))
        elif self._mode == 'resize' and self._press_box:
            self.set_box(self._resize(self._press_box, self._handle, src))
        elif self._mode == 'new':
            self.set_box(self._resize_from_anchor(self._press_src, src))

    def mouseReleaseEvent(self, event):
        self._mode = None
        self._handle = None
        self._press_src = None
        self._press_box = None

    def wheelEvent(self, event):
        """滚轮以选框中心为基准放大/缩小。"""
        if self._box is None:
            return
        steps = event.angleDelta().y() / 120.0
        if not steps:
            return
        f = WHEEL_STEP ** steps
        b = self._box
        cx, cy = b.x() + b.width() / 2, b.y() + b.height() / 2
        w, h = b.width() * f, b.height() * f
        self.set_box(self._clamp(cx - w / 2, cy - h / 2, w, h))
        event.accept()

    def keyPressEvent(self, event):
        """方向键微调位置（Shift 加速）。"""
        if self._box is None:
            super().keyPressEvent(event)
            return
        step = 10 if event.modifiers() & Qt.KeyboardModifier.ShiftModifier else 1
        dx = dy = 0
        k = event.key()
        if k == Qt.Key.Key_Left:
            dx = -step
        elif k == Qt.Key.Key_Right:
            dx = step
        elif k == Qt.Key.Key_Up:
            dy = -step
        elif k == Qt.Key.Key_Down:
            dy = step
        else:
            super().keyPressEvent(event)
            return
        b = self._box
        self.set_box(self._clamp(b.x() + dx, b.y() + dy, b.width(), b.height()))
        event.accept()

    # ---- 几何 ----
    def _resize_from_anchor(self, anchor, cur) -> QRect:
        """
        从固定角 anchor 拉到 cur（角手柄 / 新建框）。

        等比模式下鼠标位置一般落不到 142:428 的对角线上，需要挑一个等比框。
        这里把 (w, h) **投影到对角线方向 (A, 1)** 上取最近的等比解：
            t = (w·A + h) / (A² + 1)，  w' = t·A,  h' = t
        ⚠️ 别用"取主导边"（if w/h > A: h = w/A else: w = h·A）——那等于总取两个
           候选里较大的那个，纯水平拖角时 h 不变、w 会被 h 反推回原值形成死区，
           而且框外小幅拖动会直接弹成满屏框。
        """
        w = abs(cur[0] - anchor[0])
        h = abs(cur[1] - anchor[1])
        if self._locked:
            t = (w * TARGET_ASPECT + h) / (TARGET_ASPECT ** 2 + 1)
            w, h = t * TARGET_ASPECT, t
        x = anchor[0] if cur[0] >= anchor[0] else anchor[0] - w
        y = anchor[1] if cur[1] >= anchor[1] else anchor[1] - h
        return self._clamp(x, y, w, h)

    def _resize(self, base: QRect, handle: str, cur) -> QRect:
        """按手柄缩放 base。角手柄固定对角，边手柄固定对边。"""
        left, top = float(base.x()), float(base.y())
        right, bottom = left + base.width(), top + base.height()

        if handle in ('nw', 'ne', 'sw', 'se'):
            ax = right if 'w' in handle else left      # 固定的对角 x
            ay = bottom if 'n' in handle else top      # 固定的对角 y
            return self._resize_from_anchor((ax, ay), cur)

        # 边手柄：单边跟随鼠标，等比时另一边由中心对称推导
        if handle in ('n', 's'):
            if handle == 'n':
                top = min(cur[1], bottom - 1)
            else:
                bottom = max(cur[1], top + 1)
            h = bottom - top
            if not self._locked:
                return self._clamp(left, top, right - left, h)
            w = h * TARGET_ASPECT
            cx = left + (right - left) / 2
            return self._clamp(cx - w / 2, top, w, h)

        if handle == 'w':
            left = min(cur[0], right - 1)
        else:
            right = max(cur[0], left + 1)
        w = right - left
        if not self._locked:
            return self._clamp(left, top, w, bottom - top)
        h = w / TARGET_ASPECT
        cy = top + (bottom - top) / 2
        return self._clamp(left, cy - h / 2, w, h)

    # ---- 实时预览渲染 ----
    def render_result(self, w: int, h: int, x: int, y: int):
        """
        按 ffmpeg 的 `crop=w:h:x:y,scale=142:428` 渲染最终画面。

        先裁再**忽略宽高比**缩放到 142×428——这样选框比例不对时，
        预览里会如实出现和设备上一样的拉伸/压缩。
        """
        if self._image is None:
            return None
        # 首帧图尺寸可能与探测到的源尺寸不同，按比例映射
        ix = self._image.width() / self._src_w
        iy = self._image.height() / self._src_h
        sub = self._image.copy(QRect(round(x * ix), round(y * iy),
                                     max(1, round(w * ix)), max(1, round(h * iy))))
        if sub.isNull():
            return None
        return sub.scaled(TARGET_W, TARGET_H,
                          Qt.AspectRatioMode.IgnoreAspectRatio,
                          Qt.TransformationMode.SmoothTransformation)
