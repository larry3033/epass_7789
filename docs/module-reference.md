# 固件模块与 API 速查

导航：[完整索引](index.md) | [固件技术手册](firmware-technical-manual.md) | [文档说明](README.md)

本文件是源文件级索引；实现细节和时序见 [固件技术手册](firmware-technical-manual.md)。

## 入口与构建

| 文件 | 职责 | 关键接口/符号 |
|---|---|---|
| `main/app_main.c` | 一次性初始化整个系统，随后返回 | `app_main()` |
| `main/CMakeLists.txt` | 注册源码、依赖和内嵌 AVI | `idf_component_register()` |
| `main/idf_component.yml` | 声明 LVGL、显示端口、JPEG、cJSON 依赖 | 组件版本范围 |
| `main/Kconfig.projbuild` | 定义项目选项 | `CONFIG_EPASS_MJPEG_SOURCE_SD` |
| `sdkconfig.defaults` | 默认芯片、内存、LVGL、WiFi 配置 | `CONFIG_*` |
| `partitions.csv` | NVS、PHY、factory、备用 fonts 分区 | 分区偏移与大小 |

## 显示与输入

| 文件 | 职责 | 关键接口 |
|---|---|---|
| `main/display/nv3007.h` | 分辨率、引脚和显示驱动 API 定义 | `nv3007_init()`、`nv3007_set_brightness()` |
| `main/display/nv3007.c` | 自定义 `esp_lcd_panel_t`、SPI、寄存器初始化、LEDC 背光 | `panel_nv3007_*()` |
| `main/input/adc_keys.h` | 按键枚举和输入 API | `adc_keys_init()`、`adc_keys_get_indev()` |
| `main/input/adc_keys.c` | GPIO1 ADC 分压、去抖、LVGL keypad | `adc_key_read_cb()` |

## 视频

| 文件 | 职责 | 关键接口 |
|---|---|---|
| `main/video/mjpeg_source.h` | Flash/SD AVI 源的统一函数表 | `mjpeg_source_t` |
| `main/video/avi_source_flash.c` | 内嵌 `sintro.avi` / `sloop.avi` 的 XIP 顺序解析 | `avi_source_flash_init_*()` |
| `main/video/avi_source_sd.c` | FATFS AVI 流式读取和 64 KiB 单帧限制 | `avi_source_sd_init()` |
| `main/video/mjpeg_player.h` | 播放器生命周期和显示控制 API | `mjpeg_player_start()`、`mjpeg_player_stop()` |
| `main/video/mjpeg_player.c` | CPU1 JPEG 解码、三帧 PSRAM 环、FPS 限速、LVGL 呈现 | `player_task()`、`mjpeg_present_timer_cb()` |

## UI、存储与字体

| 文件 | 职责 | 关键接口 |
|---|---|---|
| `main/ui/app.h/.c` | 播放器/菜单/子页上下文和按键路由 | `app_handle_esc()`、`app_handle_nav_key()` |
| `main/ui/player.h/.c` | 播放器页面、提示框、调试叠加、扩列轮询 | `player_set_animation()` |
| `main/ui/menu.h/.c` | 菜单、动画列表、设置和全部子页面 | `menu_create()`、`sub_open()` |
| `main/ui/anim_source.h/.c` | Flash 默认动画和 SD 一级目录扫描 | `anim_source_rescan()` |
| `main/ui/battery_source.h/.c` | ADC1_CH3 电池电压估算 | `battery_source_get_voltage_mv()` |
| `main/ui/battery_widget.h/.c` | 菜单电池图标和充电脉冲 | `battery_widget_create()` |
| `main/ui/friend_overlay.h/.c` | 扩列圆点/箭头覆盖层 | `friend_overlay_set_active()` |
| `main/ui/sd_card.h/.c` | SDMMC/FATFS 挂载、引用计数和空间查询 | `sd_card_mount()` |
| `main/ui/sd_font.h/.c` | `/sd/fonts/simhei.ttf` Tiny TTF fallback | `sd_font_init()` |
| `main/ui/settings_store.h/.c` | NVS `epass` namespace 写穿配置 | `settings_load_*()` / `settings_save_*()` |
| `main/ui/fonts.h` | 内嵌 `cn16`、`cn24` 字体声明 | `extern const lv_font_t` |
| `main/assets/font_cn_16.c` | 16 px 压缩中文子集 | `cn16` |
| `main/assets/font_cn_24.c` | 24 px 压缩中文子集 | `cn24` |

## 网络

| 文件 | 职责 | 关键接口 |
|---|---|---|
| `main/wifi/wifi_discovery.h/.c` | APSTA、周期扫描、RSSI 平滑、射频启停、AP 子网切换 | `wifi_discovery_*()` |
| `main/wifi/bump_transfer.h/.c` | TCP 8080 碰一碰、EPF1 线协议、文件收发 | `bump_transfer_*()` |
| `main/wifi/phone_sync.h/.c` | HTTP 80 手机同步 API | `phone_sync_start()` / `phone_sync_stop()` |

## 实际编译与备用资产

当前 `main/CMakeLists.txt` 实际编译/嵌入的是 `font_cn_16.c`、`font_cn_24.c`、`sintro.avi`、`sloop.avi`。仓库中的 `font_gb2312_*.bin`、`fonts_combined.bin`、`assets/mpy_discovery_test.py` 没有被当前 CMake 使用；`fonts` 分区也没有当前运行时代码读取。
