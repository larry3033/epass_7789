/*
 * 菜单浮层 + 子页面
 *
 * 主页面（2026-09-07 drm 风格）：图标网格（动画列表/扩列图/扩列/手机同步/碰一碰）
 * + 亮度滑条 + RGB 氛围灯行 + 设置/关机行（关机经二次确认）。
 * 菜单为全屏不透明浮层（盖住视频）：黑底、白字、暗红高亮焦点项。
 * 子页一律在它之上打开。子页：0=动画列表，1=设置（含设备信息），2=手机同步，
 * 3=扩列，4=扩列图（播放器按 ENTER 也可打开），5=碰一碰。
 */
#pragma once

#include "lvgl.h"

typedef void (*menu_anim_select_cb_t)(int idx);

void menu_create(lv_obj_t *screen, const lv_font_t *font_small, const lv_font_t *font_big);
void menu_set_anim_select_cb(menu_anim_select_cb_t cb);

lv_group_t *menu_group(void);
lv_group_t *sub_group(void);

void menu_open(void);   /* 显示菜单并聚焦第一项 */
void menu_close(void);

/* 根据当前可见浮层（菜单/子页）更新视频播放器的覆盖矩形。
 * app.c 在每次上下文切换后调用，让视频只重绘未被浮层盖住的可见条。 */
void menu_video_cover_update(void);

/* 更新动画列表中"当前播放"指示圆点的位置 */
void menu_set_current_anim(int idx);

void sub_open(int sub_id);
void sub_close(void);

/* 手机同步上传动画/扩列图后调用：标记对应子页下次打开时重建（LVGL 上下文外调用安全） */
void menu_mark_anims_dirty(void);
void menu_mark_friend_dirty(void);
