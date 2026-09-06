/*
 * wifi_discovery.c - WiFi APSTA 近场发现实现
 *
 * 架构：
 *   AP: SSID "epass-<myname>" 开放无密码, channel 1
 *   STA: 仅用于扫描，不连接任何 AP
 *   扫描任务：每 2.5s 扫一轮，过滤 "epass-" 前缀，维护设备表
 *
 * 线程：设备表由 s_mutex 保护；回调在 WiFi 任务上下文调用。
 */
#include "wifi_discovery.h"

#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "nvs_flash.h"

static const char *TAG = "wifi_disc";

#define AP_SSID_PREFIX        "epass-"
#define MAX_DEVICES            16
#define DEVICE_TIMEOUT_MS      10000
#define SCAN_INTERVAL_MS       2500
#define SCAN_TASK_STACK        4096
#define SCAN_TASK_PRIO         3
#define RSSI_WINDOW            3        /* 滑动平均窗口 */

#define AP_SUBNET_FIXED  4              /* 固定 AP 子网：192.168.4.1（手机同步/碰一碰统一，手机 app 固定请求该 IP） */
#define AP_SUBNET_BUMP   200            /* 碰一碰发送期间本机 AP 临时子网：避免与对端同为 192.168.4.1 时路由"发给自己" */

static char           s_my_name[32];
static bool           s_running = false;
static bool           s_inited  = false;
static SemaphoreHandle_t s_mutex = NULL;
static TaskHandle_t   s_scan_task = NULL;

/* 碰一碰传输用：netif 句柄 + 扫描暂停引用计数 */
static esp_netif_t   *s_ap_netif  = NULL;
static esp_netif_t   *s_sta_netif = NULL;
static volatile int   s_scan_pause_ref = 0;

/* AP 子网（运行时固定 192.168.4.1；bump 发送期间临时改为 AP_SUBNET_BUMP） */
static uint32_t       s_ap_subnet = 0;

/* 无线（WiFi 射频）电源状态。init 只配置不启动，由 set_radio_enabled 控制。 */
static bool           s_radio_enabled = false;

static friend_device_t     s_devices[MAX_DEVICES];
static int                 s_device_count = 0;
static int8_t              s_rssi_history[MAX_DEVICES][RSSI_WINDOW];
static uint8_t             s_rssi_hist_idx[MAX_DEVICES];

static friend_discovery_callback_t s_callback = NULL;

/* ---- 距离映射 ---- */

static friend_distance_t rssi_to_distance(int8_t rssi)
{
    if (rssi > -40) return FRIEND_DIST_IMMEDIATE;
    if (rssi >= -55) return FRIEND_DIST_NEAR;
    if (rssi >= -70) return FRIEND_DIST_MEDIUM;
    if (rssi >= -85) return FRIEND_DIST_FAR;
    return FRIEND_DIST_UNKNOWN;
}

const char *friend_distance_name(friend_distance_t d)
{
    switch (d) {
    case FRIEND_DIST_IMMEDIATE: return " 贴身";
    case FRIEND_DIST_NEAR:      return " 很近";
    case FRIEND_DIST_MEDIUM:    return " 附近";
    case FRIEND_DIST_FAR:       return " 较远";
    default:                    return " 未知";
    }
}

/* ---- RSSI 滑动平均 ---- */

static int8_t rssi_smooth(int idx, int8_t raw)
{
    /* 新设备：填满窗口 */
    if (s_rssi_hist_idx[idx] == 0 && s_rssi_history[idx][0] == 0) {
        for (int i = 0; i < RSSI_WINDOW; i++) {
            s_rssi_history[idx][i] = raw;
        }
        s_rssi_hist_idx[idx] = 1;
        return raw;
    }

    s_rssi_history[idx][s_rssi_hist_idx[idx]] = raw;
    s_rssi_hist_idx[idx] = (s_rssi_hist_idx[idx] + 1) % RSSI_WINDOW;

    int32_t sum = 0;
    for (int i = 0; i < RSSI_WINDOW; i++) {
        sum += s_rssi_history[idx][i];
    }
    return (int8_t)(sum / RSSI_WINDOW);
}

/* ---- 扫描任务 ---- */

