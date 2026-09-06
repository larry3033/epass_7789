/*
 * WiFi 近场发现：APSTA 模式 + 周期扫描 + RSSI 测距
 *
 * 每台 epass 同时开 AP (SSID="epass-<名称>") 和 STA 周期扫描，
 * 扫到对方 AP 即通过 RSSI 估算距离。设备列表 10s 超时自动剔除。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "esp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 距离分档（基于 RSSI） */
typedef enum {
    FRIEND_DIST_IMMEDIATE = 0,  /* RSSI > -40    <1m   */
    FRIEND_DIST_NEAR,           /* RSSI -40~-55   1~5m  */
    FRIEND_DIST_MEDIUM,         /* RSSI -55~-70   5~20m */
    FRIEND_DIST_FAR,            /* RSSI -70~-85  20~50m */
    FRIEND_DIST_UNKNOWN,        /* RSSI < -85    >50m   */
    FRIEND_DIST_COUNT
} friend_distance_t;

/* 发现的设备 */
typedef struct {
    char   name[32];        /* 去 "epass-" 前缀后的设备名 */
    int8_t rssi;            /* 最近一次 RSSI */
    friend_distance_t distance;
    uint32_t last_seen_ms;  /* 最后扫到的时间戳 */
} friend_device_t;

/* 设备发现回调（WiFi 任务上下文调用，不能操作 LVGL 对象） */
typedef void (*friend_discovery_callback_t)(const friend_device_t *dev, bool appeared);

/* 初始化（一次，app_main 调用）。内部完成 APSTA 模式配置但 WiFi 不启动。 */
esp_err_t wifi_discovery_init(const char *my_name);

/* 启动/停止周期扫描 + 广播 */
void wifi_discovery_start(void);
void wifi_discovery_stop(void);
bool wifi_discovery_is_running(void);

/* 无线（WiFi 射频）电源开关。false: esp_wifi_stop() 完全下电射频省电；
 * true: esp_wifi_start() 恢复 APSTA（AP 广播+静态 IP+DHCP 自动恢复）。
 * 开启时若扫描引擎已就绪（扩列开启）自动恢复周期扫描。 */
void wifi_discovery_set_radio_enabled(bool en);

/** 当前无线射频是否上电（本模块维护，不查询 wifi 驱动） */
bool wifi_discovery_radio_is_enabled(void);

/* 获取当前设备列表（线程安全），返回实际设备数 */
int wifi_discovery_get_devices(friend_device_t *list, int max);
int wifi_discovery_get_device_count(void);

/* 设置回调（可选） */
void wifi_discovery_set_callback(friend_discovery_callback_t cb);

/* 距离→中文名 */
const char *friend_distance_name(friend_distance_t d);

/* ---- 碰一碰传输用：本机信息 + 扫描协调 ---- */

/** 返回本机设备名（AP SSID 去 "epass-" 前缀） */
const char *wifi_discovery_get_my_name(void);

/** 返回本机 AP netif（碰一碰接收方监听 TCP 用） */
esp_netif_t *wifi_discovery_get_ap_netif(void);

/** 返回本机 STA netif（碰一碰发起方读对端 IP 用） */
esp_netif_t *wifi_discovery_get_sta_netif(void);

/** 暂停周期扫描（发起方 STA 连接 / 接收方传输期间锁 radio）。可重复调用。 */
void wifi_discovery_pause_scan(void);

/** 恢复周期扫描（与 pause 配对）。引用计数，归零才真正恢复。 */
void wifi_discovery_resume_scan(void);

/* ---- 碰一碰传输用：AP 子网切换（固定 192.168.4.1） ---- */

/** 传输期间把本机 AP 临时改到备用子网（避免与对端同为 192.168.4.1 时路由"发给自己"）。 */
void wifi_discovery_ap_use_bump_subnet(void);

/** 传输结束恢复固定子网 192.168.4.1。 */
void wifi_discovery_ap_restore_subnet(void);

#ifdef __cplusplus
}
#endif
