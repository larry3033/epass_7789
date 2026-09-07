# epass_7789 — 电子通行证换屏版（ST7789 240×320）

基于 **ESP32-S3** 的可穿戴电子通行证徽章：**ST7789 240×320 竖屏** 播放 MJPEG 动画，
内置「扩列」WiFi 近场发现、「碰一碰」WiFi 文件交换与「手机同步」（WiFi 热点内容管理），
UI 采用 **LVGL v9** 全中文界面。本仓库是母项目 epass 的**换屏子项目**（屏幕 NV3007 → ST7789 全量适配）。

- 屏幕：ST7789 240×320（IPS 3.2"），SPI 40MHz，RGB565 双缓冲（全屏 buffer，PSRAM + EDMA）
- MCU：ESP32-S3，16MB Flash，8MB Octal PSRAM
- 框架：ESP-IDF 6.0.2 / LVGL 9.5 / esp_lvgl_port 2.8 / esp_new_jpeg
- 交互：单 ADC 引脚分压四键（返回 / 确认 / 下 / 上，**分压顺序与母项目相反**）
- 氛围灯：WS2812 ×12（IO17 单通道）

---

## ✨ 功能

| 功能 | 说明 |
|------|------|
| 🎬 AVI 动画播放 | 固件内嵌默认动画（入场播 1 次 → 循环播）；SD 卡每个目录即一个动画（`loop.avi` + 可选 `intro.avi`），动画列表页切换 |
| 🚀 开机动画 | 上电白屏 → 加载字体/UI → 播开机动画（SD `/sd/boot/boot.avi` 优先，需 ≥3s，否则 flash 内嵌默认）→ 进入循环动画；播放期间锁键 |
| 🔤 中文字体 | **APHT.ttf 整库内嵌**（约 2.1MB / 8286 字，含 √ ● → 符号），Tiny TTF data 模式从 flash XIP 按需渲染 16/24px；SD `fonts/` 下 TTF（≤4MB）优先，超限自动回退内嵌 |
| 📡 扩列（近场发现） | WiFi APSTA 近场发现，RSSI 分级（贴身/很近/附近/较远），指示器（圆点/箭头 + 颜色），可设距离阈值 |
| 🤝 碰一碰（文件交换） | WiFi 将自己的扩列图 `friend.raw` + `meta.json` 单向推送到对方 SD 卡 |
| 📱 手机同步 | 设备开 `epass-<设备名>` 热点，手机连接后经 **HTTP `http://192.168.4.1`** 上传动画 / 开机动画、更换扩列图、修改设备名/简介；配套 Flutter 客户端（`flutter/`） |
| 🔋 电池 | TP4057 充电管理（CHRG/STB 引脚判充电中/充满），canvas 自绘电池图标：未充电全白、充电"+"、充满双竖线（绿色）；电压经 2×68K 分压直连电池（读数 ×2），3.4~4.2V 线性转百分比，低电（<5%）红色「电力不足」闪烁框 |
| 🌈 氛围灯 | IO17 挂 12 颗 WS2812，led_strip RMT 后端驱动 |
| ⚙️ 设置 | 亮度（1-100%）、扩列开关/指示器样式/颜色、调试开关（性能监控/动画名/内存），NVS 持久化 |
| ℹ️ 设备信息 | 芯片 ID / Flash / PSRAM / 固件版本 / 剩余内存等 |

菜单结构：`动画列表 / 设置 / 手机同步 / 扩列 / 扩列图 / 碰一碰 / 设备信息`。

---

## 🔌 硬件

### 引脚分配（换屏后）

| 外设 | 引脚 |
|------|------|
| LCD SPI（ST7789） | SCK=40, MOSI=39, CS=41, DC=42, RST=38, BL(背光)=2（LEDC PWM，高电平点亮） |
| WS2812 氛围灯 | GPIO17（单通道 ×12） |
| TP4057 充电 | CHRG=15（低=充电中），STB=16（低=充满），外部上拉 3.3V |
| 电池采样 | GPIO4（ADC1_CH3），2×68K 分压（Vbat = Vadc × 2） |
| 关机触发线 | GPIO5（**弱下拉**输入；⚠️ 配上拉会把设备拉关机） |
| SD 卡 (SDMMC 4-bit) | CLK=11, CMD=10, D0=12, D1=13, D2=46, D3=9 |
| ADC 按键 | GPIO1（ADC1_CH0），68K 上拉 + 分压四键 |

