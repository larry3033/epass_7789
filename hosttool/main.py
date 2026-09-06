#!/usr/bin/env python3
"""
epass 内容编辑工具（上位机）

用于把视频/图片制作成 epass 设备 SD 卡所需的 MJPEG 动画与 friend.raw 扩列图。

用法:  python main.py   或双击 launch.bat
"""
import os
import sys
import traceback

# 确保从任意 cwd 启动都能 import core/widgets
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from PySide6.QtWidgets import QApplication
from PySide6.QtCore import Qt


def _excepthook(exc_type, exc_value, exc_tb):
    traceback.print_exception(exc_type, exc_value, exc_tb)
    try:
        from PySide6.QtWidgets import QMessageBox
        QMessageBox.critical(None, '未捕获异常',
                             ''.join(traceback.format_exception(exc_type, exc_value, exc_tb)))
    except Exception:
        pass


def main():
    sys.excepthook = _excepthook
    QApplication.setHighDpiScaleFactorRoundingPolicy(
        Qt.HighDpiScaleFactorRoundingPolicy.PassThrough)
    app = QApplication(sys.argv)
    app.setApplicationName('epass Content Tool')
    app.setOrganizationName('epass')

    from widgets.main_window import MainWindow
    win = MainWindow()
    win.show()
    sys.exit(app.exec())


if __name__ == '__main__':
    main()
