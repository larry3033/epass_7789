/*
 * player.c - 播放器（实机版）
 *
 * 视频容器（全屏、透明）先创建，作为 mjpeg_player 的目标屏幕 → 视频 image 是容器
 * 的子对象；按键捕获层后创建，位于视频之上。
 *
 * 新增（2026-08-07 从 PC 模拟器迁移，2026-08-30 布局更新充电检测改 TP4057）：
 *   - 开机黑屏淡出（播一次后进入播放器）
 *   - 充电提示框（"开始电力运输" + 能量条扫动，TP4057 CHRG 拉低时显示 3 秒）
 *   - 电量不足警告框（"电力不足"红描边闪烁，<5% 显示，充电立即关闭）
 */
#include "player.h"

#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "video/mjpeg_player.h"
#include "video/mjpeg_source.h"
#include "anim_source.h"
#include "battery_source.h"
#include "esp_lvgl_port.h"
#include "wifi/wifi_discovery.h"
#include "friend_overlay.h"
#include "settings_store.h"

static const char *TAG = "ui_player";

/* 前置声明：player_start 在定义之前调用 */
static void player_apply_debug_settings(void);

#define INTRO_MS       800         /* 开机黑屏淡出时长 */
/* 低电阈值：按满电基准折算 5%（基准经电池校准更新，见 battery_source.c） */

static lv_display_t   *s_disp          = NULL;
static lv_obj_t       *s_video_container = NULL;
static lv_obj_t       *s_catcher       = NULL;
static lv_obj_t       *s_intro_overlay = NULL;
static mjpeg_player_t *s_player        = NULL;

/* 充电提示框 */
static lv_obj_t       *s_charge_box        = NULL;
static lv_obj_t       *s_charge_bar        = NULL;
static lv_timer_t     *s_charge_timer      = NULL;
static bool            s_charge_visible    = false;
static bool            s_charge_prev       = false;
static uint32_t        s_charge_show_tick  = 0;

/* 电量不足警告框 */
static lv_obj_t       *s_low_box      = NULL;
static lv_anim_t       s_low_blink_anim;
static bool            s_low_visible  = false;

/* 调试信息开关（默认全开，便于诊断） */
static bool s_dbg_on[PLAYER_DBG_COUNT] = {true, true, true};
static lv_obj_t *s_anim_name_label = NULL;
static lv_obj_t *s_mem_label = NULL;
static lv_timer_t *s_dbg_timer = NULL;

/* 开机动画先行时跳过黑屏淡出遮罩（boot_anim 已从第一帧盖住屏幕） */
static bool s_skip_intro_fade = false;

/* 延迟自动启动播放（boot_anim 方案：player_create 只建 UI，
 * 播放启动推迟到 boot_anim_finish 之后由 player_start() 触发） */
static bool s_defer_autostart = false;

/* 扩列发现轮询 */
static lv_timer_t       *s_friend_poll_timer = NULL;
static friend_distance_t  s_friend_threshold = FRIEND_DIST_NEAR;
static bool               s_friend_enabled   = false;
static bool               s_friend_overlay_on = false;

void player_dbg_toggle(player_dbg_item_t item)
{
    if (item >= PLAYER_DBG_COUNT) return;
    s_dbg_on[item] = !s_dbg_on[item];

    switch (item) {
    case PLAYER_DBG_PERF_MONITOR:
        if (s_dbg_on[item]) {
            lv_sysmon_show_performance(NULL);
        } else {
            lv_sysmon_hide_performance(NULL);
        }
        break;
    case PLAYER_DBG_ANIM_NAME:
        if (s_anim_name_label) {
            s_dbg_on[item] ? lv_obj_remove_flag(s_anim_name_label, LV_OBJ_FLAG_HIDDEN)
                           : lv_obj_add_flag(s_anim_name_label, LV_OBJ_FLAG_HIDDEN);
        }
        break;
    case PLAYER_DBG_MEMORY:
        if (s_mem_label) {
            s_dbg_on[item] ? lv_obj_remove_flag(s_mem_label, LV_OBJ_FLAG_HIDDEN)
                           : lv_obj_add_flag(s_mem_label, LV_OBJ_FLAG_HIDDEN);
        }
        break;
    default:
        break;
    }
}

