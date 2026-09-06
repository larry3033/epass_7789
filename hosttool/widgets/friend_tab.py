"""
扩列图制作页：任意图片 -> 142x428 RGB565 friend.raw。

提供 crop（等比裁切）/ stretch（拉伸）两种模式对比预览。
"""
import os
import sys

from PySide6.QtWidgets import (QWidget, QVBoxLayout, QHBoxLayout, QGridLayout,
                               QPushButton, QLabel, QLineEdit, QFileDialog,
                               QMessageBox, QRadioButton, QButtonGroup,
                               QProgressBar, QFrame)

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from core import raw565
from core.jpeg import pil_to_qimage
from widgets.preview_canvas import PreviewCanvas

PREVIEW_SCALE = 2  # 预览放大倍数（142*2 x 428*2）


class FriendTab(QWidget):
    def __init__(self, parent=None):
        super().__init__(parent)
        self._pil = None
        self._path = None

        root = QHBoxLayout(self)
        root.setSpacing(12)

        # ---------- 左列：控制 ----------
        left = QVBoxLayout()
        left.setSpacing(8)

        pick_row = QHBoxLayout()
        self.src_edit = QLineEdit()
        self.src_edit.setPlaceholderText('选择任意图片（将缩放/裁切到 142×428）')
        self.pick_btn = QPushButton('浏览…')
        self.pick_btn.clicked.connect(self._pick_image)
        pick_row.addWidget(self.src_edit, 1)
        pick_row.addWidget(self.pick_btn)
        left.addLayout(pick_row)

        self.src_info = QLabel('')
        self.src_info.setStyleSheet('color:#888;')
        left.addWidget(self.src_info)

        mode_frame = QFrame()
        mode_frame.setFrameShape(QFrame.Shape.StyledPanel)
        mode_lay = QVBoxLayout(mode_frame)
        mode_lay.setSpacing(4)
        mode_lay.addWidget(QLabel('缩放模式（可切换预览对比）'))
        self.rb_crop = QRadioButton('等比裁切 crop（不畸变，丢边缘）')
        self.rb_stretch = QRadioButton('拉伸 stretch（不丢内容，可能畸变）')
        self.rb_crop.setChecked(True)
        grp = QButtonGroup(self)
        grp.addButton(self.rb_crop)
        grp.addButton(self.rb_stretch)
        self.rb_crop.toggled.connect(self._refresh_preview)
        mode_lay.addWidget(self.rb_crop)
        mode_lay.addWidget(self.rb_stretch)
        left.addWidget(mode_frame)

        out_frame = QFrame()
        out_frame.setFrameShape(QFrame.Shape.StyledPanel)
        out_lay = QGridLayout(out_frame)
        out_lay.setSpacing(6)
        out_dir_row = QHBoxLayout()
        self.out_dir_edit = QLineEdit()
        self.out_dir_edit.setPlaceholderText('输出目录（放 SD 卡根目录）')
        self.out_dir_btn = QPushButton('浏览…')
        self.out_dir_btn.clicked.connect(self._pick_out_dir)
        out_dir_row.addWidget(self.out_dir_edit, 1)
        out_dir_row.addWidget(self.out_dir_btn)
        out_lay.addWidget(QLabel('输出目录'), 0, 0)
        out_lay.addLayout(out_dir_row, 0, 1)
        self.fname_edit = QLineEdit('friend.raw')
        out_lay.addWidget(QLabel('文件名'), 1, 0)
        out_lay.addWidget(self.fname_edit, 1, 1)
        left.addWidget(out_frame)

        btn_row = QHBoxLayout()
        self.gen_btn = QPushButton('生成 friend.raw')
        self.gen_btn.clicked.connect(self._generate)
        self.gen_btn.setMinimumHeight(34)
        self.progress = QProgressBar()
        self.progress.setRange(0, 100)
        self.progress.setValue(0)
        btn_row.addWidget(self.gen_btn)
        btn_row.addWidget(self.progress, 1)
        left.addLayout(btn_row)

        self.status_lbl = QLabel('')
        self.status_lbl.setStyleSheet('color:#4c4;')
        self.status_lbl.setWordWrap(True)
        left.addWidget(self.status_lbl)
        left.addStretch(1)

        root.addLayout(left, 2)

        # ---------- 右列：预览 ----------
        right = QVBoxLayout()
        right.addWidget(QLabel('目标效果预览（142×428 放大显示）'))
        self.preview_canvas = PreviewCanvas(
            self, placeholder='选择图片后显示目标效果')
        self.preview_canvas.setMinimumSize(PREVIEW_SCALE * 142, PREVIEW_SCALE * 100)
        right.addWidget(self.preview_canvas, 1)
        root.addLayout(right, 3)

    # ---- 选择 ----
    def _pick_image(self):
        path, _ = QFileDialog.getOpenFileName(
            self, '选择图片', '',
            '图片 (*.png *.jpg *.jpeg *.bmp *.gif);;所有文件 (*)')
        if not path:
            return
        self.src_edit.setText(path)
        self._load_image(path)

    def _load_image(self, path: str):
        from PIL import Image
        try:
            img = Image.open(path)
            img.load()
        except Exception as e:
            QMessageBox.warning(self, '打开失败', str(e))
            return
        self._path = path
        self._pil = img
        self.src_info.setText(f'原始 {img.width}×{img.height}')
        self._refresh_preview()

    def _pick_out_dir(self):
        d = QFileDialog.getExistingDirectory(self, '选择输出目录')
        if d:
            self.out_dir_edit.setText(d)

    # ---- 预览 ----
    def _refresh_preview(self, *_):
        if self._pil is None:
            return
        mode = 'crop' if self.rb_crop.isChecked() else 'stretch'
        prepared = raw565._prepare_image(self._pil, mode)
        self.preview_canvas.set_qimage(pil_to_qimage(prepared))

    # ---- 生成 ----
    def _generate(self):
        if self._pil is None:
            QMessageBox.warning(self, '提示', '请先选择图片')
            return
        out_dir = self.out_dir_edit.text().strip()
        if not out_dir:
            QMessageBox.warning(self, '提示', '请选择输出目录')
            return
        fname = self.fname_edit.text().strip()
        if not fname:
            fname = 'friend.raw'
        mode = 'crop' if self.rb_crop.isChecked() else 'stretch'
        dest = os.path.join(out_dir, fname)
        try:
            written = raw565.image_to_raw565(self._pil, dest, mode)
            ok = written == raw565.RAW_BYTES
            self.progress.setValue(100)
            self.status_lbl.setText(
                f'{"✅" if ok else "⚠️"} 生成 {dest}：{written:,} 字节'
                + ('' if ok else f'（期望 {raw565.RAW_BYTES:,}）'))
            if not ok:
                QMessageBox.warning(self, '警告', '字节数与期望不符，文件可能无效。')
        except Exception as e:
            QMessageBox.critical(self, '生成失败', str(e))
