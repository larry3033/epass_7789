"""共享预览画布：QImage 居中 smooth 缩放显示。"""
from PySide6.QtCore import Qt
from PySide6.QtGui import QPainter, QColor
from PySide6.QtWidgets import QWidget


class PreviewCanvas(QWidget):
    def __init__(self, parent=None, placeholder='无预览', bg='#151515'):
        super().__init__(parent)
        self._qimage = None
        self._placeholder = placeholder
        self._bg = bg
        self.setStyleSheet(f'background:{bg}; border:1px solid #444;')

    def set_qimage(self, qimage):
        self._qimage = qimage
        self.update()

    def clear(self):
        self._qimage = None
        self.update()

    def paintEvent(self, event):
        painter = QPainter(self)
        painter.fillRect(self.rect(), QColor(self._bg))
        if self._qimage is None:
            painter.setPen(QColor('#666'))
            painter.drawText(self.rect(), Qt.AlignmentFlag.AlignCenter,
                             self._placeholder)
            painter.end()
            return
        avail = self.rect().adjusted(4, 4, -4, -4)
        if avail.width() <= 0 or avail.height() <= 0:
            painter.end()
            return
        scale = min(avail.width() / self._qimage.width(),
                    avail.height() / self._qimage.height())
        w = round(self._qimage.width() * scale)
        h = round(self._qimage.height() * scale)
        scaled = self._qimage.scaled(
            w, h, Qt.AspectRatioMode.IgnoreAspectRatio,
            Qt.TransformationMode.SmoothTransformation)
        painter.drawImage((avail.width() - w) // 2, (avail.height() - h) // 2,
                          scaled)
        painter.end()
