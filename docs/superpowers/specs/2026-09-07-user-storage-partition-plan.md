# 内置 FLASH 用户分区迁移计划

日期：2026-09-07
状态：待批准

## 1. 背景与目标

当前所有用户可定制数据（开机动画、扩列图、个人简介、字体）依赖 SD 卡；字体全量 APHT.ttf（2.1MB）和 sintro.avi（0.5MB）内嵌在 factory 应用分区内（EMBED_FILES，XIP 只读）。

**本次迁移目标**：在内部 flash 划出用户可读写分区（WiFi 上传通道），保证**无 SD 卡也能最低程度使用**设备（可显示、有开机动画、可自定义扩列图/简介）。

**明确不做**：

- 循环动画包 `/sd/anims/` 与 `POST /api/anim/*` 维持 SD 不动（体量无上限）
- 不引入 USB MSC、不引入 lv_font_conv 位图字库（废弃路线）
- 不做 OTA

## 2. 决策记录

| 决策点 | 结论 |
|---|---|
| 用户读写通道 | WiFi 上传（扩展 phone_sync HTTP API） |
| 分区策略 | factory 保留 6MB；新增 storage 分区 ~9.9MB |
| 字体兜底 | 内嵌**子集 TTF**（pyftsubset 生成，Tiny TTF data 模式渲染，同一条渲染路径） |
| 用户字体 | `/user/fonts/*.ttf` 存在则优先，全量字库放用户分区 |
| 开机动画 | `/user/boot/boot.avi` → `/sd/boot/boot.avi` → 内嵌 sintro.avi |
| SD 相关行为 | 下载动画包（/api/anim）仍瞄准 SD |

## 3. 分区布局（partitions.csv）

```
# Name,   Type, SubType, Offset,   Size,      Flags
nvs,      data, nvs,     0x9000,   0x6000,
phy_init, data, phy,     0xf000,   0x1000,
factory,  app,  factory, 0x10000,  0x600000,
storage,  data, fat,     0x610000, 0x9F0000,
```

- factory：0x10000 起 6MB（现固件 4.1MB，保留内嵌 sintro.avi + 子集 TTF 后约 1.9MB 纯代码 + 0.8MB 资源）
- storage：0x610000 起 0x9F0000（~9.94MB），到 16MB 末尾，无空闲浪费
- **注意**：factory 缩小（8MB→6MB）意味着烧录时必须 `erase` 后重烧，不能原地覆盖（旧 8MB 固件尾部与新 storage 分区重叠）

## 4. 挂载层：`ui/user_storage.c`（新增，仿 sd_card.c）

- `esp_vfs_fat_spiflash_mount_rw_wl()` 挂载 WL 卷到 `/user`，分区标签 `"storage"`
- `format_if_mount_failed = true`（首次启动自动格式化）
- 开机 `app_main` 挂载一次，**常驻不卸载**（内部 flash 无热插拔问题；与 SD 的挂起/恢复模式不同）
- 接口：`user_storage_init() / user_storage_is_mounted()`
- CMake 依赖追加 `wear_levelling`（fatfs 已在依赖中）

## 5. 各数据项读写优先级

