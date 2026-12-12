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
| 🚀 开机动画 | 上电白屏 → 加载字体/UI → 播开机动画（`/user/boot/boot.avi` → `/sd/boot/boot.avi` → flash 内嵌默认，逐级回退，均需 ≥3s）→ 进入循环动画；播放期间锁键 |
| 🔤 中文字体 | **内嵌子集字库 APHT_mini.ttf（~35KB，覆盖 UI 全部文案）**，Tiny TTF data 模式从 flash XIP 按需渲染 16/24px；`/user/fonts/`（WiFi 上传）→ `/sd/fonts/` 下 TTF（≤4MB）优先，无则回退内嵌子集（用户内容如动画名/简介可能显示豆腐块） |
| 📡 扩列（近场发现） | WiFi APSTA 近场发现，RSSI 分级（贴身/很近/附近/较远），指示器（圆点/箭头 + 颜色），可设距离阈值 |
| 🤝 碰一碰（文件交换） | WiFi 将自己的扩列图 `friend.raw` + `meta.json` 单向推送（`/user` 优先，`/sd` 回退；接收写入 `/user/download/`，无 `/user` 回退 SD） |
| 📱 手机同步 | 设备开 `epass-<设备名>` 热点，手机连接后经 **HTTP `http://192.168.4.1`** 上传开机动画/扩列图/字体到内置 flash、循环动画到 SD、修改设备名/简介；配套 Flutter 客户端（`flutter/`）。**无 SD 卡也能完整使用**（除 SD 循环动画包外） |
| 🔋 电池 | TP4057 充电管理（CHRG/STB 引脚判充电中/充满），canvas 自绘电池图标：未充电全白、充电"+"、充满双竖线（绿色）；电压经 2×68K 分压直连电池（读数 ×2），3.4~4.2V 线性转百分比，低电（<5%）红色「电力不足」闪烁框 |
| 🌈 氛围灯 | IO17 挂 12 颗 WS2812，led_strip RMT 后端驱动；主菜单 RGB 行控制亮度（0-100）+ 模式（关闭/常亮彩虹/呼吸/闪烁），NVS 持久化 |
| ⚙️ 设置 | 扩列开关/指示器样式/颜色、设备信息、存储空间、调试开关（性能监控/动画名/内存），NVS 持久化；屏幕亮度在主菜单滑条 |
| ℹ️ 设备信息 | 芯片 ID / Flash / PSRAM / 固件版本 / 剩余内存等 |

