/*
 * 播放器（实机版）
 *
 * 两段式 MJPEG 播放：intro 源只播 1 次（入场动画）→ loop 源无限循环。
 * 开机即播放默认动画。返回键呼出菜单。
 *
 * 从 PC 模拟器迁移新增：充电提示框 / 电力不足警告框。
 */
#pragma once

#include "lvgl.h"

/**
 * @brief 创建播放器 UI 并启动开机黑屏淡出
 *
 * @param screen      活动屏幕（lv_screen_active()）
 * @param font_small  小号字体（提示框文字）
 */
void player_create(lv_obj_t *screen, const lv_font_t *font_small);

/* 按键捕获层（透明全屏，聚焦用，接收 ESC 等按键） */
lv_obj_t *player_get_catcher(void);

/* 当前 MJPEG 播放器句柄（未播放时可能为 NULL；用于菜单/子页联动设置视频覆盖矩形） */
struct mjpeg_player *player_get_mjpeg(void);

/* 运行时切换当前播放的动画（对应"动画列表"选中） */
void player_set_animation(int idx);

/* 跳过开机黑屏淡出遮罩（boot_anim 先行方案：屏幕已被开机动画盖住）。
 * 必须在 player_create 之前调用。 */
void player_skip_intro_fade(void);

/* 延迟自动启动播放（boot_anim 先行方案：player_create 只建 UI 不播动画，
 * 开机动画结束后调 player_start() 启动）。必须在 player_create 之前调用。 */
void player_defer_autostart(void);

/* 启动播放（player_create 延迟了 NVS 设置加载与动画启动时调用） */
void player_start(void);

/* ---- USB 模式支持 ---- */

/**
 * 临时停止当前播放（「USB模式」等场景需腾出存储：FAT 卸载后播放源的
 * FILE* 会悬空，/sd 动画与 /user boot 源同理）。
 * ⚠️ 必须在持 LVGL 锁的上下文调用（菜单回调满足）。
 * 返回 true 表示原先在播放（之后应调 player_resume_playback 恢复）。
 */
bool player_suspend_playback(void);

/**
 * 恢复播放（按默认动画重新起播，flash 内嵌源不依赖任何挂载卷）。
 * ⚠️ 必须在持 LVGL 锁的上下文调用。
 */
void player_resume_playback(void);

int         player_get_anim_count(void);
const char *player_get_anim_name(int idx);

/* ---- 调试信息开关 ---- */

typedef enum {
    PLAYER_DBG_PERF_MONITOR,  /* LVGL sysmon: FPS + CPU + 帧时间 */
    PLAYER_DBG_ANIM_NAME,     /* 当前动画名 */
    PLAYER_DBG_MEMORY,        /* 内存占用 */
    PLAYER_DBG_COUNT
} player_dbg_item_t;

/** 切换指定调试项开关（持久生效） */
void player_dbg_toggle(player_dbg_item_t item);

/** 查询指定调试项是否开启 */
bool player_dbg_is_on(player_dbg_item_t item);

/* ---- 扩列发现 ---- */

#include "wifi/wifi_discovery.h"
#include "friend_overlay.h"

/** 设置扩列发现是否启用（由扩列菜单页控制） */
void player_set_friend_discovery_enabled(bool en);
bool player_get_friend_discovery_enabled(void);

/** 设置/获取扩列触发距离阈值 */
void player_set_friend_distance_threshold(friend_distance_t d);
friend_distance_t player_get_friend_distance_threshold(void);

/** 设置指示器样式 */
void player_set_friend_indicator_style(friend_indicator_style_t s);

/** 设置指示器颜色 */
void player_set_friend_indicator_color(friend_indicator_color_t c);

/** 从 NVS 加载并应用所有持久化设置（player_create 中调用） */
void player_load_settings(void);
