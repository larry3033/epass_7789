# EPASS ESP32-S3 固件技术手册

导航：[完整索引](index.md) | [模块与 API 速查](module-reference.md) | [文档说明](README.md)

## 1. 文档范围与当前基线

本文描述 `main/` 中当前固件的实际实现。固件是一个基于 ESP32-S3、LVGL 9 和 NV3007 竖条屏的可穿戴徽章系统，核心功能为：

- 播放固件内嵌或 SD 卡上的 AVI/MJPEG 动画；
- 通过 ADC 单引脚分压按键操作 LVGL UI；
- 通过 ADC 读取电池电压并显示电池状态；
- 通过 WiFi APSTA 扫描附近 EPASS 设备；
- 通过 TCP “碰一碰”发送 `friend.raw` 和元数据；
- 通过 HTTP 热点接口管理动画、扩列图和设备资料。

当前代码已经从旧的自定义 `.mjpeg` 容器迁移到标准 RIFF/AVI。固件实际使用：

```text
/sd/<动画名>/loop.avi
/sd/<动画名>/intro.avi
main/assets/sintro.avi
main/assets/sloop.avi
```

旧格式“4 字节帧数 + 每帧 4 字节长度 + JPEG”的资料只能作为历史记录，不能用于当前固件。

## 2. 系统架构

### 2.1 分层结构

```text
ESP-IDF 启动
  |
  +-- app_main.c: 一次性初始化
        |
        +-- SDMMC/FATFS (/sd)
        +-- NVS/settings_store
        +-- esp_netif/event loop
        +-- wifi_discovery (APSTA + scan)
        +-- bump_transfer (TCP 8080 worker)
        +-- phone_sync (按页面启停 HTTP 80)
        +-- nv3007 (SPI panel + backlight)
        +-- esp_lvgl_port (LVGL task/display refresh)
        +-- adc_keys (ADC task + keypad indev)
        +-- app (player/menu/sub-page UI)
```

### 2.2 启动顺序

`app_main()` 的顺序非常重要：

1. 调用 `sd_card_mount()`，失败时记录警告但继续启动。
2. 初始化 NVS；遇到无空间或版本不匹配时擦除并重建。
3. 初始化 `settings_store`。
4. 初始化 `esp_netif` 和默认事件循环。
5. 从 `/sd/meta.json` 读取设备名，失败使用默认名 `epass01`。
6. 初始化 WiFi APSTA，并根据 NVS `rf_enabled` 决定是否启动射频。
7. 初始化碰一碰和手机同步模块；它们是可选网络功能，失败不阻塞显示启动。
8. 初始化 NV3007 SPI 面板和背光。
9. 初始化 `esp_lvgl_port`，注册显示器和双缓冲。
10. 初始化 ADC 按键。
11. 调用 `app_init()` 创建字体、动画源、电池源、播放器、菜单和输入 group。
12. `app_main()` 返回；长期任务由 LVGL port、ADC、WiFi、碰一碰和播放器任务承担。

主任务栈较小，当前配置约 3584 字节。大 JSON、视频和图片缓冲必须放在堆或 PSRAM，不能在 `app_main()` 栈上创建大型局部数组。

### 2.3 UI 上下文状态机

```text
CTX_PLAYER --ESC--> CTX_MENU --ENTER--> CTX_SUB
     ^                 |                  |
     +------ESC--------+---------ESC-------+
```

- `CTX_PLAYER`：视频全屏播放，ESC 打开菜单。
- `CTX_MENU`：全屏主菜单，方向键循环移动，ENTER 进入子页。
- `CTX_SUB`：设置、动画列表、手机同步、扩列、扩列图、碰一碰、设备信息等页面。
- ENTER 通常由当前 LVGL group 焦点对象的 `LV_EVENT_KEY` 回调处理；方向键由 `app_handle_nav_key()` 移动焦点。

## 3. 工程、构建和分区

### 3.1 实际验证环境

```text
ESP-IDF 6.0.2
ESP32-S3
LVGL 9.5
esp_lvgl_port 2.8.0
esp_new_jpeg 1.0.2
cJSON 1.7.x
```

`main/idf_component.yml` 的版本是范围声明，实际构建版本以依赖锁定和 managed components 为准。

Windows 构建必须使用 PowerShell ESP-IDF 环境包装脚本；IDF 6 不接受 Git Bash/MSYS 环境。工程路径必须保持纯 ASCII，当前推荐：

```text
C:\Users\zibo9\Desktop\epass
```

构建：

```powershell
powershell -NoLogo -NoProfile -File C:\esp\_idf_fast.ps1 build
```

全量重建不要使用 `idf.py fullclean`，因为本地 managed component 可能被修改；删除 `build` 目录后重新构建。

### 3.2 组件依赖