主菜单（drm 风格图标网格）：`动画列表 / 扩列图 / 扩列 / 手机同步 / 碰一碰` 五宫格 + 屏幕亮度滑条 + RGB 氛围灯行（亮度 + 关闭/常亮/呼吸/闪烁模式）+ 设置/关机（二次确认）行；设备信息在设置内。播放器中按确认可直接打开扩列图。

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
├── CMakeLists.txt              # 顶层工程（EMBED_FILES: sintro.avi + APHT_mini.ttf）
├── partitions.csv              # 分区表（factory 6MB + storage 用户分区 ~9.9MB data/fat）
├── tools/                      # 子集字库脚本：extract_charset.py + build_font_subset.py
├── main/
│   ├── app_main.c              # 入口：SD + /user → LVGL → ADC → app_init
│   ├── display/st7789.c        # ST7789 esp_lcd 面板驱动（⚠️ psram_dma_direct=1 必须）
│   ├── video/mjpeg_player.c    # AVI 播放器（三缓冲 ping-pong、latest-first 呈现、
│   │                           #   cover 条带 invalidate、fps 限流 us 级）
│   ├── video/avi_source_*.c    # AVI 数据源：flash XIP / 文件（SD 或 /user，RIFF/MJPG 解析）
│   ├── input/adc_keys.c        # ADC 分压四键 + LVGL KEYPAD indev
│   ├── ui/app.c                # 主控：播放器/菜单/子页三级上下文 + 按键分发
│   ├── ui/player.c             # 播放器：动画切换、充电/低电提示框、调试叠加层、扩列轮询
│   ├── ui/menu.c               # 全屏菜单浮层 + 子页面（扩列图加载 /user 优先）
│   ├── ui/boot_anim.c          # 开机动画（/user → SD → flash 内嵌，时长校验 + 锁键）
│   ├── ui/font_loader.c        # 字体加载（/user/fonts → /sd/fonts ≤4MB 整读 PSRAM → 内嵌子集）
│   ├── ui/sd_card.c            # SD 卡挂载（引用计数）
│   ├── ui/user_storage.c       # 内置用户分区挂载（FATFS WL → /user，常驻）
│   ├── ui/battery_source.c     # TP4057 充电状态 + 电池电压 ADC（分压 ×2）
│   ├── ui/battery_widget.c     # 电池图标（canvas 自绘，无动画）
│   ├── ui/friend_overlay.c     # 扩列指示器
│   ├── ui/anim_source.c        # 动画组数据源（flash 默认 + SD 目录扫描）
│   ├── ui/settings_store.c     # NVS 配置持久化
│   ├── led/ambient_led.c       # WS2812 氛围灯（IO17 ×12）
│   ├── wifi/wifi_discovery.c   # WiFi APSTA 近场发现
│   ├── wifi/bump_transfer.c    # 碰一碰文件交换（/user 优先）
│   ├── wifi/phone_sync.c       # 手机同步 HTTP 服务（写 /user；新增 /api/font）
│   └── assets/                 # sintro.avi（开机默认动画）+ APHT.ttf（源字库）
│                               #   + APHT_mini.ttf（子集兜底，脚本生成）+ charset.txt
├── flutter/                    # 手机同步 Flutter 客户端（Android）
├── hosttool/                   # 上位机内容编辑工具（PySide6，AVI 打包/预览）
├── webui/                      # 浏览器版内容编辑器
├── scripts/                    # 命令行工具（mp42mjpeg / img2raw565 / inspect_mjpeg / 串口脚本）
└── _idf_fast.ps1               # 本项目专用构建烧录包装脚本
```

> ⚠️ `main/assets/APHT.ttf`、`APHT_mini.ttf` 与 `sintro.avi` 因 `.gitignore`（`*.ttf` / 媒体规则）**未入库**，
> 克隆后需放回 APHT.ttf 与 sintro.avi，再跑 `tools/` 两个脚本生成 APHT_mini.ttf + charset.txt 才能构建。

---

## 🛠 构建与烧录

- **ESP-IDF v6.0.2**，目标 **esp32s3**，Flash 16MB / Octal PSRAM 8MB
- Windows 下用项目内包装脚本（IDF 拒绝在 Git Bash/MSYS 下运行）：

```powershell
powershell -NoLogo -NoProfile -File _idf_fast.ps1 build
powershell -NoLogo -NoProfile -File _idf_fast.ps1 -p COM6 flash   # 或实际串口号
```

- 全量重建用 `rm -rf build`，不要 `fullclean`（managed_components 有本地 patch，组件校验会失败）。
- ⚠️ **从 8MB factory 旧分区表升级**：必须 `erase_flash` 后全烧（旧 factory 尾部与新 storage 分区重叠，原地烧会留下脏数据导致 storage 挂载/格式化异常）：

```powershell
powershell -NoLogo -NoProfile -File _idf_fast.ps1 erase-flash   # 或 idf.py erase-flash
powershell -NoLogo -NoProfile -File _idf_fast.ps1 -p COM6 flash
```

- **常规升级**（本次之后）：只烧 factory（bootloader/分区表/app），`/user` 用户数据不丢。

### 预置 /user 分区内容（工厂烧录，可选）

量产/重刷时可用 `wl_fatfsgen.py` 生成 storage 镜像一次烧入，免逐台 WiFi 上传：

```bash
pip install construct   # 一次性依赖
mkdir -p user_img/fonts && cp main/assets/APHT.ttf user_img/fonts/
python C:/esp/v6.0.2/esp-idf/components/fatfs/wl_fatfsgen.py user_img \
    --partition_size 10420224 --sector_size 4096 --output_file user_storage.img