| 数据项 | 读优先级 | 写入方 |
|---|---|---|
| 开机动画 | `/user/boot/boot.avi` → `/sd/boot/boot.avi` → 内嵌 sintro.avi | POST /api/boot.avi → `/user` |
| 扩列图 | `/user/friend.raw` → `/sd/friend.raw` → 无 | POST /api/friend.raw → `/user`；碰一碰接收 → `/user` |
| meta.json（名字/简介） | `/user/meta.json` → `/sd/meta.json` → 默认 | POST /api/meta → `/user`；碰一碰接收 → `/user` |
| 字体 | `/user/fonts/*.ttf` → `/sd/fonts/*.ttf` → 内嵌子集 TTF | **新增** POST /api/font → `/user/fonts/APHT.ttf`；DELETE 删除回退 |
| 循环动画包 | `/sd/anims/`（不动）→ 内嵌 sintro.avi 兜底 | POST /api/anim/* → `/sd`（不动） |

## 6. 子集 TTF 构建链（新增 `tools/` 脚本）

1. `tools/extract_charset.py`：扫描 `main/ui/`、`main/wifi/`、`main/main` 下 `.c/.h` 源码字符串字面量，提取全部非 ASCII 字符 + `√●→` 等符号 + 可打印 ASCII，去重输出 `main/assets/charset.txt`
2. `tools/build_font_subset`（单条命令，Makefile/脚本封装）：
   `pyftsubset main/assets/APHT.ttf --text-file=main/assets/charset.txt --output-file=main/assets/APHT_mini.ttf --no-layout-closure ...`
3. `main/CMakeLists.txt` EMBED_FILES 改为 `sintro.avi` + `APHT_mini.ttf`（APHT.ttf 全量不再内嵌）
4. 字符串字面量变更后需重跑脚本（README 记入踩坑清单）
5. 构建机需 `pip install fonttools`（一次性）

子集预计 ~100–300KB：覆盖 UI 自身全部文案（菜单/设置/提示），无用户字库时仅用户内容（动画名/简介/好友名）显示豆腐块。

## 7. 代码改动清单（按依赖序）

| # | 文件 | 改动 |
|---|---|---|
| 1 | `partitions.csv` | 按第 3 节重写 |
| 2 | `tools/` 两个脚本 + 生成 charset.txt / APHT_mini.ttf | 第 6 节 |
| 3 | `main/CMakeLists.txt` | EMBED_FILES 换 APHT_mini.ttf；SRCS 加 user_storage.c；PRIV_REQUIRES 加 wear_levelling |
| 4 | `ui/user_storage.c` / `.h` | 新增，第 4 节 |
| 5 | `app_main.c` | 启动早期调 `user_storage_init()`；meta.json 读取改优先级探测 |
| 6 | `ui/font_loader.c` | 字体候选路径加 `/user/fonts`（最高优先）；内嵌符号改 `APHT_mini_ttf_start/end`；`s_desc` 文案更新 |
| 7 | `ui/boot_anim.c` | SD_BOOT_PATH 探测前先试 `/user/boot/boot.avi`（复用 avi_source_sd + check_duration，时长校验规则一致） |
| 8 | `ui/friend_overlay.c` | friend.raw 读路径加 `/user` 优先 |
| 9 | `wifi/phone_sync.c` | boot.avi / friend.raw / meta 三个 handler 写入目标改 `/user`；新增 `/api/font`（POST 上传 ttf、DELETE 删除）；status 接口加 `has_user_font`、`storage_free_kb` |
| 10 | `wifi/bump_transfer.c` | 发送方读、接收方写 friend.raw + meta.json 改 `/user`（读方带 /sd 回退） |
| 11 | `README.md` | 分区布局、API 变更、子集字库重建流程、烧录注意事项（erase 后全烧） |

## 8. 踩坑规避（沿用已有经验）

- **Tiny TTF 死锁**：`/user/fonts` 字体走现有「整读 PSRAM → data 模式」路径，绝不用 file 流式模式（font_loader.c 已有实现，纯路径扩展）
- **mjpeg rewind**：`avi_source_sd.c` open 已可重入，boot 校验后 rewind 复位，直接复用
- **WL 磨损**：boot.avi/font 上传频率低，9.9MB WL 寿命无压力
- **psram_dma_direct**：不涉及（本次不动显示/解码链路）
- **IO5 弱上拉关机**：不涉及（不动电源链路）

## 9. 验证计划

1. `idf.py build` 通过；`partitions.csv` 大小校验：新固件（含 mini 字库）< 6MB
2. 烧录（erase + 全烧）→ 串口确认 storage 首次格式化、`/user` 挂载成功
3. 无 SD、无上传：开机动画走内嵌 sintro.avi、字体走子集 TTF（UI 中文菜单全部正常显示）
4. WiFi 上传 boot.avi / friend.raw / meta / font → 重启确认各数据项从 `/user` 生效
5. 插入 SD：SD 动画包正常；`/sd/boot/boot.avi` 存在但 `/user/boot/boot.avi` 也存在时，`/user` 优先（预期行为）
6. `DELETE /api/font` → 重启回退子集 TTF
7. 碰一碰收发：friend.raw + meta.json 落在 `/user`
8. 烧写只更新 factory（不擦 storage）→ 用户数据保留（固件升级不丢数据）