| 功能 | 依赖 |
|---|---|
| 显示 | `esp_lcd`, `lvgl`, `esp_lvgl_port` |
| SPI/GPIO/PWM | `driver`, `esp_driver_ledc` |
| JPEG | `esp_new_jpeg` |
| SD | `sdmmc`, `fatfs` |
| ADC | `esp_adc` |
| WiFi/TCP/IP | `esp_wifi`, `esp_netif`, `lwip`, `esp_event` |
| 手机 HTTP | `esp_http_server`, `cjson` |
| 设置 | `nvs_flash` |
| 芯片信息 | `esp_hw_support`, `spi_flash`, `esp_psram`, `esp_app_format` |

IDF 6 代码使用的新组件/头文件命名包括 `spi_flash`、`esp_app_format`、`esp_psram` 和 `esp_hw_support`，不要按旧 IDF 版本直接替换 include。

### 3.3 关键配置

```text
CONFIG_IDF_TARGET="esp32s3"
CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y
CONFIG_ESPTOOLPY_FLASHMODE_QIO=y
CONFIG_ESPTOOLPY_FLASHFREQ_40M=y
CONFIG_SPIRAM=y
CONFIG_SPIRAM_MODE_OCT=y
CONFIG_SPIRAM_SPEED_80M=y
CONFIG_SPIRAM_USE_MALLOC=y
CONFIG_LV_COLOR_DEPTH=16
CONFIG_LV_USE_FS_POSIX=y
CONFIG_LV_USE_TINY_TTF=y
CONFIG_LV_USE_FONT_COMPRESSED=y
CONFIG_LV_USE_SYSMON=y
CONFIG_LV_USE_PERF_MONITOR=y
CONFIG_EPASS_MJPEG_SOURCE_SD=y
CONFIG_FREERTOS_HZ=100
```

`main/Kconfig.projbuild` 中 SD 源默认值是 `n`，但当前 `sdkconfig.defaults` 明确设为 `y`。因此当前默认工程构建启用 SD AVI 源。`avi_source_sd.c` 和 `ui/player.c` 都有条件编译保护，关闭该选项时会退回 Flash 源能力。

### 3.4 分区表

| 分区 | 偏移 | 大小 | 当前用途 |
|---|---:|---:|---|
| `nvs` | `0x9000` | `0x6000` | 设置和 WiFi/NVS 数据 |
| `phy_init` | `0xf000` | `0x1000` | PHY 初始化数据 |
| `factory` | `0x10000` | `0x400000` | 固件、内嵌 AVI 和 C 字体 |
| `fonts` | `0x410000` | `0x800000` | 保留的备用数据分区，当前运行时未使用 |

内嵌 AVI 会直接占用 `factory` 应用空间。替换动画或增加字体后必须检查应用大小是否超过 4 MiB。当前字体运行路径是内嵌 `font_cn_16.c`/`font_cn_24.c` 加 SD TTF fallback，不是 `fonts` 分区。

## 4. 硬件和显示驱动

### 4.1 引脚表

| 外设 | 信号 | GPIO |
|---|---|---:|
| NV3007 SPI | MOSI | 38 |
| NV3007 SPI | SCK | 39 |
| NV3007 | DC | 40 |
| NV3007 | RST | 41 |
| NV3007 | CS | 42 |
| NV3007 | 背光 | 3 |
| SDMMC 4-bit | D3 | 9 |
| SDMMC 4-bit | CMD | 10 |
| SDMMC 4-bit | CLK | 11 |
| SDMMC 4-bit | D0 | 12 |
| SDMMC 4-bit | D1 | 13 |
| SDMMC 4-bit | D2 | 46 |
| ADC 按键 | ADC1_CH0 | 1 |
| 电池 | ADC1_CH3 | 4 |

GPIO26-37 是 Flash/Octal PSRAM 专用 IO，禁止连接外设。GPIO46 用作 SD D2，硬件上需注意其 strapping 和上拉要求。

### 4.2 NV3007 初始化

`nv3007_init()` 的实际链路：

```text
spi_bus_initialize(SPI2_HOST)
  -> esp_lcd_new_panel_io_spi()
  -> esp_lcd_new_panel_nv3007()
  -> panel reset
  -> 厂商寄存器序列
  -> RGB565 / MADCTL
  -> Sleep Out 0x11，等待 220 ms
  -> Display On 0x29
  -> LEDC 背光初始化
```

显示逻辑分辨率为 142x428，面板物理宽度约 154 像素，驱动通过 `esp_lcd_panel_set_gap(panel, 14, 0)` 设置列偏移。

SPI 为 `SPI2_HOST`、80 MHz、mode 0、8-bit command/parameter、DMA 自动通道，单次最大传输为完整屏幕 RGB565 数据 `142*428*2=121552` 字节。

驱动对象实现标准 `esp_lcd_panel_t` 操作：删除、复位、初始化、绘图、反色、gap、镜像、XY 交换、休眠和开关屏。绘图时依次发送 `CASET (0x2A)`、`RASET (0x2B)`、`RAMWR (0x2C)`。