static void scan_task(void *arg)
{
    (void)arg;

    while (1) {
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(SCAN_INTERVAL_MS));

        /* 传输期间暂停扫描（STA 被连接占用 / 接收时锁 radio）；射频下电时直接跳过 */
        if (!s_running || !s_radio_enabled || s_scan_pause_ref > 0) continue;

        /* 非阻塞扫描：调用后等 SCAN_DONE 事件 */
        wifi_scan_config_t scan_cfg = {
            .ssid = NULL,
            .bssid = NULL,
            .channel = 0,
            .show_hidden = false,
            .scan_type = WIFI_SCAN_TYPE_ACTIVE,
            .scan_time = { .active = { .min = 60, .max = 120 } },
        };

        esp_err_t err = esp_wifi_scan_start(&scan_cfg, true);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "scan start failed: %s", esp_err_to_name(err));
            continue;
        }

        uint16_t ap_count = 0;
        err = esp_wifi_scan_get_ap_num(&ap_count);
        if (err != ESP_OK || ap_count == 0) continue;

        wifi_ap_record_t *ap_records = calloc(ap_count, sizeof(wifi_ap_record_t));
        if (!ap_records) continue;

        err = esp_wifi_scan_get_ap_records(&ap_count, ap_records);
        if (err != ESP_OK) {
            free(ap_records);
            continue;
        }

        xSemaphoreTake(s_mutex, portMAX_DELAY);
        uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS;

        for (int i = 0; i < ap_count; i++) {
            /* 过滤：只看 "epass-" 前缀的 AP */
            if (strncmp((const char *)ap_records[i].ssid, AP_SSID_PREFIX, 6) != 0) {
                continue;
            }

            /* 提取设备名到本地缓冲区（ssid+6 起最多 26 字符，安全截断并补 '\0'）。
             * 不要对 ssid+6 做 memcmp(32)：wifi_ap_record_t 里 ssid[33] 之后紧跟
             * primary/second/rssi，32 字节比较会把每轮都在变的 rssi 读进去，
             * 导致去重永远失败、每轮扫描都注册"新设备"，设备表堆积重复项
             * （症状：两台设备互相显示多个 alice/bob）。用 strcmp 匹配完整名字。 */
            char name[27];
            {
                size_t n = strnlen((const char *)ap_records[i].ssid + 6, 26);
                memcpy(name, (const char *)ap_records[i].ssid + 6, n);
                name[n] = '\0';
            }

            /* 跳过自己的 AP */
            if (strcmp(name, s_my_name) == 0) continue;

            /* 在设备表中查找 */
            int found = -1;
            for (int j = 0; j < s_device_count; j++) {
                if (strcmp(s_devices[j].name, name) == 0) {
                    found = j;
                    break;
                }
            }

            if (found >= 0) {
                /* 更新已有设备 */
                int8_t smooth = rssi_smooth(found, ap_records[i].rssi);
                s_devices[found].rssi       = smooth;
                s_devices[found].distance   = rssi_to_distance(smooth);
                s_devices[found].last_seen_ms = now;
            } else if (s_device_count < MAX_DEVICES) {
                /* 新设备 */
                int idx = s_device_count;
                strncpy(s_devices[idx].name, name, 31);
                s_devices[idx].name[31] = '\0';

                int8_t smooth = rssi_smooth(idx, ap_records[i].rssi);
                s_devices[idx].rssi       = smooth;
                s_devices[idx].distance   = rssi_to_distance(smooth);
                s_devices[idx].last_seen_ms = now;

                if (s_callback) {
                    s_callback(&s_devices[idx], true);
                }

                ESP_LOGI(TAG, "NEW: %s RSSI=%d dist=%s",
                         s_devices[idx].name, smooth,
                         friend_distance_name(s_devices[idx].distance));

                s_device_count++;
            }
        }

        /* 剔除超时设备 */
        for (int i = 0; i < s_device_count; ) {
            if (now - s_devices[i].last_seen_ms > DEVICE_TIMEOUT_MS) {
                ESP_LOGI(TAG, "LOST: %s (timeout)", s_devices[i].name);
                if (s_callback) {
                    s_callback(&s_devices[i], false);
                }
                /* 交换移除：末尾设备移到位置 i。
                 * RSSI 历史也要跟着搬过来（末尾设备的滑动平均继续生效），
                 * 并清末尾槽，否则下次新设备落到末尾槽时 rssi_smooth 的
                 * "新设备"判断（idx==0 && history[0]==0）不成立，会把旧
                 * 设备的 RSSI 混入新设备的滑动平均（前 2 轮距离估计被污染）。 */
                int last = s_device_count - 1;
                s_devices[i] = s_devices[last];
                memcpy(s_rssi_history[i], s_rssi_history[last], sizeof(int8_t) * RSSI_WINDOW);
                s_rssi_hist_idx[i] = s_rssi_hist_idx[last];
                memset(s_rssi_history[last], 0, sizeof(int8_t) * RSSI_WINDOW);
                s_rssi_hist_idx[last] = 0;
                s_device_count = last;
            } else {
                i++;
            }
        }

        xSemaphoreGive(s_mutex);
        free(ap_records);
    }
}

