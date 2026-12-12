# ArknightsEpass（电子通行证 epass）

一个基于 **ESP32-S3** 的可穿戴电子通行证徽章：**NV3007 142×428 竖屏** 播放 MJPEG 动画，
内置「扩列」WiFi 近场发现、「碰一碰」WiFi 文件交换与「手机同步」（WiFi 热点内容管理），
UI 采用 **LVGL v9** 全中文界面。

- 屏幕：NV3007（142×428，SPI 80MHz，RGB565 双缓冲）
- MCU：ESP32-S3，16MB Flash，8MB Octal PSRAM
- 框架：ESP-IDF 6.0.2 / LVGL 9.5 / esp_lvgl_port / esp_new_jpeg
- 交互：单 ADC 引脚分压四键（上 / 下 / 确认 / 返回），短按即菜单

---

## ✨ 功能

| 功能 | 说明 |
|------|------|
| 🎬 MJPEG 动画播放 | 固件内嵌 2 段动画（入场播 1 次 → 循环播），SD 卡每个目录即一个动画（`loop.mjpeg` + 可选 `intro.mjpeg`），动画列表页切换 |
| 📡 扩列（近场发现） | WiFi APSTA：每台设备开 `epass-<设备名>` 开放热点并周期扫描，RSSI 分级（贴身/很近/附近/较远），顶部显示指示器（圆点 / 箭头 + 颜色），可设距离阈值 |
| 🤝 碰一碰（文件交换） | 发起方通过 WiFi 将自己的扩列图 `friend.raw` + `meta.json` 单向推送到对方 SD 卡 `/sd/download/<设备名>/` |
| 📱 手机同步 | 设备开 `epass-<设备名>` 热点，手机连接后经 **HTTP :80（基础地址固定 `http://192.168.4.1`）** 上传动画、更换扩列图、修改设备名/简介；配套 Flutter 客户端（`flutter/`） |
| 🔋 电池 | 顶部 canvas 自绘电池图标；充电显示「开始电力运输」动画框，低电（<5%）显示红色「电力不足」闪烁框 |
| ⚙️ 设置 | 亮度（1-100% 连续调节，调光子页 UP/DOWN，低亮度细步进）、扩列开关/指示器样式/颜色、调试开关（性能监控/动画名/内存），NVS 持久化 |
| ℹ️ 设备信息 | 芯片型号/修订版/内核数、芯片唯一 ID（eFuse MAC）、Flash/PSRAM 容量、CPU 频率、固件/IDF 版本、剩余内存 |
| 🔤 中文字体 | 固件内嵌子集字库（16/24px，压缩位图），SD 卡 `fonts/simhei.ttf` 作为全字库回退（Tiny TTF 按需渲染，缓存 128 字形） |

菜单结构：`动画列表 / 设置 / 手机同步 / 扩列 / 扩列图 / 碰一碰 / 设备信息`。

---

## 🔌 硬件

### 引脚分配

| 外设 | 引脚 |
|------|------|
| LCD SPI | SCK=39, MOSI=38, CS=42, DC=40, RST=41, BL(背光)=3 |
| SD 卡 (SDMMC 4-bit) | CLK=11, CMD=10, D0=12, D1=13, D2=46, D3=9 |
| ADC 按键 | GPIO1（ADC1_CH0），68K 上拉 + 10/20/30/40K 分压对应 上/下/确认/返回 |
| 电池采样 | GPIO4（ADC1_CH3），2×68K 分压（Vbat = Vadc × 2） |

### 按键原理

单引脚 ADC 分压四键：10K=上(≈525)、20K=下(≈931)、30K=确认(≈1253)、40K=返回(≈1516)，
无按键(≈4095)（12bit 原始值）。采样任务 10ms 采样 + 去抖，经 LVGL KEYPAD indev 分发。

---

## 📂 目录结构