当前约定：初始化 MADCTL 写 `0x36 0x00`，不在初始化阶段直接写 180 度翻转值；方向由 LVGL display rotation 的 `mirror_x=true`、`mirror_y=true`、`swap_xy=false` 触发 panel `mirror()` 完成。RGB565 字节交换由 LVGL port 的 `swap_bytes=1` 完成，面板驱动不再自行交换。

### 4.3 LVGL 显示缓冲

`app_main.c` 注册 142x428、RGB565、双缓冲显示：

- buffer size：`142*428`
- `double_buffer=true`
- `buff_dma=true`
- `buff_spiram=true`
- `swap_bytes=true`
- LVGL 刷新 timer：20 ms

`esp_lvgl_port` 管理 LVGL 任务、刷新调度、DMA flush 和 LVGL 锁。其他任务或 HTTP/WiFi 回调修改 LVGL 时必须在 `lvgl_port_lock(0)` 和 `lvgl_port_unlock()` 之间执行。

### 4.4 背光

GPIO3 使用 LEDC low-speed、5 kHz、13-bit duty，范围 1-100%。`nv3007_set_brightness()` 将百分比换算到最大 duty 8191，并通过 `ledc_set_duty()`/`ledc_update_duty()` 生效。设置页会把亮度写入 NVS `bl_pct`。

## 5. SD 卡、文件系统和字体

### 5.1 SD 挂载

`sd_card.c` 使用 SDMMC 4-bit 和 FATFS，挂载点为 `/sd`，最大打开文件数为 8，不自动格式化。模块保存 `sdmmc_card_t *` 和引用计数；当前启动流程只挂载一次并保持整个运行周期。

`sd_card_get_space()` 使用 FATFS `f_getfree("0:")`，按 512 字节扇区换算总空间和可用空间，供设置页和 `/api/status` 使用。引用计数没有 mutex，设计上要求不要让多个并发生命周期操作同时 mount/unmount。

### 5.2 当前 SD 布局

```text
/sd/
├── meta.json
├── friend.raw
├── fonts/
│   └── simhei.ttf
├── download/
│   └── <清理后的设备名>/
│       ├── friend.raw
│       └── meta.json
└── <动画名>/
    ├── loop.avi
    └── intro.avi
```

动画扫描只看 `/sd/` 一级子目录；必须存在普通文件 `loop.avi` 才登记为动画。`intro.avi` 可选。最多登记 32 个 SD 动画，Flash 默认动画固定占索引 0。

路径字符串在 `anim_source` 中使用 260 字节临时缓冲，但 SD AVI 源上下文的 `path` 只有 128 字节；内容工具应把 `/sd/<目录名>/loop.avi` 的 UTF-8 字节长度控制在 127 以内。

### 5.3 字体链

内嵌字体：

- `font_cn_16.c`：16 px，压缩位图，覆盖静态 UI 字符；
- `font_cn_24.c`：24 px，压缩位图，主要用于标题。

必须启用 `CONFIG_LV_USE_FONT_COMPRESSED=y`，否则压缩中文字体可能显示为空白或方块。

`sd_font.c` 只尝试一次从 `/sd/fonts/simhei.ttf` 创建 Tiny TTF，16 px 和 24 px 各缓存 128 个字形，并挂到内嵌字体的 fallback。SD 未挂载或文件不存在时不会自动重试。动态中文动画名、设备简介等依赖该 fallback；新增静态 UI 中文时还必须将字符加入 `lv_font_conv --symbols` 后重新生成两个 C 字体。

仓库中的 `font_gb2312_16.bin`、`font_gb2312_24.bin` 和 `fonts_combined.bin` 不在当前 CMake 的运行路径中。

## 6. AVI/MJPEG 动画格式与播放源

### 6.1 固件支持的 AVI 结构

固件不是完整 AVI 播放器，只实现了满足本项目需要的顺序扫描器。最小结构如下：

```text
RIFF <size> AVI 
  LIST <size> hdrl
    avih <size> MainAVIHeader
    LIST <size> strl
      strh <size> stream header
      strf <size> BITMAPINFOHEADER
  LIST <size> movi
    00dc <size> baseline JPEG
    00dc <size> baseline JPEG
    ...
  idx1 <optional>
```

每个 chunk 为 `FourCC(4) + size(4, little-endian) + payload`。payload 为奇数长度时，扫描器向偶数地址对齐。`idx1` 存在与否不影响播放，固件不使用索引。

### 6.2 固件实际读取字段

- 偏移 0 必须为 `RIFF`；
- 偏移 8 必须为 `AVI `；
- 必须找到 `LIST movi`；
- `avih.dwMicroSecPerFrame` 计算播放 FPS；
- `avih.dwTotalFrames` 只记录，不作为播放结束条件；
- 视频帧识别为 FourCC 第 3、4 字节是 `dc` 或 `db` 的 chunk，例如 `00dc`、`00db`；
- `##wb` 音频和未知 chunk 被跳过；
- Flash 源展开 `LIST rec `；SD 源当前对 LIST 的处理更宽松，遇到 LIST 直接进入内部。

