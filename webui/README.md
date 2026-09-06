# epass WebUI

浏览器版内容编辑器，对齐 `hosttool` 和固件格式。所有处理在浏览器本地完成，不上传文件。

## 启动

直接双击 `index.html` 通常即可使用。若浏览器限制本地文件的视频读取，可在项目根目录运行：

```bat
python -m http.server 8000 -d webui
```

然后打开 <http://localhost:8000>。

## 功能

- 动画制作：读取视频或 JPEG/PNG 图片序列，设置帧率、质量、起止时间，预览并导出 `loop.avi` / `intro.avi`。
- 扩列图：图片按等比裁切或拉伸到 240×320，导出 153,600 字节的 `friend.raw`。
- Raw 还原：读取 RGB565 小端裸数据，支持自定义宽高，预览并导出 PNG。

动画由浏览器 JPEG 编码器生成并封装成 RIFF/MJPEG AVI；建议生成后用 `hosttool/core/avi_inspect.py` 或 `scripts/inspect_mjpeg.py` 检查，再放入 SD 卡对应目录。

浏览器视频编码受浏览器实现影响，特别大的视频建议使用桌面版 `hosttool`。当前网页端导出的文件名为 `loop.avi` 或 `intro.avi`，下载后放到 `/sd/<动画名>/`。