bool player_dbg_is_on(player_dbg_item_t item)
{
    if (item >= PLAYER_DBG_COUNT) return false;
    return s_dbg_on[item];
}

int player_get_anim_count(void)
{
    return anim_source_get_count();
}

const char *player_get_anim_name(int idx)
{
    return anim_source_get_name(idx);
}

lv_obj_t *player_get_catcher(void)
{
    return s_catcher;
}

mjpeg_player_t *player_get_mjpeg(void)
{
    return s_player;
}

/* ---------------------------------------------------------------- */
/* MJPEG 播放控制                                                      */

static void stop_playback(void)
{
    if (s_player) {
        /* 释放 LVGL 锁再停播放器，避免死锁：
         * 本函数在 LVGL 任务上下文（持有 LVGL 锁）中调用，
         * mjpeg_player_stop() 会等播放器任务退出，而播放器任务
         * 渲染最后一帧时也需要拿 LVGL 锁 → 不释放则相互等死。 */
        lvgl_port_unlock();
        mjpeg_player_stop(s_player);
        lvgl_port_lock(0);
        s_player = NULL;
    }
}

/* 判断路径是否为 SD 卡文件（以 "/sd/" 开头） */
static bool is_sd_path(const char *path)
{
    return path && strncmp(path, "/sd/", 4) == 0;
}

static esp_err_t init_source(mjpeg_source_t *src, const char *path)
{
    if (!path) return ESP_ERR_INVALID_ARG;
    if (is_sd_path(path)) {
#if CONFIG_EPASS_MJPEG_SOURCE_SD
        return avi_source_sd_init(src, path);
#else
        /* Kconfig 默认 n（SD 卡电路未验证）。全新克隆构建不链接 avi_source_sd.c
         * 的实现体，此处返回错误避免 undefined reference。 */
        ESP_LOGE(TAG, "SD source disabled in Kconfig (CONFIG_EPASS_MJPEG_SOURCE_SD=n)");
        return ESP_ERR_NOT_SUPPORTED;
#endif
    } else if (strcmp(path, "flash_intro") == 0) {
        return avi_source_flash_init_intro(src);
    } else {
        return avi_source_flash_init_loop(src);
    }
}

static void start_playback(int idx)
{
    stop_playback();
    if (idx < 0 || idx >= anim_source_get_count()) return;

    const char *loop_path  = anim_source_get_path(idx);
    const char *intro_path = anim_source_get_intro_path(idx);

    ESP_LOGI(TAG, "start_playback: idx=%d loop=\"%s\" intro=\"%s\"",
             idx, loop_path ? loop_path : "NULL",
             intro_path ? intro_path : "NULL");

    mjpeg_source_t intro, loop;
    esp_err_t err;

    /* 有入场：intro 源播 1 次 → loop 源循环；无入场：intro=NULL，直接播 loop */
    if (intro_path) {
        err = init_source(&intro, intro_path);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "init intro source failed: %s", esp_err_to_name(err));
            return;
        }
        err = init_source(&loop, loop_path);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "init loop source failed: %s", esp_err_to_name(err));
            intro.close(&intro);
            return;
        }
        err = mjpeg_player_start(&s_player, s_disp, s_video_container, &intro, &loop);
    } else {
        err = init_source(&loop, loop_path);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "init loop source failed: %s", esp_err_to_name(err));
            return;
        }
        err = mjpeg_player_start(&s_player, s_disp, s_video_container, NULL, &loop);
    }

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mjpeg_player_start failed: %s", esp_err_to_name(err));
        /* 关闭已初始化的源上下文避免泄漏 */
        if (intro_path) intro.close(&intro);
        loop.close(&loop);
        s_player = NULL;
    } else {
        ESP_LOGI(TAG, "playback started OK: idx=%d", idx);
        /* 更新动画名标签 */
        if (s_anim_name_label) {
            lvgl_port_lock(0);
            lv_label_set_text_fmt(s_anim_name_label, "%s", anim_source_get_name(idx));
            lvgl_port_unlock();
        }
    }
}

void player_set_animation(int idx)
{
    if (idx < 0 || idx >= anim_source_get_count()) return;
    ESP_LOGI(TAG, "=== switch to anim[%d] \"%s\" path=\"%s\" ===",
             idx, anim_source_get_name(idx), anim_source_get_path(idx));
    start_playback(idx);
}