### 6.3 内容约束

- JPEG 必须是 baseline/顺序 JPEG；`esp_new_jpeg` 不支持 progressive JPEG；
- 解码器尺寸上限为宽 640、高 480；实际应生成 142x428；
- SD 单帧 JPEG 上限为 64 KiB；
- SD 源只在文件前 64 KiB 内寻找 `movi`；
- FPS 缺失时播放器回退 24 FPS；
- 推荐使用 hosttool 生成并执行兼容性检查，不应仅用手机接口的浅层头校验。

### 6.4 Flash 源

`avi_source_flash.c` 通过链接器符号读取 CMake `EMBED_FILES` 的 `sintro.avi` 和 `sloop.avi`。上下文保存数组起止地址、movi 指针、游标和帧序号。读取 JPEG 时直接返回 XIP 内存指针，不复制帧；关闭时只释放解析上下文。

### 6.5 SD 源

`avi_source_sd.c` 打开 `/sd/.../*.avi`，流式扫描并为每帧分配一个 64 KiB 内部缓冲。`read_frame()` 返回的指针指向该缓冲，下一次读取会覆盖，因此播放器必须在下一次读取前完成 JPEG 解码。SD 被拔出或读取失败时，源返回错误，播放器会按当前 intro/loop 状态尝试结束或 rewind。

### 6.6 动画源和播放阶段

`anim_source.c` 统一提供 Flash 条目和 SD 条目。`ui/player.c` 根据路径前缀选择 `avi_source_sd_init()` 或 Flash 初始化函数，并把 intro/loop 源所有权转移给 `mjpeg_player`。

播放状态为：

```text
intro 存在：intro 播放一次 -> loop 无限循环
intro 不存在：loop 无限循环
loop 缺失但由调用方传入 intro：播放器可重复 rewind 当前源
```

切换动画时必须先停止旧播放器。`stop_playback()` 会先释放 LVGL 锁，再等待解码任务结束，以避免解码线程需要 LVGL 锁而产生死锁。

## 7. MJPEG 播放器实时实现

### 7.1 任务和职责

`mjpeg_player_start()` 创建：

```text
任务名：mjpeg_dec
CPU：CPU1
优先级：10
栈：12288 字节
```

解码任务负责打开 AVI 源、读取 JPEG、调用 `esp_new_jpeg`、写入 PSRAM 帧环；LVGL 任务负责通过 5 ms timer 把最新完成帧设置到 LVGL image。两者不在同一线程直接操作 LVGL 对象。

### 7.2 首帧和尺寸

源打开后先读取第一帧并调用 `jpeg_dec_parse_header()` 得到宽高，然后 rewind 回第一帧。播放器分配三块 16 字节对齐的 PSRAM RGB565 缓冲。142x428 时：

```text
单帧：142*428*2 = 121552 字节
三帧：364656 字节
```

创建 LVGL image 前先清零 `buf[0]`，并将 `present_idx`、`last_presented` 初始化为 `-1`，避免首帧解码完成前显示随机内存。

### 7.3 三帧环和最新帧策略

解码任务使用 `wr` 写索引；解码完成后先发布 `present_idx=wr`，再递增 `wr`。LVGL timer 读取 `present_idx`，若与 `last_presented` 不同则把 image 指向对应 `lv_image_dsc_t`。

如果 LVGL 落后，多个已完成帧不会排队，而是直接呈现最新帧，中间帧被丢弃。这可以防止播放延迟不断累积，但会在 SPI/LVGL 忙时牺牲帧完整性。

写索引追上 `last_presented` 时，解码任务等待 `vTaskDelay(1)`。当前 FreeRTOS tick 为 100 Hz，因此 1 tick 约 10 ms；这类延时不能写成可能变成 0 tick 的小毫秒数。

### 7.4 FPS 限速

播放器默认 24 FPS，成功打开源后从 `avih.dwMicroSecPerFrame` 取 FPS。因为 `CONFIG_FREERTOS_HZ=100` 的 tick 量化为 10 ms，播放器使用 `esp_timer` 一次性定时器和任务通知进行微秒级等待，而不是完全依赖 `vTaskDelay()`。

当解码轻微落后时不会忙等；会使用约 1 ms 的精确睡眠让 CPU1 IDLE 任务运行，避免高优先级解码任务饿死任务看门狗。严重落后时会记录丢帧/追赶行为，目标是恢复实时而不是积累延迟。

### 7.5 停止和资源所有权

成功传入 `mjpeg_player_start()` 后，播放器接管 intro/loop 源的 `ctx`，停止时关闭源、JPEG 解码器、帧缓冲和 esp_timer。播放器停止方负责在 LVGL 上下文删除 image 和 present timer；解码任务只负责自身资源和源清理。