/* ---- 公开 API ---- */

/* 应用 AP 静态 IP + 启动 DHCP server（init 时配置；
 * 射频重启后由 set_radio_enabled 兜底重设一次，防御跨版本/已知 dhcps 失败） */
static void ap_apply_static_ip(void)
{
    if (!s_ap_netif || s_ap_subnet == 0) return;
    uint8_t sub = (uint8_t)((s_ap_subnet >> 8) & 0xFF);
    esp_netif_ip_info_t ap_ip = {
        .ip      = { .addr = ESP_IP4TOADDR(192, 168, sub, 1) },
        .netmask = { .addr = ESP_IP4TOADDR(255, 255, 255, 0) },
        .gw      = { .addr = ESP_IP4TOADDR(192, 168, sub, 1) },
    };
    esp_netif_dhcps_stop(s_ap_netif);
    if (esp_netif_set_ip_info(s_ap_netif, &ap_ip) != ESP_OK) {
        ESP_LOGW(TAG, "set AP ip 192.168.%u.1 failed", sub);
    }
    esp_netif_dhcps_start(s_ap_netif);
    ESP_LOGI(TAG, "AP subnet: 192.168.%u.1/24", sub);
}

/* 临时切换 AP 子网（碰一碰发送期间用；DHCP 会随之重启） */
static void ap_set_subnet(uint8_t sub)
{
    if (!s_ap_netif) return;
    s_ap_subnet = 0xC0A80000u | ((uint32_t)sub << 8);
    ap_apply_static_ip();
}

void wifi_discovery_ap_use_bump_subnet(void)
{
    ap_set_subnet(AP_SUBNET_BUMP);
}

void wifi_discovery_ap_restore_subnet(void)
{
    ap_set_subnet(AP_SUBNET_FIXED);
}

esp_err_t wifi_discovery_init(const char *my_name)
{
    if (s_inited) return ESP_OK;

    strncpy(s_my_name, my_name, sizeof(s_my_name) - 1);
    s_my_name[sizeof(s_my_name) - 1] = '\0';

    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) return ESP_ERR_NO_MEM;

    /* 创建 netif */
    s_ap_netif  = esp_netif_create_default_wifi_ap();
    s_sta_netif = esp_netif_create_default_wifi_sta();

    /* 固定 AP 子网 192.168.4.1（手机同步/碰一碰统一，手机 app 固定请求该 IP）。
     * ⚠️ 碰一碰发送方 STA 连入对端后，本机 AP 与对端同为 192.168.4.1 会让 lwip
     * 把对端 IP 路由回本机 AP（"发给自己"）；bump_transfer 发送期间临时把本机
     * AP 改到 AP_SUBNET_BUMP 绕开冲突，发送完恢复。 */
    s_ap_subnet = 0xC0A80000u | ((uint32_t)AP_SUBNET_FIXED << 8);

    /* WiFi 初始化 */
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_set_mode failed: %s", esp_err_to_name(err));
        return err;
    }

    /* 配置 AP */
    char ap_ssid[33];
    snprintf(ap_ssid, sizeof(ap_ssid), "epass-%.26s", s_my_name);

    wifi_config_t ap_cfg = {0};
    ap_cfg.ap.ssid_len = (uint8_t)strlen(ap_ssid);
    memcpy(ap_cfg.ap.ssid, ap_ssid, ap_cfg.ap.ssid_len);
    ap_cfg.ap.channel = 1;
    ap_cfg.ap.max_connection = 4;
    ap_cfg.ap.authmode = WIFI_AUTH_OPEN;

    err = esp_wifi_set_config(WIFI_IF_AP, &ap_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "AP config failed: %s", esp_err_to_name(err));
        return err;
    }

    /* 配置 STA（仅扫描，不连接） */
    wifi_config_t sta_cfg = {0};
    err = esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "STA config failed: %s", esp_err_to_name(err));
        return err;
    }

    /* 配置唯一 AP 子网（静态 IP + DHCP server；射频上电时自动生效） */
    ap_apply_static_ip();

    ESP_LOGI(TAG, "init OK, AP SSID=\"%s\"", ap_ssid);

    /* 创建扫描任务（初始暂停，等待 start 信号） */
    if (xTaskCreate(scan_task, "wifi_scan", SCAN_TASK_STACK,
                    NULL, SCAN_TASK_PRIO, &s_scan_task) != pdPASS) {
        ESP_LOGE(TAG, "scan task create failed");
        return ESP_ERR_NO_MEM;
    }

    s_inited = true;
    return ESP_OK;
}

