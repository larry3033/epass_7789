/*
 * phone_sync.h - 手机同步：WiFi 热点 + HTTP 内容管理
 *
 * 设备作为 HTTP 服务器（AP netif，端口 80）。手机连接 epass 热点后，
 * 通过浏览器或 app 上传动画 / 扩列图，修改设备名 / 简介。
 * 协议见 phone_sync.c 头注释（供手机 app 实现）。
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 初始化（app_main 调用一次）：读取 meta.json（/user 优先）的 bio 缓存 */
esp_err_t phone_sync_init(void);

/** 进入手机同步：启动 HTTP server（监听 AP netif :80）+ 暂停周期扫描。
 *  无线射频关闭时返回 ESP_ERR_INVALID_STATE。 */
esp_err_t phone_sync_start(void);

/** 离开手机同步：停止 HTTP server + 恢复周期扫描 */
esp_err_t phone_sync_stop(void);

/** HTTP server 是否在运行 */
bool phone_sync_is_running(void);

/** 已连接的手机（AP 客户端）数量 */
int phone_sync_client_count(void);

/** 热点 SSID：epass-<设备名> */
void phone_sync_get_ssid(char *buf, size_t sz);

/** 手机访问地址：http://192.168.4.1（固定） */
void phone_sync_get_url(char *buf, size_t sz);

/** 设备简介（meta.json 的 bio 字段，未设置时为空串） */
const char *phone_sync_get_bio(void);

/** 个人名字（meta.json 的 user 字段，未设置时为空串） */
const char *phone_sync_get_user(void);

#ifdef __cplusplus
}
#endif