停止等待最长 30 秒。当前代码的维护风险是：如果任务确实未退出而停止函数仍继续释放播放器对象，可能形成 use-after-free。因此播放器任务若出现死锁或不可退出，应优先调查锁顺序、SD 读取和 JPEG 解码，而不是简单提高超时。

## 8. ADC 按键和电池

### 8.1 按键

GPIO1 / ADC1_CH0 使用 68K 上拉和 10K、20K、30K、40K 下拉分压。实测值和当前映射：

| 原始值 | 按键 |
|---:|---|
| `<728` | UP |
| `728..1091` | DOWN |
| `1092..1383` | ENTER |
| `1384..2804` | BACK |
| `>=2805` | NONE |

`adc_keys` 任务固定 CPU0、优先级 6、栈 4096、10 ms 采样。连续 4 次得到同一候选值才更新稳定状态，约 40 ms 去抖。只有从 NONE 进入具体键时产生一次按下事件；释放不会重复触发。

ADC 按键初始化创建 ADC1 unit 和 LVGL `LV_INDEV_TYPE_KEYPAD`，将 UP/DOWN/ENTER/BACK 映射到 `LV_KEY_UP`、`LV_KEY_DOWN`、`LV_KEY_ENTER`、`LV_KEY_ESC`。电池模块通过 `adc_keys_get_unit()` 复用同一个 ADC1 unit。

### 8.2 电池

GPIO4 / ADC1_CH3，两个 68K 分压，代码按 `Vbat=Vadc*2` 估算。当前实现近似为：

```c
mv = raw * 3300 / 4095 * 2;
```

它没有使用 ADC calibration API，属于粗略线性估算，且整数除法有截断误差。播放器低电提示阈值约 3435 mV；高于 4200 mV 视为充电。菜单电池图标把 3400 mV 映射为 0%、4100 mV 映射为 100%，充电状态显示脉冲动画。

## 9. UI 模块具体实现

### 9.1 `app.c`

`app_init()` 在 LVGL 锁内复制内嵌字体包装、初始化动画源和电池源、创建屏幕背景、获得 keypad、创建 group、尝试 TTF fallback、创建 player/menu，并设置默认上下文为 `CTX_PLAYER`。

播放器、菜单和子页各自拥有 LVGL group。应用层只负责上下文切换、方向导航和 ESC 统一行为；ENTER 交给当前焦点对象回调。

### 9.2 `player.c`

播放器页面的层级为：视频容器、全屏透明 catcher、充电框、低电框、扩列 overlay、调试动画名、内存标签和黑屏过渡层。播放器每 500 ms 查询 WiFi 设备列表，只要设备距离不大于设定阈值就显示扩列指示器。

调试选项包括 LVGL 性能监控、动画名和内存信息，默认值会被 NVS 覆盖。内存标签显示内部 RAM 和 PSRAM 可用量。动画索引当前启动时固定为 0；虽然 `settings_store` 有 `anim_idx` API，但 `player_load_settings()` 当前没有使用它。

### 9.3 `menu.c`

菜单为 142x428 全屏不透明对象，焦点色为暗红 `#A00000`。当前菜单项：

```text
动画列表 / 设置 / 手机同步 / 扩列 / 扩列图 / 碰一碰 / 设备信息
```

菜单和所有子页在启动时一次性创建，随后使用隐藏/显示。动画列表最多创建 64 个对象，数据源最多 33 个条目。动画上传完成只设置 dirty 标记；下一次进入动画列表时在 LVGL 上下文重扫并重建。扩列图同理，释放旧 PSRAM 像素缓冲后重新加载 `/sd/friend.raw`。

菜单打开或子页可见时通过 `mjpeg_player_set_cover()` 将视频 cover 设置为全屏，关闭后清空 cover。该设计依赖菜单/子页全屏不透明；未来若改为局部透明浮层，cover 逻辑必须重新设计。

### 9.4 电池和扩列覆盖层

`battery_widget` 使用 24x14 canvas 自绘电池轮廓、填充和充电文字，每 500 ms 更新。`friend_overlay` 使用顶部圆点或 `LV_SYMBOL_DOWN` 箭头，颜色可选绿、红、蓝、橙、白、青。对象创建后隐藏，active 时仅显示当前样式对象。

### 9.5 NVS 设置

namespace 为 `epass`，当前 key：

| key | 含义 |
|---|---|
| `rf_enabled` | 射频开关 |
| `bl_pct` | 亮度 1-100% |
| `friend_enabled` | 扩列扫描开关 |
| `friend_style` | 圆点/箭头 |
| `friend_color` | 指示颜色 |
| `friend_dist` | 触发距离 |
| `dbg_perf` | 性能监控 |
| `dbg_anim` | 显示动画名 |
| `dbg_mem` | 显示内存 |
| `anim_idx` | 预留，当前播放启动未使用 |

设置修改采用 write-through：`nvs_set_i32()` 后立即 `nvs_commit()`。亮度还兼容旧 `brightness` 0-3 档位并迁移到百分比。模块没有 mutex，假设调用发生在启动流程或 LVGL 上下文。