void player_skip_intro_fade(void)
{
    s_skip_intro_fade = true;
}

void player_defer_autostart(void)
{
    s_defer_autostart = true;
}

void player_start(void)
{
    player_load_settings();
    player_apply_debug_settings();
}

/* ---------------------------------------------------------------- */
/* USB 模式支持：临时停播 / 恢复                                       */

bool player_suspend_playback(void)
{
    if (!s_player) return false;
    /* stop_playback 假定调用方持 LVGL 锁（本函数注释已要求） */
    stop_playback();
    ESP_LOGI(TAG, "playback suspended (usb mode)");
    return true;
}

void player_resume_playback(void)
{
    if (s_player) return;   /* 已在播，无需恢复 */
    player_start();         /* load_settings → 默认动画（flash 内嵌源） */
    ESP_LOGI(TAG, "playback resumed (usb mode off)");
}

/* ---------------------------------------------------------------- */
/* 充电提示框：圆角方框"开始电力运输" + 能量条扫动动画                       */

static void charge_box_opa_cb(void *var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, v, 0);
}

static void charge_bar_anim_cb(void *var, int32_t v)
{
    lv_obj_set_x((lv_obj_t *)var, v);
}

static void charge_box_create(lv_obj_t *screen, const lv_font_t *font_small)
{
    s_charge_box = lv_obj_create(screen);
    lv_obj_remove_style_all(s_charge_box);
    lv_obj_set_size(s_charge_box, 124, 44);
    lv_obj_align(s_charge_box, LV_ALIGN_TOP_MID, 0, 16);
    lv_obj_set_style_bg_color(s_charge_box, lv_color_hex(0x101010), 0);
    lv_obj_set_style_bg_opa(s_charge_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_charge_box, lv_color_hex(0x00D0FF), 0);
    lv_obj_set_style_border_width(s_charge_box, 1, 0);
    lv_obj_set_style_radius(s_charge_box, 6, 0);
    lv_obj_set_style_shadow_color(s_charge_box, lv_color_hex(0x00D0FF), 0);
    lv_obj_set_style_shadow_width(s_charge_box, 14, 0);   /* 能量光晕 */

    lv_obj_t *lbl = lv_label_create(s_charge_box);
    lv_label_set_text(lbl, "开始电力运输");
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(lbl, font_small, 0);
    lv_obj_center(lbl);

    /* 底部能量条 */
    s_charge_bar = lv_obj_create(s_charge_box);
    lv_obj_remove_style_all(s_charge_bar);
    lv_obj_set_size(s_charge_bar, 24, 3);
    lv_obj_set_style_bg_color(s_charge_bar, lv_color_hex(0x00D0FF), 0);
    lv_obj_set_style_bg_opa(s_charge_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_charge_bar, LV_RADIUS_CIRCLE, 0);
    lv_obj_align(s_charge_bar, LV_ALIGN_BOTTOM_LEFT, 6, -6);

    lv_obj_add_flag(s_charge_box, LV_OBJ_FLAG_HIDDEN);
}

static void charge_box_show(void)
{
    if (s_charge_visible) return;
    s_charge_visible = true;
    lv_obj_remove_flag(s_charge_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_opa(s_charge_box, 0, 0);

    /* 淡入 */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_charge_box);
    lv_anim_set_exec_cb(&a, charge_box_opa_cb);
    lv_anim_set_values(&a, 0, 255);
    lv_anim_set_time(&a, 300);
    lv_anim_start(&a);

    /* 能量条扫动 */
    lv_anim_t b;
    lv_anim_init(&b);
    lv_anim_set_var(&b, s_charge_bar);
    lv_anim_set_exec_cb(&b, charge_bar_anim_cb);
    lv_anim_set_values(&b, 0, 82);
    lv_anim_set_time(&b, 1200);
    lv_anim_set_reverse_duration(&b, 1200);
    lv_anim_set_repeat_count(&b, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&b);
}

static void charge_box_hide(void)
{
    if (!s_charge_visible) return;
    s_charge_visible = false;
    lv_obj_add_flag(s_charge_box, LV_OBJ_FLAG_HIDDEN);
    lv_anim_del(s_charge_box, NULL);
    lv_anim_del(s_charge_bar, NULL);
}