# 烧到 storage 分区（0x610000），不影响 factory：
python -m esptool --chip esp32s3 -p COM6 write-flash 0x610000 user_storage.img
```

运行期修改 `/user` 走 WiFi（`/api/font`、`/api/boot.avi` 等）；固件内 `/user` 为可读写 FATFS（WL），读写无需重新生成镜像。

### 子集字库重建（改了 UI 中文字符串后必跑）

```bash
python tools/extract_charset.py       # 扫描 main/ 字符串 → main/assets/charset.txt
python tools/build_font_subset.py     # pyftsubset → main/assets/APHT_mini.ttf（~35KB）
```

依赖 `pip install fonttools`（一次性）。不重跑的话新文案字符在兜底字库中缺失会显示豆腐块（有用户全量字库时无影响）。APHT.ttf 源字库本身缺 `!` `°` `★` 等 14 个字符（全量内嵌时代同样缺失，非子集化退化）。

---

## 📱 手机同步 API

设备开热点 `epass-<设备名>`（开放），地址固定 `http://192.168.4.1`：

| 方法 | 路径 | 说明 |
|------|------|------|
| GET | `/api/status` | 设备名 / 简介 / 动画列表 / 扩列图 / 用户字体 / SD 与内置分区剩余空间 |
| POST | `/api/anim/<目录名>?intro=0\|1` | 上传 AVI（body 直传）到 `/sd/<目录名>/{loop,intro}.avi`，目录名 percent-encoded 支持中文 |
| POST | `/api/boot.avi` | 上传开机动画到 `/user/boot/boot.avi`（校验 RIFF/AVI 头 + 时长 ≥3s，无 SD 也生效） |
| POST | `/api/friend.raw` | 扩列图到 `/user/friend.raw`，body 恰好 **153,600 字节**（240×320 RGB565 小端） |
| POST | `/api/meta` | 修改设备名/简介，写入 `/user/meta.json`（改名需重启） |
| POST | `/api/font` | 上传全量字体（TTF/OTF，4KB-4MB）到 `/user/fonts/APHT.ttf`，重启生效 |
| DELETE | `/api/font` | 删除 `/user/fonts/` 下全部字体，重启后回退内嵌子集字库 |
| POST | `/api/reboot` | 立即重启 |

## 💾 存储布局

### 内置 flash（16MB）

```
nvs 24KB | phy 4KB | factory 6MB（程序 + sintro.avi + APHT_mini.ttf 内嵌兜底）
       | storage ~9.9MB（FATFS WL，挂载 /user，WiFi 上传可写）
```

`/user/`（内置分区，无 SD 时的主存储）：

```
/user/
├── meta.json            # 设备名/简介（手机同步写入）
├── friend.raw           # 扩列图（153,600 字节 = 240×320 RGB565）
├── fonts/
│   └── APHT.ttf         # 全量字库（POST /api/font 上传，可选）
├── boot/
│   └── boot.avi         # 自定义开机动画（≥3s）
└── download/            # 碰一碰接收目录
```

### SD 卡（可选，回退与扩展位）

```
/sd/
├── meta.json            # 回退源（/user 无此文件时读取）
├── friend.raw           # 回退源
├── fonts/               # 回退源。TTF（≤4MB）
├── boot/
│   └── boot.avi         # 回退源
├── download/            # /user 不可用时碰一碰接收目录
└── <动画名>/            # 每个目录 = 一个动画（SD 专属，体量无上限）
    ├── loop.avi         # 必需。循环动画
    └── intro.avi        # 可选。入场动画（只播 1 次）
```

读取优先级一律 **`/user` → `/sd` → 内嵌兜底**；写入口（手机同步/碰一碰）一律写 `/user`（挂载失败才回退 `/sd`）。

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