```
├── CMakeLists.txt              # 顶层工程
├── partitions.csv              # 自定义分区表（factory 4MB + fonts 8MB 备用）
├── sdkconfig.defaults          # 默认配置（16MB Flash / Octal PSRAM / LVGL / WiFi）
├── main/
│   ├── app_main.c              # 应用入口：挂载 SD → WiFi → 显示 → LVGL → ADC
│   ├── idf_component.yml       # 组件依赖（lvgl 9.x / esp_lvgl_port / esp_new_jpeg / cjson）
│   ├── display/nv3007.c        # NV3007 自定义 esp_lcd 面板驱动（初始化序列 + 背光 PWM）
│   ├── video/mjpeg_player.c    # MJPEG 播放器（3 缓冲环形队列、入场/循环、fps 限流）
│   ├── video/mjpeg_source_*.c  # 数据源：内嵌 Flash（XIP 零拷贝） / SD 卡
│   ├── input/adc_keys.c        # ADC 分压四键 + LVGL KEYPAD indev
│   ├── ui/app.c                # 应用主控：播放器/菜单/子页三级上下文 + 按键分发
│   ├── ui/player.c             # 播放器：动画切换、充电/低电提示框、调试叠加层、扩列轮询
│   ├── ui/menu.c               # 全屏菜单浮层 + 子页面（含「设备信息」）
│   ├── ui/battery_source.c     # 电池电压 ADC 读取（共用 adc_keys 的 ADC 单元）
│   ├── ui/battery_widget.c     # 电池图标（canvas 自绘 + 充电动画）
│   ├── ui/friend_overlay.c     # 扩列指示器（圆点/箭头）
│   ├── ui/sd_card.c            # 共享 SD 卡挂载（引用计数）
│   ├── ui/anim_source.c        # 动画组数据源（flash 内嵌 + SD 扫描）
│   ├── ui/sd_font.c            # SD 卡 TTF 全字库回退
│   ├── ui/font_loader.c        # 【备用】Flash fonts 分区全 GB2312 字库（当前未接入）
│   ├── ui/settings_store.c     # NVS 配置持久化（写穿策略）
│   ├── wifi/wifi_discovery.c   # WiFi APSTA 近场发现（周期扫描 + RSSI 测距；固定 AP 192.168.4.1）
│   ├── wifi/bump_transfer.c    # 碰一碰：WiFi TCP 单向文件交换（发送期临时切换 AP 子网）
│   ├── wifi/phone_sync.c       # 手机同步：WiFi 热点 + HTTP 内容管理（esp_http_server）
│   └── assets/                 # 内嵌动画（intro.mjpeg / loop.mjpeg）与子集字库
├── flutter/                    # 手机同步客户端（Flutter / Android）：
│                               #   lib/api/epass_client.dart、connect/anim/friend/settings 页
├── hosttool/                   # 上位机内容编辑工具（PySide6）：
│                               #   视频→MJPEG 动画、图片→friend.raw、本地预览
├── webui/                      # 浏览器版内容编辑器（无需安装依赖，本地处理）
├── scripts/                    # 内容工具脚本（mp42mjpeg / img2raw565 / inspect_mjpeg）
├── tools/pack_mjpeg.py         # MJPEG 打包脚本
└── tft_nv3007_esp32s3_test.py  # 显示屏点亮测试脚本
```

---

## 🛠 构建与烧录

### 环境

- **ESP-IDF v6.0.2**（本项目在 6.0.2 验证；`main/idf_component.yml` 要求 ≥5.0）
- 目标芯片 **esp32s3**；Flash 16MB、Octal PSRAM 8MB
- 组件由 idf-component-manager 自动拉取：`lvgl ^9.2`、`espressif/esp_lvgl_port ^2.3`、`espressif/esp_new_jpeg ^1.0`、`espressif/cjson ^1.7`

### 构建

```bash
# 安装环境后（Linux/macOS/Windows）
idf.py set-target esp32s3
idf.py build
```

> **Windows 注意**：IDF 6.0.2 拒绝在 Git Bash / MSYS 下运行（检测到 `MSYSTEM` 环境变量直接退出）。
> 用 PowerShell 加载官方环境，或先 `Remove-Item Env:MSYSTEM`。项目内附的
> `C:\esp\_idf_fast.ps1` 是精简包装脚本（设好环境变量后直接 `powershell -File _idf_fast.ps1 build`）。
> 另外 **工程路径不能含中文**，否则 cmake 崩溃。

### 烧录

```bash
idf.py -p <串口> flash monitor
# 例如：idf.py -p COM21 flash monitor
```

### 分区表

`partitions.csv`：`factory` 应用分区 4MB（容纳内嵌动画），另保留 8MB `fonts` 数据分区。
当前运行时未使用 `fonts` 分区（字体走「内嵌子集 + SD TTF 回退」），保留仅供「全字库方案」备用。

---

## 📱 手机同步（WiFi 热点 + HTTP）

设备开启热点 `epass-<设备名>`（开放网络），手机连接后在浏览器或配套 App 中管理内容。
**所有设备热点地址固定 `http://192.168.4.1`**（App 写死即可）。

| 方法 | 路径 | 说明 |
|------|------|------|
| GET | `/api/status` | 设备名 / 简介 / 动画列表 / 扩列图是否存在 / SD 剩余空间 |
| POST | `/api/anim/<urlencoded目录名>?intro=0\|1` | 上传 MJPEG 容器（body 直传字节）到 `/sd/<目录名>/{loop,intro}.mjpeg`，成功自动刷新动画列表 |
| POST | `/api/friend.raw` | 上传扩列图（body 恰好 121,552 字节 = 142×428 RGB565 小端） |
| POST | `/api/meta` | 修改设备名/简介 `{"name":"..","bio":".."}`；改名字需重启生效（响应 `need_reboot`） |
| POST | `/api/reboot` | 立即重启设备 |

- 目录名支持中文（percent-encoded UTF-8），动画文件为 MJPEG 容器（格式见下）。
- 上传动画需 `Content-Length`（不支持 chunked）。
- **Flutter 客户端**：`flutter/`（Android），实现连接热点 + 固定 IP 请求 + 上传动画/扩列图 + 设备设置。

### 详细协议

见 `flutter/lib/api/epass_client.dart`（App 端实现），或固件 `main/wifi/phone_sync.c` 头部注释。

---