static void charge_timer_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    bool charging = battery_source_get_charge_state() == CHARGE_CHARGING;   /* TP4057 CHRG 拉低 */

    /* 进入充电沿：显示提示框，记录时间戳 */
    if (charging && !s_charge_prev) {
        charge_box_show();
        s_charge_show_tick = lv_tick_get();
    }
    s_charge_prev = charging;

    /* 显示后 3 秒强制关闭（确保一定消失） */
    if (s_charge_visible && (lv_tick_elaps(s_charge_show_tick) >= 3000)) {
        charge_box_hide();
    }
}

/* ---------------------------------------------------------------- */
/* 电量不足警告框：红描边"电力不足"，顶部缓慢闪烁，充电立即关闭                */

static void low_box_create(lv_obj_t *screen, const lv_font_t *font_small)
{
    s_low_box = lv_obj_create(screen);
    lv_obj_remove_style_all(s_low_box);
    lv_obj_set_size(s_low_box, 124, 44);
    lv_obj_align(s_low_box, LV_ALIGN_TOP_MID, 0, 16);
    lv_obj_set_style_bg_color(s_low_box, lv_color_hex(0x101010), 0);
    lv_obj_set_style_bg_opa(s_low_box, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_low_box, lv_color_hex(0xFF3030), 0);   /* 红描边 */
    lv_obj_set_style_border_width(s_low_box, 1, 0);
    lv_obj_set_style_radius(s_low_box, 6, 0);
    lv_obj_set_style_shadow_color(s_low_box, lv_color_hex(0xFF3030), 0);
    lv_obj_set_style_shadow_width(s_low_box, 14, 0);                       /* 红光晕 */

    lv_obj_t *lbl = lv_label_create(s_low_box);
    lv_label_set_text(lbl, "电力不足");
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_font(lbl, font_small, 0);
    lv_obj_center(lbl);

    lv_obj_add_flag(s_low_box, LV_OBJ_FLAG_HIDDEN);
}

static void low_box_show(void)
{
    if (s_low_visible) return;
    s_low_visible = true;
    lv_obj_remove_flag(s_low_box, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_opa(s_low_box, 255, 0);

    /* 缓慢闪烁（透明度 60↔255） */
    lv_anim_init(&s_low_blink_anim);
    lv_anim_set_var(&s_low_blink_anim, s_low_box);
    lv_anim_set_exec_cb(&s_low_blink_anim, charge_box_opa_cb);
    lv_anim_set_values(&s_low_blink_anim, 60, 255);
    lv_anim_set_time(&s_low_blink_anim, 900);
    lv_anim_set_reverse_duration(&s_low_blink_anim, 900);
    lv_anim_set_repeat_count(&s_low_blink_anim, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&s_low_blink_anim);
}

static void low_box_hide(void)
{
    if (!s_low_visible) return;
    s_low_visible = false;
    lv_obj_add_flag(s_low_box, LV_OBJ_FLAG_HIDDEN);
    lv_anim_del(s_low_box, NULL);
}

static void low_batt_timer_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    int mv = battery_source_get_voltage_mv();
    charge_state_t st = battery_source_get_charge_state();
    if (st != CHARGE_NONE)  low_box_hide();      /* 充电/充满 → 立即关闭 */
    else if (battery_source_voltage_pct(mv) < 5) low_box_show();   /* <5% → 显示并闪烁 */
    else                    low_box_hide();
}

static void dbg_timer_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    if (!s_dbg_on[PLAYER_DBG_MEMORY] || !s_mem_label) return;
    size_t free_dram  = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024;
    size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024;
    lv_label_set_text_fmt(s_mem_label, "D:%uK\nP:%uK",
                          (unsigned)free_dram, (unsigned)free_psram);
}

/* ---- 扩列发现轮询 ---- */

static void friend_poll_timer_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    if (!s_friend_enabled) {
        if (s_friend_overlay_on) {
            friend_overlay_set_active(false);
            s_friend_overlay_on = false;
        }
        return;
    }
    /* 无线射频关闭：不轮询设备，立即隐藏 overlay */
    if (!wifi_discovery_radio_is_enabled()) {
        if (s_friend_overlay_on) {
            friend_overlay_set_active(false);
            s_friend_overlay_on = false;
        }
        return;
    }

    friend_device_t devices[16];
    int count = wifi_discovery_get_devices(devices, 16);

    /* 检查是否有设备在阈值内 */
    bool anyone_nearby = false;
    for (int i = 0; i < count; i++) {
        if (devices[i].distance <= s_friend_threshold) {
            anyone_nearby = true;
            break;
        }
    }

    if (anyone_nearby && !s_friend_overlay_on) {
        friend_overlay_set_active(true);
        s_friend_overlay_on = true;
    } else if (!anyone_nearby && s_friend_overlay_on) {
        friend_overlay_set_active(false);
        s_friend_overlay_on = false;
    }
}

