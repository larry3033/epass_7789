# epass 内容编辑工具（上位机）

把视频 / 图片制作成 epass 设备（ESP32-S3 + 142×428 NV3007 屏）SD 卡所需的
**AVI(MJPEG) 动画** 与 **扩列图 friend.raw**，生成后即时预览。

## 安装依赖（一次性）

```bat
pip install -r requirements.txt
```

需要 Python 3.10+（本机 3.14.5 + PySide6 ≥6.10.1 已验证）。**ffmpeg 必须在 PATH 中**
（容器由 ffmpeg 生成，两种输入模式都要用）。

## 启动

- 双击 `launch.bat`，或 `python main.py`

## 功能

### 🎬 动画制作
- **输入**：视频文件（mp4/avi/mkv…）或图片序列目录（.jpg，按文件名排序）
  - 视频模式：ffmpeg 裁切/缩放后重编码为 MJPEG
  - 图片序列模式：`-c:v copy` **无损封装**，图片不重编码（因此 q:v / 起止时间 / 框选不生效，
    图片本身必须已是 142×428 的 baseline JPEG）
- **画面框选**：选择视频后自动加载首帧，鼠标拖拽框选保留区域；点"重置"回到自动裁切
- **参数**：帧率（默认 24）、质量 q:v、起止时间、缩放策略
- **输出**：`<输出目录>/<动画目录名>/loop.avi` 或 `intro.avi`
  - 目录名 = 设备菜单显示名；固件要求 `/sd/<目录名>/loop.avi` 全路径 ≤127 字节（超限会提示）
  - `intro.avi` 播 1 次后切 `loop.avi` 循环；只有 `loop.avi` 则直接循环
- **校验**：生成后按固件解析规则校验（见下表），不合规则删除产出并报错；
  能播但不理想的情况（尺寸不符/含音频等）以 ⚠️ 警告列出

### 🖼 扩列图
- 任意图片 → `friend.raw`（142×428 RGB565 小端，121,552 字节）
- crop（等比裁切）/ stretch（拉伸）两种模式预览对比后生成

### 🔁 raw 还原
- 把 `friend.raw`（或任意 RGB565 小端裸数据）解码还原为图片预览，导出 PNG/JPG/BMP
- 可手动改宽高（默认 142×428）；数据长度与宽高×2 不符时会提示

## SD 卡放置方式

```
SD 卡根目录/
├── 动画1/          ← 目录名 = 菜单显示名
│   ├── loop.avi    必需，循环段
│   └── intro.avi   可选，入场段（播 1 次）
├── 动画2/
│   └── loop.avi
├── friend.raw      扩列图（可选）
└── fonts/
    └── simhei.ttf  中文字体回退（可选）
```

## 文件格式（与固件一致）

容器为标准 RIFF/AVI，视频流 MJPEG。固件解析实现见
`main/video/avi_source_flash.c`（flash 内嵌）与 `avi_source_sd.c`（SD 卡）。

| 项 | 要求 | 违反后果 |
|---|---|---|
| 容器 | RIFF + `'AVI '`，含 `LIST movi` | 设备报 `not RIFF/AVI` / `no movi LIST` |
| 视频编码 | `strf.biCompression == 'MJPG'` | 无法解码 |
| 帧 chunk | `'##dc'` 或 `'##db'`（`'##wb'` 音频被跳过） | 扫不到帧 |
| 帧数据 | **baseline** JPEG（`-pix_fmt yuvj420p`）；progressive 不支持 | esp_new_jpeg 解码失败 |
| 单帧大小 | ≤ 64KB（`AVI_SD_MAX_FRAME`） | SD 源返回 `ESP_ERR_INVALID_SIZE` |
| 帧尺寸 | 全帧一致，建议 142×428 | 不一致会崩缓冲；不等于屏幕则被拉伸 |
| 帧率 | 取自 `avih.dwMicroSecPerFrame`（**不看** strh） | 缺失时固件回退 24fps |
| movi 位置 | 需在文件前 64KB 内 | SD 源找不到 movi |
| 全路径 | `/sd/<目录名>/loop.avi` ≤127 字节 | 路径被截断 |
| friend.raw | 142×428 RGB565 小端，恰 121,552 字节 | 被拒收 |

## 代码结构

```
hosttool/
├── main.py              # 入口
├── core/                # 纯逻辑（无 GUI，可命令行自测）
│   ├── avi_packer.py    # 调 ffmpeg 产出 AVI + 校验（不手写 RIFF）
│   ├── avi_inspect.py   # AVI 解析 / 板载兼容性检查（对齐固件解析逻辑）
│   ├── raw565.py        # friend.raw 转换
│   ├── ffmpeg_tool.py   # ffmpeg 封装（探测/抽帧/滤镜串）
│   └── jpeg.py          # 图片→QImage
└── widgets/             # PySide6 GUI
    ├── anim_tab.py      # 动画制作页
    ├── friend_tab.py    # 扩列图页
    ├── raw_tab.py       # raw 还原页
    ├── crop_selector.py # 画面框选
    ├── preview_canvas.py# 共享预览画布
    └── avi_preview.py   # AVI 预览（帧率取自容器 avih）
```

## 命令行自测（无 GUI）

```bat
python -m core.avi_packer video <in.mp4> <out.avi> --fps 24 --q 7 [--duration 3]
python -m core.avi_packer frames <帧目录> <out.avi> --fps 24
python -m core.avi_inspect <out.avi> ...        REM 校验，不合规退出码非 0
python -m core.raw565 <in.png> <out.raw>
```

## 后续开发（不在当前版本）
- 视频编辑器：多段剪辑、拼接、转场、时间线
- SD 卡一键烧卡 / 目录管理
- 扩列图多图布局
