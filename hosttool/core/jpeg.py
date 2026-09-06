"""
图像/JPEG/RGB565 -> QImage 辅助（GUI 预览用）。

依赖 PySide6 + Pillow。Pillow 解码 JPEG（含 progressive），QImage 负责缩放显示。
"""
from typing import Optional


def pil_to_qimage(img):
    """PIL RGB 图 -> QImage（RGB888）。返回独立副本，安全长期持有。"""
    from PIL import Image
    from PySide6.QtGui import QImage

    img = img.convert('RGB')
    data = img.tobytes('raw', 'RGB')
    qimg = QImage(data, img.width, img.height, img.width * 3,
                  QImage.Format.Format_RGB888)
    return qimg.copy()


def jpeg_bytes_to_qimage(jpeg_bytes: bytes):
    """JPEG 字节 -> QImage；解码失败返回 None。"""
    from PIL import Image
    import io

    try:
        img = Image.open(io.BytesIO(jpeg_bytes))
        img.load()
        return pil_to_qimage(img)
    except Exception:
        return None


def image_path_to_qimage(path: str):
    """任意图片文件 -> QImage；失败返回 None。"""
    from PIL import Image

    try:
        img = Image.open(path)
        img.load()
        return pil_to_qimage(img)
    except Exception:
        return None


def raw565_to_qimage(data: bytes, w: int = 240, h: int = 320):
    """RGB565 小端裸数据 -> QImage。数据不足返回 None。"""
    from .raw565 import raw565_to_pil

    try:
        img = raw565_to_pil(data, w, h)
        return pil_to_qimage(img)
    except Exception:
        return None