/* ---- 扩列发现 API ---- */

void player_set_friend_discovery_enabled(bool en)
{
    s_friend_enabled = en;
    if (s_friend_poll_timer) {
        if (en) {
            lv_timer_resume(s_friend_poll_timer);
        } else {
            lv_timer_pause(s_friend_poll_timer);
        }
    }
    /* 关闭发现时立刻隐藏指示器 */
    if (!en && s_friend_overlay_on) {
        friend_overlay_set_active(false);
        s_friend_overlay_on = false;
    }
    settings_save_friend_enabled(en);
}

bool player_get_friend_discovery_enabled(void)
{
    return s_friend_enabled;
}

void player_set_friend_distance_threshold(friend_distance_t d)
{
    s_friend_threshold = d;
    settings_save_friend_dist((int)d);
}

friend_distance_t player_get_friend_distance_threshold(void)
{
    return s_friend_threshold;
}

void player_set_friend_indicator_style(friend_indicator_style_t s)
{
    friend_overlay_set_style(s);
    settings_save_friend_style((int)s);
}

void player_set_friend_indicator_color(friend_indicator_color_t c)
{
    friend_overlay_set_color(c);
    settings_save_friend_color((int)c);
}

/* ---- 持久化设置加载 ---- */

/** 在调试 UI 元素创建后调用，根据已加载的 NVS 状态显隐 sysmon/标签 */
static void player_apply_debug_settings(void)
{
    /* sysmon 性能监控 */
    if (s_dbg_on[PLAYER_DBG_PERF_MONITOR]) {
        lv_sysmon_show_performance(NULL);
    } else {
        lv_sysmon_hide_performance(NULL);
    }

    /* 动画名标签 */
    if (s_anim_name_label) {
        if (s_dbg_on[PLAYER_DBG_ANIM_NAME]) {
            lv_obj_remove_flag(s_anim_name_label, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_anim_name_label, LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* 内存标签 */
    if (s_mem_label) {
        if (s_dbg_on[PLAYER_DBG_MEMORY]) {
            lv_obj_remove_flag(s_mem_label, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_mem_label, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void player_load_settings(void)
{
    /* 动画 — 始终从 flash 内置的"开机默认"启动，不持久化 */
    player_set_animation(0);

    /* 扩列 */
    friend_distance_t dist = (friend_distance_t)settings_load_friend_dist(FRIEND_DIST_NEAR);
    if (dist >= FRIEND_DIST_COUNT) dist = FRIEND_DIST_NEAR;
    s_friend_threshold = dist;

    friend_indicator_style_t style = (friend_indicator_style_t)settings_load_friend_style(FRIEND_INDICATOR_DOT);
    if (style >= FRIEND_INDICATOR_COUNT) style = FRIEND_INDICATOR_DOT;
    friend_overlay_set_style(style);

    friend_indicator_color_t color = (friend_indicator_color_t)settings_load_friend_color(FRIEND_COLOR_GREEN);
    if (color >= FRIEND_COLOR_COUNT) color = FRIEND_COLOR_GREEN;
    friend_overlay_set_color(color);

    /* 扩列发现开关 */
    s_friend_enabled = settings_load_friend_enabled(false);

    /* 调试开关（先加载到 s_dbg_on[]，等 UI 创建后再 apply） */
    s_dbg_on[PLAYER_DBG_PERF_MONITOR] = settings_load_dbg_perf(true);
    s_dbg_on[PLAYER_DBG_ANIM_NAME]    = settings_load_dbg_anim(true);
    s_dbg_on[PLAYER_DBG_MEMORY]       = settings_load_dbg_mem(true);
}

/* ---------------------------------------------------------------- */
/* 开机黑屏淡出                                                        */

static void intro_opa_cb(void *var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, v, 0);
}

static void on_intro_done(lv_anim_t *a)
{
    LV_UNUSED(a);
    if (s_intro_overlay) {
        lv_obj_delete(s_intro_overlay);
        s_intro_overlay = NULL;
    }
}

/* ---------------------------------------------------------------- */

void player_create(lv_obj_t *screen, const lv_font_t *font_small)
{
    s_disp = lv_display_get_default();

    /* 1. 视频容器：全屏透明，先创建 */
    s_video_container = lv_obj_create(screen);
    lv_obj_remove_style_all(s_video_container);
    lv_obj_set_size(s_video_container, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_video_container, 0, 0);

    /* 2. 按键捕获层：透明全屏，置于最上层接收按键 */
    s_catcher = lv_obj_create(screen);
    lv_obj_remove_style_all(s_catcher);
    lv_obj_set_size(s_catcher, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(s_catcher, LV_OBJ_FLAG_CLICK_FOCUSABLE);

    /* 3. 充电提示框 */
    charge_box_create(screen, font_small);
    s_charge_timer = lv_timer_create(charge_timer_cb, 500, NULL);

    /* 4. 电量不足警告框 */
    low_box_create(screen, font_small);
    lv_timer_create(low_batt_timer_cb, 500, NULL);

    /* 5. 扩列叠加动画（预创建，默认隐藏） */
    friend_overlay_create(screen);

    /* 5.5 调试叠加层：先创建 UI，再加载设置（start_playback 会更新动画名标签） */
    s_anim_name_label = lv_label_create(screen);
    lv_obj_set_style_text_color(s_anim_name_label, lv_color_hex(0x00FF00), 0);
    lv_obj_set_style_text_font(s_anim_name_label, font_small, 0);
    lv_label_set_text(s_anim_name_label, "?");
    lv_obj_align(s_anim_name_label, LV_ALIGN_BOTTOM_LEFT, 4, -4);

    /* 5.6 内存标签（左下角，动画名上方，两行显示避免超宽） */
    s_mem_label = lv_label_create(screen);
    lv_obj_set_style_text_color(s_mem_label, lv_color_hex(0x00AAFF), 0);
    lv_obj_set_style_text_font(s_mem_label, font_small, 0);
    lv_label_set_text(s_mem_label, "D:?\nP:?");
    lv_obj_align(s_mem_label, LV_ALIGN_BOTTOM_LEFT, 4, -28);

    /* 5.7 每秒更新内存标签 */
    s_dbg_timer = lv_timer_create(dbg_timer_cb, 1000, NULL);

    /* 6. 从 NVS 恢复上次设置并启动动画（首次开机用默认值）。
     *    必须在 debug 标签创建后调用，这样 start_playback() 才能更新动画名标签。
     *    boot_anim 方案下延迟到 player_start()（开机动画结束后）再启动播放。 */
    if (!s_defer_autostart) {
        player_load_settings();
        /* 6.5 根据 NVS 加载的调试开关状态显隐 sysmon 和标签 */
        player_apply_debug_settings();
    }

    /* 7. 黑屏遮罩淡出（全屏黑色矩形覆盖在最上层，淡出后删除）。
     *    开机动画先行（boot_anim）时跳过：屏幕从第一帧起就被动画盖住，
     *    再盖黑罩反而把动画闪没。 */
    if (!s_skip_intro_fade) {
        s_intro_overlay = lv_obj_create(screen);
        lv_obj_remove_style_all(s_intro_overlay);
        lv_obj_set_size(s_intro_overlay, LV_PCT(100), LV_PCT(100));
        lv_obj_set_style_bg_color(s_intro_overlay, lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(s_intro_overlay, LV_OPA_COVER, 0);

        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, s_intro_overlay);
        lv_anim_set_exec_cb(&a, intro_opa_cb);
        lv_anim_set_values(&a, 255, 0);
        lv_anim_set_time(&a, INTRO_MS);
        lv_anim_set_ready_cb(&a, on_intro_done);
        lv_anim_start(&a);
    }

    /* 8. 扩列发现轮询（500ms，初始暂停；若 NVS 记录为开启则自动恢复） */
    s_friend_poll_timer = lv_timer_create(friend_poll_timer_cb, 500, NULL);
    lv_timer_pause(s_friend_poll_timer);
    if (s_friend_enabled) {
        wifi_discovery_start();
        lv_timer_resume(s_friend_poll_timer);
    }
}
