/*
 * 扩列指示器：在播放器顶部显示小圆点或箭头，指示附近有设备
 *
 * 无复杂动画，仅一个静态指示标志，通过 set_active(true/false) 控制显隐。
 * 对象预创建在 player_create 中，默认隐藏。
 */
#pragma once

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    FRIEND_INDICATOR_DOT = 0,     /* 小圆点 */
    FRIEND_INDICATOR_ARROW,       /* 小箭头 ▼ */
    FRIEND_INDICATOR_COUNT
} friend_indicator_style_t;

typedef enum {
    FRIEND_COLOR_GREEN = 0,       /* 亮绿 0x00FF66（默认） */
    FRIEND_COLOR_RED,             /* 红 0xFF3333 */
    FRIEND_COLOR_BLUE,            /* 蓝 0x3399FF */
    FRIEND_COLOR_ORANGE,          /* 橙 0xFF9900 */
    FRIEND_COLOR_WHITE,           /* 白 0xFFFFFF */
    FRIEND_COLOR_CYAN,            /* 青 0x00FFFF */
    FRIEND_COLOR_COUNT
} friend_indicator_color_t;

/* 创建指示器对象（预创建，默认隐藏） */
void friend_overlay_create(lv_obj_t *screen);

/* 切换指示器样式 */
void friend_overlay_set_style(friend_indicator_style_t style);

/* 设置指示器颜色（立即生效） */
void friend_overlay_set_color(friend_indicator_color_t c);

/* 激活/停止指示器：true=显示, false=隐藏 */
void friend_overlay_set_active(bool active);

/* 获取当前状态 */
bool friend_overlay_is_active(void);
friend_indicator_style_t friend_overlay_get_style(void);
friend_indicator_color_t friend_overlay_get_color(void);

/* 样式/颜色 → 中文名 */
const char *friend_indicator_style_name(friend_indicator_style_t s);
const char *friend_indicator_color_name(friend_indicator_color_t c);

#ifdef __cplusplus
}
#endif