void wifi_discovery_start(void)
{
    if (!s_inited) return;
    s_running = true;
    /* 立即触发第一次扫描 */
    if (s_scan_task) {
        xTaskNotifyGive(s_scan_task);
    }
    ESP_LOGI(TAG, "discovery started");
}

void wifi_discovery_stop(void)
{
    if (!s_inited) return;
    s_running = false;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    /* 通知所有设备消失 */
    for (int i = 0; i < s_device_count; i++) {
        if (s_callback) s_callback(&s_devices[i], false);
    }
    s_device_count = 0;
    memset(s_rssi_history, 0, sizeof(s_rssi_history));
    memset(s_rssi_hist_idx, 0, sizeof(s_rssi_hist_idx));
    xSemaphoreGive(s_mutex);

    ESP_LOGI(TAG, "discovery stopped");
}

void wifi_discovery_set_radio_enabled(bool en)
{
    if (!s_inited) return;
    if (s_radio_enabled == en) return;

    if (en) {
        /* 驱动保留 APSTA 模式 + AP/STA 配置，直接重启射频 */
        esp_err_t err = esp_wifi_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_wifi_start failed: %s", esp_err_to_name(err));
            return;
        }
        /* 兜底重设静态 IP + DHCP server（v6.0.2 在 AP_START 会自动恢复，此处防御） */
        ap_apply_static_ip();
        s_radio_enabled = true;
        ESP_LOGI(TAG, "radio ON (APSTA up)");
        /* 若扫描引擎已就绪（扩列发现开启），立即触发首轮扫描 */
        if (s_running && s_scan_task) {
            xTaskNotifyGive(s_scan_task);
        }
    } else {
        /* 1. 先关闸：扫描任务立即不再发起扫描（s_running 保留 true，
         *    使扩列发现 UI 状态一致，射频重开后自动恢复扫描，无需重新开启扩列） */
        s_radio_enabled = false;
        /* 2. 射频下电（boot 时射频未启动则返回 NOT_STARTED，无害）。
         *    设备表不清除：friend/bump 页面按射频状态显示「(无线已关)」，
         *    overlay 由 player 轮询的射频检查立即隐藏。 */
        esp_err_t err = esp_wifi_stop();
        if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_STARTED) {
            ESP_LOGW(TAG, "esp_wifi_stop failed: %s", esp_err_to_name(err));
        }
        ESP_LOGI(TAG, "radio OFF");
    }
}

bool wifi_discovery_radio_is_enabled(void)
{
    return s_radio_enabled;
}

bool wifi_discovery_is_running(void)
{
    return s_running;
}

int wifi_discovery_get_devices(friend_device_t *list, int max)
{
    if (!list || max <= 0) return 0;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    int n = (s_device_count < max) ? s_device_count : max;
    if (n > 0) {
        memcpy(list, s_devices, (size_t)n * sizeof(friend_device_t));
    }
    xSemaphoreGive(s_mutex);
    return n;
}

int wifi_discovery_get_device_count(void)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    int n = s_device_count;
    xSemaphoreGive(s_mutex);
    return n;
}

void wifi_discovery_set_callback(friend_discovery_callback_t cb)
{
    s_callback = cb;
}

/* ---- 碰一碰传输用 ---- */

const char *wifi_discovery_get_my_name(void)
{
    return s_my_name;
}

esp_netif_t *wifi_discovery_get_ap_netif(void)
{
    return s_ap_netif;
}

esp_netif_t *wifi_discovery_get_sta_netif(void)
{
    return s_sta_netif;
}

void wifi_discovery_pause_scan(void)
{
    if (!s_inited || !s_mutex) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (++s_scan_pause_ref == 1) {
        esp_wifi_scan_stop();
    }
    xSemaphoreGive(s_mutex);
}

void wifi_discovery_resume_scan(void)
{
    if (!s_inited || !s_mutex) return;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (s_scan_pause_ref <= 0) {
        xSemaphoreGive(s_mutex);
        return;
    }
    if (--s_scan_pause_ref == 0) {
        if (s_scan_task) {
            xTaskNotifyGive(s_scan_task);
        }
    }
    xSemaphoreGive(s_mutex);
}