## 10. WiFi 发现

### 10.1 APSTA

`wifi_discovery_init()` 创建 AP 和 STA netif，设置 `WIFI_MODE_APSTA`。AP 为开放网络、信道 1、最多 4 个客户端，SSID 为：

```text
epass-<设备名>
```

固定 AP 地址：

```text
192.168.4.1/24，网关也是 192.168.4.1
```

射频总开关使用 `esp_wifi_start()` / `esp_wifi_stop()`，不是仅停止扫描。关闭时保持发现逻辑状态，重新开启后如果发现功能仍启用会恢复扫描。

### 10.2 扫描和设备表

扫描任务 `wifi_scan`：优先级 3、栈 4096、约 2500 ms 一轮，主动扫描所有信道，过滤 `epass-` 前缀。最多保存 16 台设备；设备 10 秒未出现即删除。RSSI 使用 3 样本滑动平均。

距离分档：

```text
rssi > -40       贴身
-55 <= rssi      很近
-70 <= rssi      附近
-85 <= rssi      较远
rssi < -85       未知
```

设备查询返回结构体拷贝并由 mutex 保护。扫描回调运行在扫描任务上下文，不能直接操作 LVGL。

### 10.3 扫描暂停和碰一碰子网

`wifi_discovery_pause_scan()`/`resume_scan()` 使用引用计数，支持手机同步和碰一碰的嵌套暂停。手机同步启动时暂停扫描以稳定 AP。

碰一碰发送方 STA 连接另一台同样为 `192.168.4.1` 的 AP 后，将本机 AP 临时改为 `192.168.200.1`，避免 lwIP 将对端地址路由回本机；发送结束恢复 `192.168.4.1`。切换期间连接本机 AP 的手机可能暂时无法访问原地址。

## 11. 碰一碰 TCP 协议

### 11.1 角色和资源

模块创建 `bump` worker：优先级 4、栈 8192、命令队列长度 4。TCP 端口为 8080。接收方在 AP 上监听；发送方 STA 连接对端 AP。设备同一时间只处理一个发送/接收流程。

### 11.2 EPF1 线格式

所有整数小端，严格布局：

```text
固定头 10 字节
  0..3  magic = "EPF1"
  4     version = 1
  5     file_count (1..4)
  6..7  reserved
  8..9  name_len
发送方设备名 name_len 字节
描述符 × file_count
  flen  1 字节
  fname flen 字节
  size  4 字节小端
payload × file_count（按描述符顺序）
发送方 shutdown(SHUT_WR)
接收方返回 1 字节 ACK
```

当前发送方固定发送两个文件，必须先发送全部描述符，再发送全部 payload：

```text
friend.raw：121552 字节
meta.json：设备元数据
```

ACK：`0x00` 成功，`0x01` 写入失败，`0x02` 数据无效。ACK 丢失时发送方可能显示“成功(未确认)”。协议没有加密、签名或身份认证，接收方也只对 `friend.raw` 长度和 meta JSON 语法做基本校验。

### 11.3 发送流程

1. 检查 SD 和 `/sd/friend.raw` 是否存在且恰为 121552 字节。
2. 读取并包装 `/sd/meta.json`。
3. 暂停扫描。
4. STA 连接 `epass-<peer>`，等待 GOT_IP，最长约 10 秒。
5. 读取 STA 网关作为对端 AP IP。
6. 切换本机 AP 到 192.168.200.1。
7. TCP 连接对端 8080，发送头、描述符和 payload。
8. `shutdown(SHUT_WR)` 后等待 ACK。
9. 断开 STA，恢复本机 AP 和扫描，清除 busy 状态。

### 11.4 接收流程

1. 页面进入时监听 `INADDR_ANY:8080`。
2. 读取并校验 EPF1 固定头、版本、文件数量和设备名长度。
3. 先读取所有文件描述符。
4. `friend.raw` 必须恰为 121552 字节并分配 PSRAM；meta 最大 32 KiB；未知文件最大 256 KiB。
5. 收完后检查 raw 是否存在、meta 若存在是否为合法 JSON。
6. 保存到 `/sd/download/<清理后的设备名>/`。
7. raw 写失败返回失败 ACK；当前 meta 写失败可能仍保留 raw 并返回成功。
8. 返回 ACK、关闭连接、恢复扫描。

设备名目录只保留 `[A-Za-z0-9._-]`，其他字符替换为 `_`，最多 24 字符。

## 12. 手机 HTTP 同步 API

### 12.1 生命周期

`phone_sync_start()` 仅在菜单进入“手机同步”时启动 HTTP server，`phone_sync_stop()` 在离开时停止。服务使用 `esp_http_server`，端口 80、栈 8192、最多 8 个 URI handler。启动时暂停 WiFi 扫描，停止时恢复。

手机连接开放热点 `epass-<设备名>` 后固定访问：

```text
http://192.168.4.1
```