## 💾 SD 卡内容

```
/sd/
├── meta.json            # 可选。{"name":"bob","bio":"简介"}：name 影响 AP SSID 与设备信息页
├── friend.raw           # 可选。扩列图（hosttool 生成，121,552 字节 = 142×428 RGB565）
├── fonts/
│   └── simhei.ttf       # 可选。全字库回退字体（任意支持中文的 TTF 均可）
├── download/            # 碰一碰接收目录，每设备一个子目录：/<对方名>/friend.raw + meta.json
└── <动画名>/            # 每个目录 = 一个动画
    ├── loop.mjpeg       # 必需。循环动画
    └── intro.mjpeg      # 可选。入场动画（只播 1 次）
```

**MJPEG 容器格式**（小端）：

```
[4B 帧数][ 帧1: 4B 帧长 + JPEG 数据 ][ 帧2: 4B 帧长 + JPEG 数据 ]...
```

内嵌动画由 `main/CMakeLists.txt` 的 `EMBED_FILES` 编译进固件，播放走 Flash XIP 零拷贝。

---

## 📦 内容制作工具链

- **hosttool/**（推荐）：PySide6 上位机编辑器。
  - 视频 → MJPEG 动画（支持画面框选、尺寸 142×428、帧率控制）
  - 图片 → `friend.raw`（扩列图）
  - 本地预览动画与扩列图
   - 运行：`python hosttool/main.py`（`pip install -r hosttool/requirements.txt`）
- **webui/**：浏览器版编辑器，无需安装依赖；双击 `webui/index.html`，或运行
  `python -m http.server 8000 -d webui` 后访问 `http://localhost:8000`。
  支持动画 AVI、`friend.raw` 生成和 raw 还原，文件均在本地浏览器处理。
- **scripts/**：命令行工具
  - `mp42mjpeg.py` — 视频转 MJPEG 动画
  - `img2raw565.py` — 图片转 RGB565 raw
  - `inspect_mjpeg.py` — 查看/校验 MJPEG 容器

### 中文字库（重新生成）

固件内嵌子集字库 `main/assets/font_cn_{16,24}.c` 由 `lv_font_conv` 从
`simhei.ttf`（或任意中文 TTF）生成，只包含 UI 用到的字（`--symbols` 列表）：

```bash
npx lv_font_conv --bpp 4 --size 16 --format lvgl --lv-font-name cn16 --lv-include lvgl.h \
  -o main/assets/font_cn_16.c \
  --font <中文TTF> -r 0x20-0x7E --font <中文TTF> --symbols '<UI 用到的所有中文字符>'
# --size 24 / --lv-font-name cn24 同理生成 font_cn_24.c
```

> ⚠️ 新增 UI 文字时，必须把新字符加入 `--symbols` 并重新生成两个字库，否则该字显示为方块。
> ⚠️ 字库是 **压缩格式**（`--bpp 4` 压缩），必须在 sdkconfig 启用
> `CONFIG_LV_USE_FONT_COMPRESSED=y`（已在 `sdkconfig.defaults` 中设置），否则全部中文字符显示为方块。

---

## 🔧 已知问题与避坑

| 现象 | 原因 | 解决 |
|------|------|------|
| 随机内存损坏 / ADC 断言 / 不定时重启 | **供电不足（LDO 功率不够）**，表现为触摸地线可改善 | 更换功率足够的 LDO；先怀疑电源再怀疑代码 |
| 中文字符显示为方块 | 字库压缩格式未启用 | `CONFIG_LV_USE_FONT_COMPRESSED=y` |
| IDF 在 Git Bash 下拒绝构建 | MSYSTEM 环境变量检测 | 用 PowerShell 包装脚本构建 |
| cmake 崩溃 | 工程路径含中文 | 使用纯 ASCII 路径 |
| `idf.py fullclean` 报组件校验失败 | 本地修改过 `managed_components/lvgl__lvgl` 源码 | 用 `rm -rf build` 全量重建 |
| 两台设备 `碰一碰` 路由错乱 | 双方 AP 都是 192.168.4.1，发起方同网段双网卡会把对端 IP 路由回本机（"发给自己"） | 已修复：发送期间临时把本机 AP 切到 192.168.200.1，发完恢复固定子网 |

---

## 📜 声明

- 本项目为个人学习/爱好项目，内置动画素材（`intro.mjpeg` / `loop.mjpeg`）版权归原作方所有，
  仅供学习交流，请勿用于商业用途。
- 字库位图由 `simhei.ttf`（微软雅黑·黑体）子集化生成，如需完全开源合规请自行替换为开源字体
  （如思源黑体）后重新生成。
- 扩列 / 碰一碰功能依赖局域网 WiFi 直连，无云端，无账号，不收集任何个人信息。

## 致谢

- [LVGL](https://lvgl.io) — 开源嵌入式图形库
- [ESP-IDF](https://github.com/espressif/esp-idf) — 乐鑫物联网开发框架
- [esp_lvgl_port](https://github.com/espressif/esp-bsp) / [esp_new_jpeg](https://github.com/espressif/esp-new-jpeg) — 乐鑫官方组件
