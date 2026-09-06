# EPASS 固件文档完整索引

本索引提供五种阅读路径：按手册章节、按任务场景、按源码模块、按通信协议和按持久化数据。所有描述以当前 AVI/MJPEG 固件为准。

## 1. 核心文档

| 文档 | 适用读者 | 内容 |
|---|---|---|
| [固件技术手册](firmware-technical-manual.md) | 固件开发、维护、调试人员 | 从启动到网络协议的完整实现说明 |
| [模块与 API 速查](module-reference.md) | 需要快速定位源码的人 | 文件职责、关键接口和实际编译资产 |
| [文档说明](README.md) | 第一次阅读项目的人 | 当前技术基线和文档约定 |

## 2. 技术手册目录

1. [文档范围与当前基线](firmware-technical-manual.md#1-文档范围与当前基线)
2. [系统架构](firmware-technical-manual.md#2-系统架构)
3. [工程、构建和分区](firmware-technical-manual.md#3-工程构建和分区)
4. [硬件和显示驱动](firmware-technical-manual.md#4-硬件和显示驱动)
5. [SD 卡、文件系统和字体](firmware-technical-manual.md#5-sd-卡文件系统和字体)
6. [AVI/MJPEG 动画格式与播放源](firmware-technical-manual.md#6-avimjpeg-动画格式与播放源)
7. [MJPEG 播放器实时实现](firmware-technical-manual.md#7-mjpeg-播放器实时实现)
8. [ADC 按键和电池](firmware-technical-manual.md#8-adc-按键和电池)
9. [UI 模块具体实现](firmware-technical-manual.md#9-ui-模块具体实现)
10. [WiFi 发现](firmware-technical-manual.md#10-wifi-发现)
11. [碰一碰 TCP 协议](firmware-technical-manual.md#11-碰一碰-tcp-协议)
12. [手机 HTTP 同步 API](firmware-technical-manual.md#12-手机-http-同步-api)
13. [任务、内存和实时性](firmware-technical-manual.md#13-任务内存和实时性)
14. [内容制作和文件校验](firmware-technical-manual.md#14-内容制作和文件校验)
15. [错误处理和降级策略](firmware-technical-manual.md#15-错误处理和降级策略)
16. [风险、限制与维护要求](firmware-technical-manual.md#16-风险限制与维护要求)
17. [故障排查](firmware-technical-manual.md#17-故障排查)
18. [维护清单](firmware-technical-manual.md#18-维护清单)

## 3. 按任务场景阅读

| 场景 | 建议阅读 |
|---|---|
| 第一次理解固件 | [系统架构](firmware-technical-manual.md#2-系统架构) -> [任务与内存](firmware-technical-manual.md#13-任务内存和实时性) -> [模块速查](module-reference.md) |
| 搭建硬件 | [引脚表](firmware-technical-manual.md#41-引脚表) -> [NV3007 初始化](firmware-technical-manual.md#42-nv3007-初始化) -> [ADC 按键和电池](firmware-technical-manual.md#8-adc-按键和电池) |
| 构建和烧录 | [实际验证环境](firmware-technical-manual.md#31-实际验证环境) -> [关键配置](firmware-technical-manual.md#33-关键配置) -> [分区表](firmware-technical-manual.md#34-分区表) |
| 制作动画 | [AVI 结构](firmware-technical-manual.md#61-固件支持的-avi-结构) -> [内容约束](firmware-technical-manual.md#63-内容约束) -> [内容制作](firmware-technical-manual.md#14-内容制作和文件校验) |
| 调试播放卡顿 | [播放器实时实现](firmware-technical-manual.md#7-mjpeg-播放器实时实现) -> [任务与内存](firmware-technical-manual.md#13-任务内存和实时性) -> [故障排查](firmware-technical-manual.md#17-故障排查) |
| 修改菜单或按键 | [UI 状态机](firmware-technical-manual.md#23-ui-上下文状态机) -> [UI 模块](firmware-technical-manual.md#9-ui-模块具体实现) -> [按键](firmware-technical-manual.md#81-按键) |
| 修改字体 | [字体链](firmware-technical-manual.md#53-字体链) -> [维护清单](firmware-technical-manual.md#18-维护清单) |
| 调试 WiFi 扩列 | [WiFi 发现](firmware-technical-manual.md#10-wifi-发现) -> [故障排查](firmware-technical-manual.md#17-故障排查) |
| 实现碰一碰客户端 | [EPF1 线格式](firmware-technical-manual.md#112-epf1-线格式) -> [发送流程](firmware-technical-manual.md#113-发送流程) -> [接收流程](firmware-technical-manual.md#114-接收流程) |
| 实现手机客户端 | [HTTP API](firmware-technical-manual.md#12-手机-http-同步-api) -> [风险边界](firmware-technical-manual.md#16-风险限制与维护要求) |
| 排查随机崩溃 | [任务与内存](firmware-technical-manual.md#13-任务内存和实时性) -> [风险限制](firmware-technical-manual.md#16-风险限制与维护要求) -> [随机重启](firmware-technical-manual.md#随机重启或视频卡死) |

## 4. 源码模块索引

### 4.1 启动和配置

| 源码 | 手册位置 |
|---|---|
| `main/app_main.c` | [启动顺序](firmware-technical-manual.md#22-启动顺序) |
| `main/CMakeLists.txt` | [组件依赖](firmware-technical-manual.md#32-组件依赖) |
| `main/idf_component.yml` | [实际验证环境](firmware-technical-manual.md#31-实际验证环境) |
| `main/Kconfig.projbuild` | [关键配置](firmware-technical-manual.md#33-关键配置) |
| `sdkconfig.defaults` | [关键配置](firmware-technical-manual.md#33-关键配置) |
| `partitions.csv` | [分区表](firmware-technical-manual.md#34-分区表) |

### 4.2 显示和输入

| 源码 | 手册位置 |
|---|---|
| `main/display/nv3007.c/.h` | [硬件和显示驱动](firmware-technical-manual.md#4-硬件和显示驱动) |
| `main/input/adc_keys.c/.h` | [按键](firmware-technical-manual.md#81-按键) |

### 4.3 视频播放

| 源码 | 手册位置 |
|---|---|
| `main/video/mjpeg_source.h` | [动画格式与播放源](firmware-technical-manual.md#6-avimjpeg-动画格式与播放源) |
| `main/video/avi_source_flash.c` | [Flash 源](firmware-technical-manual.md#64-flash-源) |
| `main/video/avi_source_sd.c` | [SD 源](firmware-technical-manual.md#65-sd-源) |
| `main/video/mjpeg_player.c/.h` | [播放器实时实现](firmware-technical-manual.md#7-mjpeg-播放器实时实现) |

### 4.4 UI、存储和字体

| 源码 | 手册位置 |
|---|---|
| `main/ui/app.c/.h` | [`app.c`](firmware-technical-manual.md#91-appc) |
| `main/ui/player.c/.h` | [`player.c`](firmware-technical-manual.md#92-playerc) |
| `main/ui/menu.c/.h` | [`menu.c`](firmware-technical-manual.md#93-menuc) |
| `main/ui/anim_source.c/.h` | [动画源和播放阶段](firmware-technical-manual.md#66-动画源和播放阶段) |
| `main/ui/battery_source.c/.h` | [电池](firmware-technical-manual.md#82-电池) |
| `main/ui/battery_widget.c/.h` | [电池和扩列覆盖层](firmware-technical-manual.md#94-电池和扩列覆盖层) |
| `main/ui/friend_overlay.c/.h` | [电池和扩列覆盖层](firmware-technical-manual.md#94-电池和扩列覆盖层) |
| `main/ui/sd_card.c/.h` | [SD 挂载](firmware-technical-manual.md#51-sd-挂载) |
| `main/ui/sd_font.c/.h` | [字体链](firmware-technical-manual.md#53-字体链) |
| `main/ui/settings_store.c/.h` | [NVS 设置](firmware-technical-manual.md#95-nvs-设置) |
| `main/ui/fonts.h` | [字体链](firmware-technical-manual.md#53-字体链) |
| `main/assets/font_cn_16.c` | [字体链](firmware-technical-manual.md#53-字体链) |
| `main/assets/font_cn_24.c` | [字体链](firmware-technical-manual.md#53-字体链) |

### 4.5 网络

| 源码 | 手册位置 |
|---|---|
| `main/wifi/wifi_discovery.c/.h` | [WiFi 发现](firmware-technical-manual.md#10-wifi-发现) |
| `main/wifi/bump_transfer.c/.h` | [碰一碰 TCP 协议](firmware-technical-manual.md#11-碰一碰-tcp-协议) |
| `main/wifi/phone_sync.c/.h` | [手机 HTTP 同步 API](firmware-technical-manual.md#12-手机-http-同步-api) |

## 5. 协议和接口索引

| 接口 | 地址/格式 | 说明 |
|---|---|---|
| WiFi AP | `epass-<设备名>` | 开放热点，信道 1，最多 4 客户端 |
| AP 地址 | `192.168.4.1/24` | 手机同步固定地址 |
| 碰一碰临时 AP | `192.168.200.1/24` | 发送期间避免路由冲突 |
| 碰一碰 TCP | `:8080`，`EPF1` | [完整线格式](firmware-technical-manual.md#112-epf1-线格式) |
| 手机同步 HTTP | `http://192.168.4.1:80` | [API 表](firmware-technical-manual.md#122-api-表) |
| 动画 | RIFF/AVI + MJPEG | [格式和限制](firmware-technical-manual.md#6-avimjpeg-动画格式与播放源) |
| 扩列图 | 142x428 RGB565 LE | 固定 121552 字节 |

## 6. HTTP 端点索引

| 方法 | URI | 手册位置 |
|---|---|---|
| GET | `/api/status` | [状态接口](firmware-technical-manual.md#123-apistatus) |
| POST | `/api/anim/<name>?intro=0\|1` | [动画上传](firmware-technical-manual.md#124-动画上传) |
| POST | `/api/friend.raw` | [扩列图上传](firmware-technical-manual.md#125-friendraw-上传) |
| POST | `/api/meta` | [元数据和重启](firmware-technical-manual.md#126-元数据和重启) |
| POST | `/api/reboot` | [元数据和重启](firmware-technical-manual.md#126-元数据和重启) |

## 7. 持久化数据索引

### 7.1 SD 文件

| 路径 | 格式 | 生产者/消费者 |
|---|---|---|
| `/sd/meta.json` | UTF-8 JSON | 手机同步写；启动、设备信息、碰一碰读 |
| `/sd/friend.raw` | 142x428 RGB565 LE | APP/HTTP 写；扩列图和碰一碰读 |
| `/sd/fonts/simhei.ttf` | TTF | 用户提供；`sd_font` 读 |
| `/sd/<动画名>/loop.avi` | AVI/MJPEG | hosttool/APP/HTTP 写；动画扫描和播放器读 |
| `/sd/<动画名>/intro.avi` | AVI/MJPEG | hosttool/APP/HTTP 写；播放器读一次 |
| `/sd/download/<设备名>/friend.raw` | RGB565 LE | 碰一碰接收方写 |
| `/sd/download/<设备名>/meta.json` | UTF-8 JSON | 碰一碰接收方写 |

### 7.2 NVS 键

namespace：`epass`。

| key | 含义 |
|---|---|
| `rf_enabled` | WiFi 射频启用状态 |
| `bl_pct` | 背光百分比 |
| `friend_enabled` | 扩列发现开关 |
| `friend_style` | 扩列指示器样式 |
| `friend_color` | 扩列指示器颜色 |
| `friend_dist` | 扩列触发距离 |
| `dbg_perf` | LVGL 性能监控 |
| `dbg_anim` | 动画名叠加 |
| `dbg_mem` | 内存叠加 |
| `anim_idx` | 预留动画索引，当前启动未使用 |
| `brightness` | 旧亮度档位，仅用于迁移 |

## 8. 硬件参数索引

| 项目 | 参数 | 详细说明 |
|---|---|---|
| LCD | 142x428 RGB565 | [显示驱动](firmware-technical-manual.md#4-硬件和显示驱动) |
| LCD SPI | MOSI38/SCK39/DC40/RST41/CS42 | [引脚表](firmware-technical-manual.md#41-引脚表) |
| 背光 | GPIO3，LEDC 5 kHz，13 bit | [背光](firmware-technical-manual.md#44-背光) |
| SDMMC | D3=9/CMD=10/CLK=11/D0=12/D1=13/D2=46 | [SD 挂载](firmware-technical-manual.md#51-sd-挂载) |
| 按键 ADC | GPIO1 / ADC1_CH0 | [按键](firmware-technical-manual.md#81-按键) |
| 电池 ADC | GPIO4 / ADC1_CH3 | [电池](firmware-technical-manual.md#82-电池) |
| Flash/PSRAM 禁用 IO | GPIO26-37 | 不得连接外设 |

## 9. 限制和容量索引

| 资源/输入 | 当前限制 |
|---|---:|
| SD 动画目录 | 32 个 |
| 总动画条目 | 33 个，含 Flash 默认动画 |
| 菜单动画对象 | 64 个 |
| 附近设备表 | 16 台 |
| AP 客户端 | 4 台 |
| SD AVI 单帧 JPEG | 64 KiB |
| JPEG 最大尺寸 | 640x480 |
| `movi` 查找区域 | SD 文件前 64 KiB |
| SD AVI 源路径 | 127 字节有效内容 |
| `friend.raw` | 121552 字节 |
| 碰一碰 meta | 最大 32 KiB |
| 碰一碰未知文件 | 最大 256 KiB，接收后丢弃 |
| HTTP meta body | 小于 512 字节 |
| factory 分区 | 4 MiB |
| FreeRTOS tick | 100 Hz，约 10 ms |

## 10. 快速故障入口

- [无画面或颜色异常](firmware-technical-manual.md#无画面或颜色异常)
- [中文显示方块](firmware-technical-manual.md#中文显示方块)
- [SD 动画不出现](firmware-technical-manual.md#sd-动画不出现)
- [AVI 能上传但不能播放](firmware-technical-manual.md#avi-能上传但不能播放)
- [按键误触发](firmware-technical-manual.md#按键误触发)
- [随机重启或视频卡死](firmware-technical-manual.md#随机重启或视频卡死)
- [碰一碰显示连接失败](firmware-technical-manual.md#碰一碰显示连接失败)