### 12.2 API 表

| 方法 | 路径 | 请求体 | 行为 |
|---|---|---|---|
| GET | `/api/status` | 无 | 返回设备、SD、动画和扩列图状态 |
| POST | `/api/anim/<urlencoded名>?intro=0\|1` | AVI 原始字节 | 写 `loop.avi` 或 `intro.avi`，重扫动画 |
| POST | `/api/friend.raw` | 恰好 121552 字节 RGB565 LE | 写 `/sd/friend.raw` |
| POST | `/api/meta` | JSON | 更新 name/bio，可能要求重启 |
| POST | `/api/reboot` | 无 | 发送响应后重启 |

所有上传要求有效 `Content-Length`，HTTP server 代码按长度流式接收，不应依赖 chunked body。

### 12.3 `/api/status`

返回字段：

```json
{
  "device_name": "alice",
  "bio": "简介",
  "has_friend_raw": true,
  "sd_mounted": true,
  "sd_total_kb": 29400,
  "sd_free_kb": 8000,
  "animations": ["开机默认", "动画1"]
}
```

SD 空间查询失败时空间字段可能省略。动画列表来自 `anim_source`。

### 12.4 动画上传

目录名先 percent-decode UTF-8，再要求非空、最多 32 字节、不能含 `/`、反斜杠、控制字符或 `..`。`intro=1` 写 `/sd/<name>/intro.avi`，否则写 `loop.avi`。

当前固件只接收时检查前 12 字节为 `RIFF` 和 `AVI `，随后重扫动画。它没有在 HTTP 层完整检查 `movi`、MJPEG 编码、帧大小、progressive JPEG、总文件大小或 SD 剩余空间，因此接口不是完整的媒体安全校验器。上传端必须先用 hosttool 兼容性检查。当前文件直接以目标路径 `wb` 写入，断电/中断可能留下半截文件。

### 12.5 friend.raw 上传

只检查 body 长度必须为 121552 字节，然后直接写 `/sd/friend.raw`，完成后设置菜单 dirty 标记。固件不校验像素内容或图像格式；文件更新也不是临时文件加原子 rename。

### 12.6 元数据和重启

请求 JSON 支持：

```json
{"name":"新名","bio":"新简介"}
```

设备名只保留 `[A-Za-z0-9._-]`，最多 24 字符；简介为 UTF-8，最多 127 字节。写入 `/sd/meta.json` 后，设备名变化需要重启才会更新 AP SSID。`/api/reboot` 用于触发重启。当前实现对仅修改 bio 的响应字段存在返回当前 name 不完整的边界，客户端应以重启后的 `/api/status` 为准。

## 13. 任务、内存和实时性

| 任务/执行体 | CPU | 优先级 | 栈/周期 | 主要职责 |
|---|---:|---:|---:|---|
| `app_main` | CPU0 | IDF | 3584 B 左右 | 一次性初始化 |
| LVGL port | 由组件管理 | 组件配置 | 组件配置 | UI、刷新和 timer |
| `adc_keys` | CPU0 | 6 | 4096 B / 10 ms | ADC 按键采样去抖 |
| `wifi_scan` | 默认 | 3 | 4096 B / 2500 ms | 扫描和设备表 |
| `bump` | 默认 | 4 | 8192 B | TCP/SD 串行传输 |
| `mjpeg_dec` | CPU1 | 10 | 12288 B | JPEG 解码和帧生产 |
| HTTP server | 组件管理 | 组件配置 | 8192 B | 手机同步 |

主要大块内存：

- LVGL 双全屏缓冲：每块 121552 字节，通常在 PSRAM 且用于 DMA；
- MJPEG 三帧环：142x428 时 364656 字节，PSRAM；
- SD TTF 16/24 px 各 128 字形缓存；
- 碰一碰 raw 接收：121552 字节 PSRAM；
- meta：最大 32 KiB；未知文件：临时最多 256 KiB。

`CONFIG_FREERTOS_HZ=100` 意味着一个 tick 通常为 10 ms。`pdMS_TO_TICKS(<10)` 可能得到 0，从而 `vTaskDelay(0)` 不会真正睡眠并可能触发看门狗。新增代码必须确保延时至少为 1 tick；需要 1 ms 级节拍时使用 `esp_timer`。

## 14. 内容制作和文件校验

当前推荐使用 `hosttool/`：

```text
hosttool/core/avi_packer.py
hosttool/core/avi_inspect.py
```

它们使用 ffmpeg 生成和检查 AVI/MJPEG，默认目标是 142x428、24 FPS，并检查 `movi` 位置、AVI 结构、JPEG 尺寸、baseline/progressive、单帧 64 KiB 和音频等兼容性条件。生成视频时应使用 baseline 兼容参数，去除音频，不能生成 progressive JPEG。

图片转扩列图应生成恰好：

```text
142 * 428 * 2 = 121552 字节
RGB565 little-endian
```