### 按键原理（分压顺序与母项目相反）

单引脚 ADC 分压四键，分压从低到高对应 **BACK → OK → DOWN → UP**（母项目是 UP→DOWN→ENTER→BACK）。
采样任务 10ms 采样 + 去抖，边沿锁存单次触发，经 LVGL KEYPAD indev 分发。
BACK 为播放器↔菜单切换键；开机动画期间锁键（约 9s）。

---

## 📂 目录结构

```
├── CMakeLists.txt              # 顶层工程（EMBED_FILES: sintro.avi + APHT.ttf）
├── partitions.csv              # 分区表（factory 8MB，容纳内嵌字体+动画）
├── main/
│   ├── app_main.c              # 入口：SD → LVGL → ADC → app_init
│   ├── display/st7789.c        # ST7789 esp_lcd 面板驱动（⚠️ psram_dma_direct=1 必须）
│   ├── video/mjpeg_player.c    # AVI 播放器（三缓冲 ping-pong、latest-first 呈现、
│   │                           #   cover 条带 invalidate、fps 限流 us 级）
│   ├── video/avi_source_*.c    # AVI 数据源：flash XIP / SD 卡（RIFF/MJPG 解析）
│   ├── input/adc_keys.c        # ADC 分压四键 + LVGL KEYPAD indev
│   ├── ui/app.c                # 主控：播放器/菜单/子页三级上下文 + 按键分发
│   ├── ui/player.c             # 播放器：动画切换、充电/低电提示框、调试叠加层、扩列轮询
│   ├── ui/menu.c               # 全屏菜单浮层 + 子页面
│   ├── ui/boot_anim.c          # 开机动画（SD 优先 + 时长校验 + 锁键）
│   ├── ui/font_loader.c        # 字体加载（SD ≤4MB 整读 PSRAM / flash 内嵌回退）
│   ├── ui/battery_source.c     # TP4057 充电状态 + 电池电压 ADC（分压 ×2）
│   ├── ui/battery_widget.c     # 电池图标（canvas 自绘，无动画）
│   ├── ui/friend_overlay.c     # 扩列指示器
│   ├── ui/anim_source.c        # 动画组数据源（flash 默认 + SD 目录扫描）
│   ├── ui/settings_store.c     # NVS 配置持久化
│   ├── led/ambient_led.c       # WS2812 氛围灯（IO17 ×12）
│   ├── wifi/wifi_discovery.c   # WiFi APSTA 近场发现
│   ├── wifi/bump_transfer.c    # 碰一碰文件交换
│   ├── wifi/phone_sync.c       # 手机同步 HTTP 服务
│   └── assets/                 # sintro.avi（开机默认动画）+ APHT.ttf（整库字体）
├── flutter/                    # 手机同步 Flutter 客户端（Android）
├── hosttool/                   # 上位机内容编辑工具（PySide6，AVI 打包/预览）
├── webui/                      # 浏览器版内容编辑器
├── scripts/                    # 命令行工具（mp42mjpeg / img2raw565 / inspect_mjpeg / 串口脚本）
└── _idf_fast.ps1               # 本项目专用构建烧录包装脚本
```

> ⚠️ `main/assets/APHT.ttf` 与 `sintro.avi` 因 `.gitignore`（`*.ttf` / 媒体规则）**未入库**，
> 克隆后需自行放回这两个文件才能构建。

---

## 🛠 构建与烧录

- **ESP-IDF v6.0.2**，目标 **esp32s3**，Flash 16MB / Octal PSRAM 8MB
- Windows 下用项目内包装脚本（IDF 拒绝在 Git Bash/MSYS 下运行）：

```powershell
powershell -NoLogo -NoProfile -File _idf_fast.ps1 build
powershell -NoLogo -NoProfile -File _idf_fast.ps1 -p COM6 flash   # 或实际串口号
```

