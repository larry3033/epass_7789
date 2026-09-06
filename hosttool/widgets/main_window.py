"""主窗口：QTabWidget 组装各制作页。"""
import sys
import os

from PySide6.QtWidgets import (QMainWindow, QTabWidget, QWidget, QVBoxLayout,
                               QLabel, QMessageBox)

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

from widgets.anim_tab import AnimTab
from widgets.friend_tab import FriendTab
from widgets.raw_tab import RawTab


class MainWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        self.setWindowTitle('epass 内容编辑工具')
        self.resize(1100, 720)

        tabs = QTabWidget(self)
        self.anim_tab = AnimTab(self)
        self.friend_tab = FriendTab(self)
        self.raw_tab = RawTab(self)
        tabs.addTab(self.anim_tab, '🎬 动画制作')
        tabs.addTab(self.friend_tab, '🖼 扩列图')
        tabs.addTab(self.raw_tab, '🔁 raw 还原')
        self.setCentralWidget(tabs)

        self.statusBar().showMessage(
            '生成的文件放到 SD 卡：<动画目录名>/loop.avi 与根目录 friend.raw')