旧的 `scripts/mp42mjpeg.py`、`scripts/inspect_mjpeg.py` 和旧 `.mjpeg` 资料属于历史格式工具，不应作为当前固件文件生成路径。

## 15. 错误处理和降级策略

### 硬错误

显示 SPI/panel、LVGL port、ADC 按键、网络基础栈和 NVS 最终初始化等基础设施通常使用 `ESP_ERROR_CHECK()` 或直接返回失败。这些故障可能停止启动或使系统无法正常交互。

### 软错误

SD 未插入、SD 字体不存在、WiFi discovery/碰一碰/手机同步不可用通常记录 warning 后继续显示和播放 Flash 默认动画。SD 缺失意味着 SD 动画、字体、friend.raw 和上传功能不可用。

## 16. 风险、限制与维护要求

1. AVI 解析器是项目专用轻量顺序扫描器，不是完整的安全 RIFF 解析器；网络来源 AVI 必须先经 hosttool 检查。
2. HTTP 动画上传只有浅层 RIFF/AVI 头校验，没有总大小、帧数、movi、JPEG 和空间的完整检查。
3. HTTP 和 friend.raw 直接写目标文件，不是原子更新；断电可能留下半文件。
4. SD 热插拔、自动重新挂载和播放恢复不是完整支持场景；系统假定 SD 在启动时已插入。
5. WiFi AP 开放、HTTP 无认证，碰一碰无加密和身份认证，不适合承载敏感资料。
6. `friend.raw` 仅按长度校验，内容不会被验证。
7. SD 源路径上下文为 128 字节，上层目录路径为 260 字节，内容工具必须执行 UTF-8 字节长度检查。
8. `settings_store`、`sd_card` 引用计数和动画源数组依赖调用上下文，没有全局线程安全保护。
9. 播放器停止等待超时后释放对象存在潜在 use-after-free 风险，应优先排查解码任务为何未退出。
10. 电源 LDO 不足会造成随机内存损坏、重启和看似堆越界的现象；出现随机故障时先检查 3.3 V 供电和电源完整性。

## 17. 故障排查

### 无画面或颜色异常

检查 SPI 引脚、GPIO26-37 是否被误接、80 MHz mode 0、NV3007 gap 14、RGB565 `swap_bytes=1`、MADCTL 是否由 mirror 控制。确认背光 GPIO3 和 LEDC 输出正常。

### 中文显示方块

确认 `CONFIG_LV_USE_FONT_COMPRESSED=y`；静态新文字是否加入两个字体的 symbols；动态中文是否已将 `/sd/fonts/simhei.ttf` 放入 SD。

### SD 动画不出现

确认 SD 已挂载、目录位于 `/sd/` 一级、存在 `loop.avi` 而不是 `loop.mjpeg`，路径长度不超过 SD 源限制，并确认构建启用 `CONFIG_EPASS_MJPEG_SOURCE_SD=y`。

### AVI 能上传但不能播放

使用 `hosttool/core/avi_inspect.py` 检查 `RIFF/AVI`、`LIST movi`、MJPEG `00dc`、baseline JPEG、尺寸和单帧大小。HTTP 接口当前只做浅层头检查，上传成功不等于播放兼容。

### 按键误触发

用串口查看 GPIO1 原始 ADC 值，确认 68K 上拉和各下拉阻值；检查阈值是否覆盖实际值，避免 ADC 供电噪声超过去抖窗口。

### 随机重启或视频卡死

先检查 3.3 V LDO 瞬态能力、PSRAM/Flash 供电和 GPIO26-37 连接。随后查看 `mjpeg_dec` 停止、SD 读取、JPEG 解码和 LVGL 锁顺序；不要把所有随机内存问题首先归因于播放器。

### 碰一碰显示连接失败

确认双方 WiFi 射频已开启、对端 SSID 是 `epass-<设备名>`、双方 SD 和 `friend.raw` 存在；观察发送期间本机 AP 是否临时变为 `192.168.200.1`，结束后是否恢复 `192.168.4.1`。

## 18. 维护清单

新增 UI 文字：更新 `font_cn_16.c` 和 `font_cn_24.c`。

新增动画格式或编码参数：同步修改 Flash 源、SD 源、hosttool inspector、HTTP 浅层校验和本文 AVI 约束。

新增网络文件：同时更新碰一碰描述符上限、接收大小限制、ACK 语义和手机 API。

修改 LVGL 对象：确认所有非 LVGL 线程访问都通过 `lvgl_port_lock()`，并检查播放器停止时是否先释放锁。

修改延时：确认 `CONFIG_FREERTOS_HZ=100` 下不会产生 0 tick；需要高精度等待使用 `esp_timer`。

替换内嵌动画：检查 `factory` 4 MiB 应用分区容量和 `movi`/单帧/尺寸兼容性。

修改 SD 布局：同步 `anim_source.c`、`phone_sync.c`、`bump_transfer.c`、菜单显示和 hosttool 输出目录。
