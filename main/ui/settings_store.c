/*
 * settings_store.c - NVS 配置持久化实现
 *
 * 写穿（write-through）策略：每次设置变更立即写入 NVS 并 commit 落盘。
 * esp-idf 的 nvs_set_xxx 写缓存，nvs_commit 刷入 flash（保证掉电不丢）。
 */
#include "settings_store.h"

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "settings";

#define NVS_NAMESPACE  "epass"

static nvs_handle_t s_handle = 0;
static bool         s_ready  = false;

/* ---- 内部辅助 ---- */

static int32_t load_i32(const char *key, int32_t def)
{
    if (!s_ready) return def;
    int32_t val = 0;
    esp_err_t err = nvs_get_i32(s_handle, key, &val);
    if (err == ESP_OK) return val;
    return def;
}

static void save_i32(const char *key, int32_t val)
{
    if (!s_ready) return;
    esp_err_t err = nvs_set_i32(s_handle, key, val);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_set_i32(%s) failed: %s", key, esp_err_to_name(err));
        return;
    }
    /* nvs_set_xxx 只写入缓存，必须 commit 才保证落盘 flash，
     * 否则掉电窗口内最后一次设置会丢失。 */
    err = nvs_commit(s_handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_commit(%s) failed: %s", key, esp_err_to_name(err));
    }
}

/* ---- 公开 API ---- */

void settings_store_init(void)
{
    if (s_ready) return;
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &s_handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open failed: %s — settings won't persist",
                 esp_err_to_name(err));
        return;
    }
    s_ready = true;
    ESP_LOGI(TAG, "ready (namespace=%s)", NVS_NAMESPACE);
}

/* ---- 保存 ---- */

void settings_save_anim_idx(int idx)
{
    save_i32("anim_idx", (int32_t)idx);
}

void settings_save_friend_style(int s)
{
    save_i32("friend_style", (int32_t)s);
}

void settings_save_friend_color(int c)
{
    save_i32("friend_color", (int32_t)c);
}

void settings_save_friend_dist(int d)
{
    save_i32("friend_dist", (int32_t)d);
}

void settings_save_friend_enabled(bool en)
{
    save_i32("friend_enabled", (int32_t)en);
}

void settings_save_rf_enabled(bool en)
{
    save_i32("rf_enabled", (int32_t)en);
}

/* ---- 加载 ---- */

int settings_load_anim_idx(int default_val)
{
    return (int)load_i32("anim_idx", (int32_t)default_val);
}

int settings_load_friend_style(int default_val)
{
    return (int)load_i32("friend_style", (int32_t)default_val);
}

int settings_load_friend_color(int default_val)
{
    return (int)load_i32("friend_color", (int32_t)default_val);
}

int settings_load_friend_dist(int default_val)
{
    return (int)load_i32("friend_dist", (int32_t)default_val);
}

bool settings_load_friend_enabled(bool default_val)
{
    return load_i32("friend_enabled", (int32_t)default_val) != 0;
}

bool settings_load_rf_enabled(bool default_val)
{
    return load_i32("rf_enabled", (int32_t)default_val) != 0;
}

void settings_save_brightness_pct(int pct)
{
    if (pct < 1) pct = 1;
    if (pct > 100) pct = 100;
    save_i32("bl_pct", (int32_t)pct);
}

void settings_save_rgb_mode(int mode)
{
    if (mode < 0) mode = 0;
    if (mode > 3) mode = 3;
    save_i32("rgb_mode", (int32_t)mode);
}

void settings_save_rgb_brightness(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    save_i32("rgb_pct", (int32_t)pct);
}

void settings_save_dbg_perf(bool on)
{
    save_i32("dbg_perf", (int32_t)on);
}

void settings_save_dbg_anim(bool on)
{
    save_i32("dbg_anim", (int32_t)on);
}

void settings_save_dbg_mem(bool on)
{
    save_i32("dbg_mem", (int32_t)on);
}

void settings_save_bat_full_mv(int mv)
{
    save_i32("bat_full_mv", mv);
}

int settings_load_brightness_pct(int default_pct)
{
    if (default_pct < 1 || default_pct > 100) default_pct = 100;
    if (!s_ready) return default_pct;

    /* 新格式：直接存 1-100 百分比 */
    int32_t val = 0;
    esp_err_t err = nvs_get_i32(s_handle, "bl_pct", &val);
    if (err == ESP_OK && val >= 1 && val <= 100) return (int)val;

    /* 兼容旧版固件：亮度曾存 0..3 档位索引 → 换算成百分比并写入新 key */
    static const int32_t s_legacy_pct[] = { 25, 50, 75, 100 };
    err = nvs_get_i32(s_handle, "brightness", &val);
    if (err == ESP_OK && val >= 0 && val < 4) {
        int pct = (int)s_legacy_pct[val];
        settings_save_brightness_pct(pct);
        return pct;
    }
    return default_pct;
}

int settings_load_rgb_mode(int default_val)
{
    if (default_val < 0 || default_val > 3) default_val = 0;
    int32_t val = load_i32("rgb_mode", (int32_t)default_val);
    if (val < 0 || val > 3) return default_val;
    return (int)val;
}

int settings_load_rgb_brightness(int default_pct)
{
    if (default_pct < 0 || default_pct > 100) default_pct = 100;
    int32_t val = load_i32("rgb_pct", (int32_t)default_pct);
    if (val < 0 || val > 100) return default_pct;
    return (int)val;
}

bool settings_load_dbg_perf(bool default_val)
{
    return load_i32("dbg_perf", (int32_t)default_val) != 0;
}

bool settings_load_dbg_anim(bool default_val)
{
    return load_i32("dbg_anim", (int32_t)default_val) != 0;
}

bool settings_load_dbg_mem(bool default_val)
{
    return load_i32("dbg_mem", (int32_t)default_val) != 0;
}

int settings_load_bat_full_mv(int default_mv)
{
    return load_i32("bat_full_mv", default_mv);
}
