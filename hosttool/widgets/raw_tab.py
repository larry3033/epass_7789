"""
raw 还原页：RGB565 小端裸数据（friend.raw）解码为图片并导出 PNG/JPG/BMP。

解码逻辑在 core/raw565.raw565_to_pil，本页仅做界面封装。
"""
import os
import sys

from PySide6.QtWidgets import (QWidget, QVBoxLayout, QHBoxLayout, QGridLayout,
                               QPushButton, QLabel, QLineEdit, QFileDialog,
                               QMessageBox, QSpinBox)

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from core import raw565
from core.jpeg import pil_to_qimage
from widgets.preview_canvas import PreviewCanvas

PREVIEW_SCALE = 2  # 142*2 x 428*2


class RawTab(QWidget):
    def __init__(self, parent=None):
        super().__init__(parent)
        self._pil = None
        self._path = None
        self._data = b''

        root = QHBoxLayout(self)
        root.setSpacing(12)

        # ---------- 左列：控制 ----------
        left = QVBoxLayout()
        left.setSpacing(8)

        file_row = QHBoxLayout()
        self.raw_edit = QLineEdit()
        self.raw_edit.setPlaceholderText('选择 .raw 裸数据（RGB565 小端）')
        self.browse_btn = QPushButton('浏览…')
        self.browse_btn.clicked.connect(self._pick_file)
        file_row.addWidget(self.raw_edit, 1)
        file_row.addWidget(self.browse_btn)
        left.addLayout(file_row)

        grid = QGridLayout()
        grid.setSpacing(6)
        self.width_spin = QSpinBox()
        self.width_spin.setRange(1, 8192)
        self.width_spin.setValue(raw565.W)
        self.height_spin = QSpinBox()
        self.height_spin.setRange(1, 8192)
        self.height_spin.setValue(raw565.H)
        self.width_spin.valueChanged.connect(self._reload)
        self.height_spin.valueChanged.connect(self._reload)
        grid.addWidget(QLabel('宽度'), 0, 0)
        grid.addWidget(self.width_spin, 0, 1)
        grid.addWidget(QLabel('高度'), 0, 2)
        grid.addWidget(self.height_spin, 0, 3)
        left.addLayout(grid)

        self.info_lbl = QLabel('')
        self.info_lbl.setStyleSheet('color:#888;')
        self.info_lbl.setWordWrap(True)
        left.addWidget(self.info_lbl)

        self.expected_lbl = QLabel(
            f'friend.raw 为 {raw565.W}×{raw565.H} RGB565，'
            f'即 {raw565.RAW_BYTES:,} 字节。其他尺寸可手动改宽高。')
        self.expected_lbl.setStyleSheet('color:#777;')
        self.expected_lbl.setWordWrap(True)
        left.addWidget(self.expected_lbl)
        left.addStretch(1)

        root.addLayout(left, 2)

        # ---------- 右列：预览 + 导出 ----------
        right = QVBoxLayout()
        right.addWidget(QLabel('解码预览（放大显示）'))
        self.canvas = PreviewCanvas(self, placeholder='选择 .raw 文件后显示解码结果')
        self.canvas.setMinimumSize(PREVIEW_SCALE * 142, PREVIEW_SCALE * 100)
        right.addWidget(self.canvas, 1)

        save_row = QHBoxLayout()
        self.save_btn = QPushButton('💾 导出为图片')
        self.save_btn.setEnabled(False)
        self.save_btn.setMinimumHeight(32)
        self.save_btn.clicked.connect(self._save)
        self.status_lbl = QLabel('')
        self.status_lbl.setStyleSheet('color:#4c4;')
        self.status_lbl.setWordWrap(True)
        save_row.addWidget(self.save_btn)
        save_row.addWidget(self.status_lbl, 1)
        right.addLayout(save_row)
        root.addLayout(right, 3)

    # ---- 选择 ----
    def _pick_file(self):
        path, _ = QFileDialog.getOpenFileName(
            self, '选择 raw 文件', '',
            'raw 数据 (*.raw *.bin);;所有文件 (*)')
        if path:
            self.raw_edit.setText(path)
            self._load(path)

    def _load(self, path: str):
        try:
            with open(path, 'rb') as f:
                data = f.read()
        except OSError as e:
            QMessageBox.warning(self, '读取失败', str(e))
            return
        self._path = path
        self._data = data
        self._reload()

    def _reload(self):
        if not self._data:
            self.canvas.clear()
            self.save_btn.setEnabled(False)
            return
        w = self.width_spin.value()
        h = self.height_spin.value()
        need = w * h * 2
        try:
            self._pil = raw565.raw565_to_pil(self._data, w, h)
        except ValueError as e:
            self.canvas.clear()
            self.save_btn.setEnabled(False)
            self.info_lbl.setText(f'⚠️ {e}')
            self.status_lbl.setText('')
            return
        self.canvas.set_qimage(pil_to_qimage(self._pil))
        self.save_btn.setEnabled(True)
        match = '✅' if len(self._data) == need else '⚠️'
        self.info_lbl.setText(
            f'{os.path.basename(self._path)}：{len(self._data):,} 字节，'
            f'按 {w}×{h} 解码（需 {need:,} 字节）{match}')
        if len(self._data) != need:
            self.status_lbl.setText('数据长度与宽高×2 不符，多余部分已忽略。')

    # ---- 导出 ----
    def _save(self):
        if self._pil is None:
            return
        default = os.path.splitext(os.path.basename(self._path))[0] + '.png'
        path, _ = QFileDialog.getSaveFileName(
            self, '导出图片', default,
            'PNG (*.png);;JPEG (*.jpg *.jpeg);;BMP (*.bmp)')
        if not path:
            return
        try:
            self._pil.save(path)
            self.status_lbl.setText(f'✅ 已导出 {path}')
        except Exception as e:
            QMessageBox.critical(self, '导出失败', str(e))