- 全量重建用 `rm -rf build`，不要 `fullclean`（managed_components 有本地 patch，组件校验会失败）。

---

## 📱 手机同步 API

设备开热点 `epass-<设备名>`（开放），地址固定 `http://192.168.4.1`：

| 方法 | 路径 | 说明 |
|------|------|------|
| GET | `/api/status` | 设备名 / 简介 / 动画列表 / 扩列图 / SD 剩余空间 |
| POST | `/api/anim/<目录名>?intro=0\|1` | 上传 AVI（body 直传）到 `/sd/<目录名>/{loop,intro}.avi`，目录名 percent-encoded 支持中文 |
| POST | `/api/boot.avi` | 上传开机动画（校验 RIFF/AVI 头 + 时长 ≥3s），写入 `/sd/boot/boot.avi` |
| POST | `/api/friend.raw` | 扩列图，body 恰好 **153,600 字节**（240×320 RGB565 小端） |
| POST | `/api/meta` | 修改设备名/简介（改名需重启） |
| POST | `/api/reboot` | 立即重启 |

## 💾 SD 卡内容

```
/sd/
├── meta.json            # 可选。{"name":"..","bio":".."}
├── friend.raw           # 可选。扩列图（153,600 字节 = 240×320 RGB565）
├── fonts/               # 可选。TTF 字体（≤4MB，超限回退内嵌 APHT.ttf）
├── boot/
│   └── boot.avi         # 可选。自定义开机动画（≥3s）
├── download/            # 碰一碰接收目录
└── <动画名>/            # 每个目录 = 一个动画
    ├── loop.avi         # 必需。循环动画
    └── intro.avi        # 可选。入场动画（只播 1 次）
```

动画为 **AVI 容器（RIFF/MJPG）**：MJPEG 帧 + `avih.dwMicroSecPerFrame` 提供帧率，
固件端 `avi_source_flash.c` / `avi_source_sd.c` 自行解析（不依赖 ffmpeg muxer 的索引区）。
上位机 `hosttool/`（PySide6）或 `webui/` 生成。

---

## 🔧 关键踩坑（换屏适配期实测）

| 坑 | 说明 |
|----|------|
| **SPI 面板必须开 `psram_dma_direct`** | LVGL 全屏画布在 PSRAM 时，SPI 驱动默认在内部 RAM 中转整帧 → 内部堆耗尽 → flush_ready 永不触发 → LVGL 任务死锁。开 EDMA 直读后还省掉每帧 150KB 内部拷贝 |
| **Tiny TTF file 模式死锁** | `lv_tiny_ttf_create_file_ex` 渲染期经 LVGL FS→FATFS 海量细粒度 seek，持 LVGL 锁死锁。**只能用 data 模式**：SD 字体一次性整读进 PSRAM（≤4MB） |
| **mjpeg 源复用不能 close 后重 open** | close 会 free 源 ctx，重 open 空指针崩溃（Guru LoadProhibited）；复用必须 `rewind()` |
| **IO5 弱上拉会把设备拉关机** | 外部关机电路对 IO5 电平敏感，必须配**弱下拉** |
| ADC 按键顺序是反的 | 分压低→高 = BACK → OK → DOWN → UP |
| 工程路径不能含中文 | cmake 崩溃；GBK 控制台下 sed/python 处理中文源码需显式 UTF-8 |

---

## 📜 声明

- 本项目为个人学习/爱好项目，内置动画素材版权归原作方所有，仅供学习交流，请勿用于商业用途。
- 内嵌字体 APHT.ttf 版权归原字体作者所有；扩列/碰一碰功能无云端、无账号、不收集个人信息。

## 致谢

- [LVGL](https://lvgl.io) — 开源嵌入式图形库
- [ESP-IDF](https://github.com/espressif/esp-idf) — 乐鑫物联网开发框架
- [esp_lvgl_port](https://github.com/espressif/esp-bsp) / [esp_new_jpeg](https://github.com/espressif/esp-new-jpeg) — 乐鑫官方组件
