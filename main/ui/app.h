/*
 * 应用主控：播放器 / 菜单 / 子页 三级上下文 + 按键分发
 *
 * 与 PC 模拟器骨架一致：返回键呼出菜单（非全屏浮层），↑↓ 移焦点，
 * 回车进入，返回退出。动画列表选中 → 切换播放器动画源。
 */
#pragma once

#include "lvgl.h"

/* 启动应用（需在 LVGL 已初始化后调用，内部加锁） */
void app_init(lv_display_t *disp);

/* ESC 的统一出口（按当前上下文回退） */
void app_handle_esc(void);

/* 通用导航按键处理：ESC→回退，UP/DOWN→焦点移动。返回 true 表示已处理。
 * LVGL 9.5 键盘输入只有 NEXT/PREV 触发组导航，UP/DOWN 需自行处理。 */
bool app_handle_nav_key(uint32_t key);

/* 菜单项进入子页 */
void app_enter_sub(int sub_id);

/* 动画列表选中 → 切换播放器动画并回到播放器 */
void app_select_animation(int idx);

const lv_font_t *app_font_small(void);
const lv_font_t *app_font_big(void);
