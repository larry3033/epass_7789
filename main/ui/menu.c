/*
 * menu.c - 菜单浮层 + 子页面
 *
 * 主页面（2026-09-07 drm 风格改造）：图标网格（动画列表/扩列图/扩列/手机同步/
 * 碰一碰/用户 6 项）+ 屏幕亮度滑条 + RGB 氛围灯行（亮度滑条 + 闪烁模式）+
 * 设置/关机行（关机经二次确认面板，IO5 触发外部电路断电）。
 * 菜单为全屏不透明浮层（盖住视频），黑底、白字、暗红高亮焦点项。
 * 头部右侧有电池图标（canvas 自绘）。子页一律在全屏菜单之上打开，
 * 故菜单/子页可见期间视频完全隐藏（配合 mjpeg cover 机制零重绘）。
 * 子页：0=动画列表（可切换播放器动画），1=设置（含设备信息），2=手机同步，
 *       3=扩列，4=扩列图（播放器按确定也可打开），5=碰一碰，6=用户。
 */
#include "menu.h"

#include "app.h"
#include "player.h"
#include "video/mjpeg_player.h"
#include "anim_source.h"
#include "battery_widget.h"
#include "battery_source.h"
#include "led/ambient_led.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "sd_card.h"
#include "screen.h"
#include "display/st7789.h"
#include "esp_partition.h"
#include "wifi/wifi_discovery.h"
#include "wifi/bump_transfer.h"
#include "wifi/phone_sync.h"
#include "usb/usb_msc.h"
#include "friend_overlay.h"
#include "settings_store.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_psram.h"
#include "esp_mac.h"
#include "esp_app_desc.h"

#define MENU_W    EPASS_SCREEN_W  /* 全屏菜单：整屏不透明盖住视频，导航时无需维持视频刷新 */
#define MENU_HEADER_H 26
#define PANEL_PAD 6

/* 主页面布局（240x320，网格+控件行自上而下） */
#define GRID_ROW1_Y   30          /* 网格行1（3 列 76 宽）：动画列表/扩列图/扩列 */
#define GRID_ROW2_Y   106         /* 网格行2（3 列 76 宽）：手机同步/碰一碰/用户 */
#define GRID_CELL_H   72
#define BL_ROW_Y      184         /* 屏幕亮度滑条行 */
#define RGB_ROW_Y     214         /* RGB 亮度 + 闪烁模式行 */
#define BTN_ROW_Y     246         /* 设置/关机行 */
#define BTN_ROW_H     36
#define VER_Y         292         /* 底部版本小字 */

#define COL_BG     0x000000
#define COL_BORDER 0x444444
#define COL_CELL   0x202020   /* 网格/按钮常态底色 */
#define COL_HI     0xA00000   /* 暗红高亮 */
#define COL_TEXT   0xFFFFFF
#define COL_DIM    0x888888

#define MAX_ANIM_ITEMS 64

#define SUB_W        220
#define SUB_H        296
#define SUB_TITLE_H  40
#define ANIM_ITEM_H  36

typedef struct {
    const char *name;
    int         sub_id;
} menu_item_t;

/* 主页面 6 项（2026-09-07 重构：设备信息移入设置，亮度/RGB 直接放主页） */
static const menu_item_t s_items[] = {
    { "动画列表", 0 },
    { "扩列图",   4 },
    { "扩列",     3 },
    { "手机同步", 2 },
    { "碰一碰",   5 },
    { "用户",     6 },
};
#define ITEM_COUNT (sizeof(s_items) / sizeof(s_items[0]))

/* 网格项图标（LVGL 内置 montserrat 16 符号字体，非中文字库；
 * 无"人像"符号，用户页用 HOME 代替） */
static const char *s_item_icons[ITEM_COUNT] = {
    LV_SYMBOL_VIDEO,    /* 动画列表 */
    LV_SYMBOL_IMAGE,    /* 扩列图 */
    LV_SYMBOL_WIFI,     /* 扩列 */
    LV_SYMBOL_CALL,     /* 手机同步 */
    LV_SYMBOL_SHUFFLE,  /* 碰一碰 */
    LV_SYMBOL_HOME,     /* 用户 */
};

static lv_obj_t   *s_menu        = NULL;
static lv_obj_t   *s_items_obj[ITEM_COUNT];
static lv_group_t *s_menu_group  = NULL;

/* 主页面控件：亮度滑条 / RGB 滑条+模式按钮 / 设置、关机按钮 */
static lv_obj_t   *s_bl_slider     = NULL;
static lv_obj_t   *s_bl_pct_lbl    = NULL;
static lv_obj_t   *s_rgb_slider    = NULL;
static lv_obj_t   *s_rgb_mode_btn  = NULL;
static lv_obj_t   *s_settings_btn  = NULL;
static lv_obj_t   *s_shutdown_btn  = NULL;

/* RGB 氛围灯状态（NVS 恢复，主页面滑条/模式按钮同步） */
static ambient_mode_t s_rgb_mode = AMBIENT_MODE_SOLID;
static uint8_t        s_rgb_pct  = 50;
static const char    *s_rgb_mode_names[AMBIENT_MODE_COUNT] = {
    "关闭", "常亮", "呼吸", "闪烁"
};

/* 关机二次确认面板（挂 s_menu 之上，确定=IO5 触发外部断电） */
static lv_obj_t   *s_shutdown_panel   = NULL;
static lv_obj_t   *s_shutdown_catcher = NULL;
static lv_obj_t   *s_shutdown_btns[2];   /* 0=取消 1=确定 */
static int         s_shutdown_sel      = 0;

/* sub_id 直接作为数组索引（0/1/3/4），数组大小须大于最大 sub_id。
 * 不能用 ITEM_COUNT：删除菜单项后 ITEM_COUNT 可能小于最大 sub_id。 */
#define SUB_SLOTS 8
static lv_obj_t   *s_sub[SUB_SLOTS];
static lv_obj_t   *s_sub_target[SUB_SLOTS];
static lv_group_t *s_sub_group   = NULL;

static lv_obj_t   *s_anim_items[MAX_ANIM_ITEMS];
static int         s_anim_item_count = 0;

/* 当前播放动画的指示圆点 */
static lv_obj_t   *s_anim_dot      = NULL;
static int         s_current_anim   = 0;

static const lv_font_t *s_font_small = NULL;
static const lv_font_t *s_font_big   = NULL;
static menu_anim_select_cb_t s_anim_cb = NULL;

/* 手机同步子页 */
static lv_obj_t    *s_psync_labels[3] = { NULL, NULL, NULL };  /* 0=WiFi 1=URL 2=状态 */
static lv_timer_t  *s_psync_timer = NULL;

/* 手机同步上传后待重建标志（LVGL 上下文外置位） */
static bool s_anim_list_dirty = false;
static bool s_friend_dirty    = false;

/* 扩列图资源（重建时释放） */
static uint8_t      *s_friend_pixels = NULL;
static lv_image_dsc_t *s_friend_dsc  = NULL;

static lv_obj_t *make_panel(lv_obj_t *parent, int w, int h);
static lv_obj_t *make_item(lv_obj_t *parent, const char *text);
static void build_menu(void);
static void build_sub_anim_list(void);
static void build_sub_friend_image(void);
static void build_sub_user(void);
static void user_page_refresh(void);
static void build_device_info_panel(void);
static void device_info_show(void);
static void build_shutdown_panel(void);
static void shutdown_confirm_show(void);
static void build_debug_panel(void);
static void debug_panel_show(void);
static void build_battery_calib_panel(void);
static void battery_calib_show(void);
static void battery_calib_hide(void);

/* 当前屏幕亮度 1-100（定义提前：build_menu 与设置区共用） */
static uint8_t s_brightness_pct = 100;

lv_group_t *menu_group(void) { return s_menu_group; }
lv_group_t *sub_group(void)  { return s_sub_group; }

void menu_set_anim_select_cb(menu_anim_select_cb_t cb)
{
    s_anim_cb = cb;
}

/* ---------------------------------------------------------------- */
/* 事件处理                                                           */

static void menu_item_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    if (lv_event_get_code(e) != LV_EVENT_KEY) return;

    uint32_t key = lv_indev_get_key(lv_indev_active());
    if (app_handle_nav_key(key)) return;

    if (key == LV_KEY_ENTER) {
        for (int i = 0; i < (int)ITEM_COUNT; i++) {
            if (obj == s_items_obj[i]) { app_enter_sub(s_items[i].sub_id); break; }
        }
    }
}

static void sub_anim_item_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    if (lv_event_get_code(e) != LV_EVENT_KEY) return;

    uint32_t key = lv_indev_get_key(lv_indev_active());
    if (app_handle_nav_key(key)) return;

    if (key == LV_KEY_ENTER) {
        for (int i = 0; i < s_anim_item_count; i++) {
            if (obj == s_anim_items[i] && s_anim_cb) { s_anim_cb(i); break; }
        }
    }
}

static void sub_catcher_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_KEY) {
        uint32_t key = lv_indev_get_key(lv_indev_active());
        app_handle_nav_key(key);
    }
}

/* ---------------------------------------------------------------- */
/* UI 构建                                                            */

static lv_obj_t *make_panel(lv_obj_t *parent, int w, int h)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_size(p, w, h);
    lv_obj_set_style_bg_color(p, lv_color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(p, lv_color_hex(COL_BORDER), 0);
    lv_obj_set_style_border_width(p, 1, 0);
    lv_obj_set_style_radius(p, 4, 0);
    /* 关滚动条：子项贴边布局会超出 border 内侧内容区，AUTO 模式下
     * 屏幕边缘常显一条 scrollbar，影响观感（2026-09-08 用户反馈）。
     * 全键盘导航本就不靠 scrollbar。 */
    lv_obj_set_scrollbar_mode(p, LV_SCROLLBAR_MODE_OFF);
    return p;
}

static lv_obj_t *make_item(lv_obj_t *parent, const char *text)
{
    lv_obj_t *it = lv_obj_create(parent);
    lv_obj_remove_style_all(it);
    lv_obj_set_size(it, MENU_W - 2 * PANEL_PAD, ANIM_ITEM_H);
    lv_obj_add_flag(it, LV_OBJ_FLAG_CLICK_FOCUSABLE);

    /* 焦点态：暗红高亮 */
    lv_obj_set_style_bg_color(it, lv_color_hex(COL_HI), LV_STATE_FOCUSED);
    lv_obj_set_style_bg_opa(it, LV_OPA_COVER, LV_STATE_FOCUSED);

    lv_obj_t *lbl = lv_label_create(it);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(lbl, s_font_small, 0);
    lv_obj_center(lbl);

    return it;
}

/* ---------------------------------------------------------------- */
/* 主页面控件（2026-09-07 drm 风格改造）                                */

static void brightness_adjust(int dir);   /* 定义在下方设置区 */

/* 亮度滑条：LEFT/RIGHT 调值（自适应步进+持久化），UP/DOWN/ESC 交统一导航。
 * 拦截后 stop_processing，阻止 slider 自带的按键处理（方向约定与我们不同）。 */
static void bl_slider_key_cb(lv_event_t *e)
{
    uint32_t key = lv_event_get_key(e);
    if (key == LV_KEY_LEFT || key == LV_KEY_RIGHT) {
        brightness_adjust(key == LV_KEY_RIGHT ? 1 : -1);
        lv_event_stop_processing(e);
        return;
    }
    app_handle_nav_key(key);
    lv_event_stop_processing(e);
}

/* RGB 亮度滑条：LEFT/RIGHT ±5 步进，实时生效 + NVS write-through */
static void rgb_slider_key_cb(lv_event_t *e)
{
    uint32_t key = lv_event_get_key(e);
    if (key == LV_KEY_LEFT || key == LV_KEY_RIGHT) {
        int pct = (int)s_rgb_pct + (key == LV_KEY_RIGHT ? 5 : -5);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        if (pct != (int)s_rgb_pct) {
            s_rgb_pct = (uint8_t)pct;
            ambient_led_set_config(s_rgb_mode, s_rgb_pct);
            settings_save_rgb_brightness(pct);
            lv_slider_set_value(s_rgb_slider, pct, LV_ANIM_OFF);
        }
        lv_event_stop_processing(e);
        return;
    }
    app_handle_nav_key(key);
    lv_event_stop_processing(e);
}

/* RGB 闪烁模式按钮：ENTER 循环 关闭→常亮→呼吸→闪烁 */
static void rgb_mode_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    if (lv_event_get_code(e) != LV_EVENT_KEY) return;

    uint32_t key = lv_indev_get_key(lv_indev_active());
    if (app_handle_nav_key(key)) return;

    if (key == LV_KEY_ENTER) {
        s_rgb_mode = (ambient_mode_t)((s_rgb_mode + 1) % AMBIENT_MODE_COUNT);
        ambient_led_set_config(s_rgb_mode, s_rgb_pct);
        settings_save_rgb_mode((int)s_rgb_mode);
        lv_label_set_text(lv_obj_get_child(obj, 0), s_rgb_mode_names[s_rgb_mode]);
    }
}

/* 设置按钮：进设置子页 */
static void settings_btn_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_KEY) return;
    uint32_t key = lv_indev_get_key(lv_indev_active());
    if (app_handle_nav_key(key)) return;
    if (key == LV_KEY_ENTER) app_enter_sub(1);
}

/* 关机按钮：弹二次确认面板 */
static void shutdown_btn_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_KEY) return;
    uint32_t key = lv_indev_get_key(lv_indev_active());
    if (app_handle_nav_key(key)) return;
    if (key == LV_KEY_ENTER) shutdown_confirm_show();
}

/* 网格按钮：图标（LVGL 内置 montserrat 16 符号）上、文字下，
 * 常态暗灰底、焦点暗红（延续主菜单配色） */
static lv_obj_t *make_grid_btn(lv_obj_t *parent, int x, int y, int w, int h,
                               const char *icon, const char *text, lv_event_cb_t cb)
{
    lv_obj_t *it = lv_obj_create(parent);
    lv_obj_remove_style_all(it);
    lv_obj_set_pos(it, x, y);
    lv_obj_set_size(it, w, h);
    lv_obj_add_flag(it, LV_OBJ_FLAG_CLICK_FOCUSABLE);

    lv_obj_set_style_bg_color(it, lv_color_hex(COL_CELL), 0);
    lv_obj_set_style_bg_opa(it, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(it, lv_color_hex(COL_BORDER), 0);
    lv_obj_set_style_border_width(it, 1, 0);
    lv_obj_set_style_radius(it, 6, 0);
    lv_obj_set_style_bg_color(it, lv_color_hex(COL_HI), LV_STATE_FOCUSED);
    lv_obj_set_style_bg_opa(it, LV_OPA_COVER, LV_STATE_FOCUSED);

    lv_obj_t *ic = lv_label_create(it);
    lv_label_set_text(ic, icon);
    lv_obj_set_style_text_font(ic, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(ic, lv_color_hex(COL_TEXT), 0);
    lv_obj_align(ic, LV_ALIGN_TOP_MID, 0, 8);

    lv_obj_t *lbl = lv_label_create(it);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(lbl, s_font_small, 0);
    lv_obj_align(lbl, LV_ALIGN_BOTTOM_MID, 0, -10);

    lv_obj_add_event_cb(it, cb, LV_EVENT_KEY, NULL);
    return it;
}

/* 控件行小按钮（RGB 模式 / 设置 / 关机）：文字居中，同网格配色 */
static lv_obj_t *make_ctrl_btn(lv_obj_t *parent, int x, int y, int w, int h,
                               const char *text, lv_event_cb_t cb)
{
    lv_obj_t *it = lv_obj_create(parent);
    lv_obj_remove_style_all(it);
    lv_obj_set_pos(it, x, y);
    lv_obj_set_size(it, w, h);
    lv_obj_add_flag(it, LV_OBJ_FLAG_CLICK_FOCUSABLE);

    lv_obj_set_style_bg_color(it, lv_color_hex(COL_CELL), 0);
    lv_obj_set_style_bg_opa(it, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(it, lv_color_hex(COL_BORDER), 0);
    lv_obj_set_style_border_width(it, 1, 0);
    lv_obj_set_style_radius(it, 6, 0);
    lv_obj_set_style_bg_color(it, lv_color_hex(COL_HI), LV_STATE_FOCUSED);
    lv_obj_set_style_bg_opa(it, LV_OPA_COVER, LV_STATE_FOCUSED);

    lv_obj_t *lbl = lv_label_create(it);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(lbl, s_font_small, 0);
    lv_obj_center(lbl);

    lv_obj_add_event_cb(it, cb, LV_EVENT_KEY, NULL);
    return it;
}

/* 水平滑条：暗红指示 + 白色小圆点 knob，焦点暗红 outline */
static lv_obj_t *make_slider(lv_obj_t *parent, int x, int y, int w,
                             int min, int max, lv_event_cb_t key_cb)
{
    lv_obj_t *sl = lv_slider_create(parent);
    lv_obj_set_pos(sl, x, y);
    lv_obj_set_size(sl, w, 10);
    lv_obj_set_style_bg_color(sl, lv_color_hex(COL_BORDER), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(sl, 4, LV_PART_MAIN);
    lv_obj_set_style_bg_color(sl, lv_color_hex(COL_HI), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(sl, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(sl, 4, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(sl, lv_color_hex(COL_TEXT), LV_PART_KNOB);
    lv_obj_set_style_radius(sl, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(sl, 4, LV_PART_KNOB);   /* knob 收小成圆点 */
    lv_slider_set_range(sl, min, max);

    lv_obj_set_style_outline_color(sl, lv_color_hex(COL_HI), LV_STATE_FOCUSED);
    lv_obj_set_style_outline_width(sl, 2, LV_STATE_FOCUSED);
    lv_obj_set_style_outline_pad(sl, 3, LV_STATE_FOCUSED);

    lv_obj_add_event_cb(sl, key_cb, LV_EVENT_KEY, NULL);
    return sl;
}

static void build_menu(void)
{
    /* 全屏菜单（2026-08-11）：整屏不透明盖住视频。所有子页在它之上打开，
     * 导航/子页切换期间视频完全隐藏 → 即使刷新掉帧用户也看不到；配合 mjpeg
     * cover 机制（cover=整屏），present 定时器每帧零 invalidate，视频完全不重绘。 */
    s_menu = make_panel(lv_screen_active(), MENU_W, EPASS_SCREEN_H);
    lv_obj_set_pos(s_menu, 0, 0);
    lv_obj_set_style_radius(s_menu, 0, 0);   /* 全屏无圆角 */

    /* 头部：标题 + 电池图标（右上） */
    lv_obj_t *header = lv_obj_create(s_menu);
    lv_obj_remove_style_all(header);
    lv_obj_set_size(header, MENU_W, MENU_HEADER_H);
    lv_obj_align(header, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_t *title = lv_label_create(header);
    lv_label_set_text(title, "主菜单");
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, s_font_small, 0);
    lv_obj_align(title, LV_ALIGN_LEFT_MID, 6, 0);
    battery_widget_create(header, s_font_small);

    /* 网格行1（3 列 76 宽）：动画列表 / 扩列图 / 扩列 */
    s_menu_group = lv_group_create();
    static const int grid_x[3] = { 0, 82, 164 };
    for (int i = 0; i < 3; i++) {
        s_items_obj[i] = make_grid_btn(s_menu, grid_x[i], GRID_ROW1_Y, 76, GRID_CELL_H,
                                       s_item_icons[i], s_items[i].name, menu_item_cb);
    }
    /* 网格行2（3 列 76 宽）：手机同步 / 碰一碰 / 用户 */
    for (int i = 3; i < (int)ITEM_COUNT; i++) {
        s_items_obj[i] = make_grid_btn(s_menu, grid_x[i - 3], GRID_ROW2_Y, 76, GRID_CELL_H,
                                       s_item_icons[i], s_items[i].name, menu_item_cb);
    }
    for (int i = 0; i < (int)ITEM_COUNT; i++) {
        lv_group_add_obj(s_menu_group, s_items_obj[i]);
    }

    /* 屏幕亮度行：标签 + 滑条 + 百分比 */
    lv_obj_t *bl_lbl = lv_label_create(s_menu);
    lv_label_set_text(bl_lbl, "亮度");
    lv_obj_set_style_text_color(bl_lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(bl_lbl, s_font_small, 0);
    lv_obj_set_pos(bl_lbl, 4, BL_ROW_Y + 4);

    s_bl_slider = make_slider(s_menu, 48, BL_ROW_Y + 8, 138, 1, 100, bl_slider_key_cb);

    s_bl_pct_lbl = lv_label_create(s_menu);
    lv_obj_set_style_text_color(s_bl_pct_lbl, lv_color_hex(COL_DIM), 0);
    lv_obj_set_style_text_font(s_bl_pct_lbl, s_font_small, 0);
    lv_obj_set_pos(s_bl_pct_lbl, 190, BL_ROW_Y + 4);
    lv_obj_set_width(s_bl_pct_lbl, 48);
    lv_obj_set_style_text_align(s_bl_pct_lbl, LV_TEXT_ALIGN_RIGHT, 0);

    /* RGB 行：标签 + 亮度滑条 + 闪烁模式按钮（同一行） */
    lv_obj_t *rgb_lbl = lv_label_create(s_menu);
    lv_label_set_text(rgb_lbl, "RGB");
    lv_obj_set_style_text_color(rgb_lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(rgb_lbl, s_font_small, 0);
    lv_obj_set_pos(rgb_lbl, 4, RGB_ROW_Y + 4);

    s_rgb_slider = make_slider(s_menu, 48, RGB_ROW_Y + 8, 110, 0, 100, rgb_slider_key_cb);

    s_rgb_mode_btn = make_ctrl_btn(s_menu, 164, RGB_ROW_Y, 74, 26,
                                   s_rgb_mode_names[s_rgb_mode], rgb_mode_cb);

    /* 设置 / 关机行 */
    s_settings_btn = make_ctrl_btn(s_menu, 2, BTN_ROW_Y, 116, BTN_ROW_H, "设置", settings_btn_cb);
    s_shutdown_btn = make_ctrl_btn(s_menu, 122, BTN_ROW_Y, 116, BTN_ROW_H, "关机", shutdown_btn_cb);

    /* 底部版本小字 */
    const esp_app_desc_t *desc = esp_app_get_description();
    lv_obj_t *ver = lv_label_create(s_menu);
    lv_label_set_text_fmt(ver, "epass v%s", desc ? desc->version : "?");
    lv_obj_set_style_text_color(ver, lv_color_hex(COL_DIM), 0);
    lv_obj_set_style_text_font(ver, s_font_small, 0);
    lv_obj_align(ver, LV_ALIGN_TOP_MID, 0, VER_Y);

    /* 焦点组追加顺序 = 导航顺序：网格 5 项 → 亮度滑条 → RGB 滑条 → RGB 模式
     * → 设置 → 关机（网格项已在上方先加入） */
    lv_group_add_obj(s_menu_group, s_bl_slider);
    lv_group_add_obj(s_menu_group, s_rgb_slider);
    lv_group_add_obj(s_menu_group, s_rgb_mode_btn);
    lv_group_add_obj(s_menu_group, s_settings_btn);
    lv_group_add_obj(s_menu_group, s_shutdown_btn);

    /* 恢复持久化状态：屏幕亮度（原在设置子页构建时恢复，改造后移到此） */
    s_brightness_pct = (uint8_t)settings_load_brightness_pct(100);
    st7789_set_brightness(s_brightness_pct);
    lv_slider_set_value(s_bl_slider, (int32_t)s_brightness_pct, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_bl_pct_lbl, "%u%%", (unsigned)s_brightness_pct);

    /* RGB 氛围灯配置（默认常亮 50%） */
    s_rgb_mode = (ambient_mode_t)settings_load_rgb_mode(AMBIENT_MODE_SOLID);
    s_rgb_pct  = (uint8_t)settings_load_rgb_brightness(50);
    ambient_led_set_config(s_rgb_mode, s_rgb_pct);
    lv_slider_set_value(s_rgb_slider, (int32_t)s_rgb_pct, LV_ANIM_OFF);
    lv_label_set_text(lv_obj_get_child(s_rgb_mode_btn, 0), s_rgb_mode_names[s_rgb_mode]);

    lv_obj_add_flag(s_menu, LV_OBJ_FLAG_HIDDEN);
}

/* ---- 关机二次确认面板（drm screen_confirm 风格：取消/确定两按钮，
 *      方向键切换选中，ENTER 执行；焦点钉在 catcher 上不泄漏到菜单组） ---- */

static void shutdown_update_sel(void)
{
    for (int i = 0; i < 2; i++) {
        lv_obj_set_style_bg_color(s_shutdown_btns[i],
            lv_color_hex(i == s_shutdown_sel ? COL_HI : COL_CELL), 0);
    }
}

static void shutdown_dismiss(void)
{
    if (!s_shutdown_panel) return;
    lv_obj_add_flag(s_shutdown_panel, LV_OBJ_FLAG_HIDDEN);
    if (s_shutdown_catcher) lv_group_remove_obj(s_shutdown_catcher);
    if (s_shutdown_btn) lv_group_focus_obj(s_shutdown_btn);   /* 焦点回关机按钮 */
}

static void shutdown_confirm_show(void)
{
    if (!s_shutdown_panel) return;
    s_shutdown_sel = 0;   /* 默认选中「取消」，防误触 */
    shutdown_update_sel();
    lv_obj_remove_flag(s_shutdown_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_shutdown_panel);
    lv_group_add_obj(s_menu_group, s_shutdown_catcher);
    lv_group_focus_obj(s_shutdown_catcher);
}

static void shutdown_catcher_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_KEY) return;

    uint32_t key = lv_indev_get_key(lv_indev_active());
    if (key == LV_KEY_ESC) { shutdown_dismiss(); return; }
    if (key == LV_KEY_UP || key == LV_KEY_DOWN ||
        key == LV_KEY_LEFT || key == LV_KEY_RIGHT) {
        s_shutdown_sel = 1 - s_shutdown_sel;   /* 两按钮之间切换 */
        shutdown_update_sel();
        return;
    }
    if (key == LV_KEY_ENTER) {
        if (s_shutdown_sel == 0) shutdown_dismiss();
        else power_trigger_shutdown();   /* IO5 拉高 → 外部电路断电 */
    }
}

static void build_shutdown_panel(void)
{
    s_shutdown_panel = make_panel(lv_screen_active(), 200, 140);
    lv_obj_center(s_shutdown_panel);

    lv_obj_t *title = lv_label_create(s_shutdown_panel);
    lv_label_set_text(title, "确定要关机吗？");
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, s_font_big, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 12);

    lv_obj_t *hint = lv_label_create(s_shutdown_panel);
    lv_label_set_text(hint, "关机后请手动重新上电");
    lv_obj_set_style_text_color(hint, lv_color_hex(COL_DIM), 0);
    lv_obj_set_style_text_font(hint, s_font_small, 0);
    lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 54);

    /* 取消（默认选中）/ 确定：纯展示按钮，选中态由 catcher 的方向键切换 */
    for (int i = 0; i < 2; i++) {
        lv_obj_t *btn = lv_obj_create(s_shutdown_panel);
        lv_obj_remove_style_all(btn);
        lv_obj_set_pos(btn, i == 0 ? 12 : 104, 92);
        lv_obj_set_size(btn, 84, 36);
        lv_obj_set_style_bg_color(btn, lv_color_hex(COL_CELL), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(COL_BORDER), 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_radius(btn, 6, 0);

        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, i == 0 ? "取消" : "确定");
        lv_obj_set_style_text_color(lbl, lv_color_hex(COL_TEXT), 0);
        lv_obj_set_style_text_font(lbl, s_font_small, 0);
        lv_obj_center(lbl);
        s_shutdown_btns[i] = btn;
    }

    /* 按键捕获层（打开时动态加入菜单组，关闭时移除） */
    lv_obj_t *c = lv_obj_create(s_shutdown_panel);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_event_cb(c, shutdown_catcher_cb, LV_EVENT_KEY, NULL);
    s_shutdown_catcher = c;

    lv_obj_add_flag(s_shutdown_panel, LV_OBJ_FLAG_HIDDEN);
}

static void build_sub_anim_list(void)
{
    lv_obj_t *p = make_panel(lv_screen_active(), SUB_W, SUB_H);
    lv_obj_center(p);
    s_sub[0] = p;

    lv_obj_t *title = lv_label_create(p);
    lv_label_set_text(title, "动画列表");
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, s_font_big, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    /* 可滚动列表容器（组很多时纵向滚动 + 滚动条） */
    lv_obj_t *list = lv_obj_create(p);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, SUB_W, SUB_H - SUB_TITLE_H);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, SUB_TITLE_H - 4);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_layout(list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 2, 0);

    int n = anim_source_get_count();
    if (n > MAX_ANIM_ITEMS) n = MAX_ANIM_ITEMS;
    for (int i = 0; i < n; i++) {
        lv_obj_t *it = make_item(list, anim_source_get_name(i));
        lv_obj_set_size(it, SUB_W - 8, ANIM_ITEM_H);

        lv_obj_add_event_cb(it, sub_anim_item_cb, LV_EVENT_KEY, NULL);
        lv_group_add_obj(s_sub_group, it);
        s_anim_items[i] = it;
        if (i == 0) s_sub_target[0] = it;
    }
    s_anim_item_count = n;

    /* 当前播放动画指示圆点（蓝色，放在第一个条目上） */
    if (n > 0) {
        s_anim_dot = lv_obj_create(s_anim_items[0]);
        lv_obj_remove_style_all(s_anim_dot);
        lv_obj_set_size(s_anim_dot, 8, 8);
        lv_obj_set_style_bg_color(s_anim_dot, lv_palette_main(LV_PALETTE_BLUE), 0);  /* 蓝色 */
        lv_obj_set_style_bg_opa(s_anim_dot, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_anim_dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_align(s_anim_dot, LV_ALIGN_LEFT_MID, 10, 0);
        s_current_anim = 0;
    }

    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
}

/* 手机同步上传动画后重建动画列表子页（保留当前播放指示圆点） */
static void rebuild_anim_list(void)
{
    if (!s_anim_list_dirty) return;
    s_anim_list_dirty = false;

    int cur = s_current_anim;   /* build_sub_anim_list 会重置 s_current_anim，先保存 */
    if (s_sub[0]) {
        lv_obj_delete(s_sub[0]);
        s_sub[0] = NULL;
        s_sub_target[0] = NULL;
    }
    s_anim_dot = NULL;
    s_anim_item_count = 0;
    build_sub_anim_list();

    if (cur > 0 && cur < s_anim_item_count && s_anim_dot) {
        lv_obj_set_parent(s_anim_dot, s_anim_items[cur]);
        lv_obj_align(s_anim_dot, LV_ALIGN_LEFT_MID, 10, 0);
    }
}

/* ---- 设置子页面：无线 / 存储空间 / 设备信息 / 调试开关 ---- */

typedef enum {
    SET_TYPE_ACTION,     /* 按 ENTER 打开存储空间面板 */
    SET_TYPE_DEVINFO,    /* 按 ENTER 打开设备信息面板（2026-09-07 从主菜单移入设置） */
    SET_TYPE_DEBUG,      /* 按 ENTER 打开开发调试面板（2026-09-08 三个调试开关移入） */
    SET_TYPE_TOGGLE,     /* 开关（调试项，状态源 player_dbg） */
    SET_TYPE_RF,         /* 无线射频开关：状态源 wifi_discovery_radio_is_enabled */
    SET_TYPE_USB,        /* USB 模式（MSC U 盘）：状态源 usb_msc_is_active，不持久化 */
} settings_item_type_t;

typedef struct {
    const char        *label;
    settings_item_type_t type;
    player_dbg_item_t dbg_item;    /* SET_TYPE_TOGGLE */
} settings_item_def_t;

static settings_item_def_t s_settings_defs[] = {
    { "无线",        SET_TYPE_RF,      .dbg_item = 0 },
    { "USB模式",     SET_TYPE_USB,     .dbg_item = 0 },
    { "存储空间",    SET_TYPE_ACTION,  .dbg_item = 0 },
    { "设备信息",    SET_TYPE_DEVINFO, .dbg_item = 0 },
    { "开发调试",    SET_TYPE_DEBUG,   .dbg_item = 0 },
};
#define SETTINGS_ITEM_COUNT (sizeof(s_settings_defs) / sizeof(s_settings_defs[0]))

static lv_obj_t *s_settings_items[SETTINGS_ITEM_COUNT];

/* 开发调试面板条目（原设置页三个调试开关，2026-09-08 移入子面板） */
static settings_item_def_t s_debug_defs[] = {
    { "启动信息监控", SET_TYPE_TOGGLE, .dbg_item = PLAYER_DBG_PERF_MONITOR },
    { "显示动画名",  SET_TYPE_TOGGLE,  .dbg_item = PLAYER_DBG_ANIM_NAME },
    { "显示内存占用", SET_TYPE_TOGGLE, .dbg_item = PLAYER_DBG_MEMORY },
    { "电池校准",    SET_TYPE_ACTION,  .dbg_item = 0 },
};
#define DEBUG_ITEM_COUNT (sizeof(s_debug_defs) / sizeof(s_debug_defs[0]))
static lv_obj_t *s_debug_items[DEBUG_ITEM_COUNT];
static lv_obj_t *s_debug_panel = NULL;   /* 开发调试面板（设置内打开） */

/* ---- 电池校准（开发调试内）：充满→拔出→5s 后取电压为满电基准 ---- */
static lv_obj_t   *s_batcal_panel      = NULL;
static lv_obj_t   *s_batcal_catcher    = NULL;
static lv_obj_t   *s_batcal_base_lbl   = NULL;   /* 当前基准电压显示 */
static lv_obj_t   *s_batcal_status_lbl = NULL;   /* 状态/提示文字 */
static lv_timer_t *s_batcal_timer      = NULL;
static lv_obj_t   *s_batcal_entry_item = NULL;   /* 开发调试「电池校准」条目（ESC 回落） */
static lv_obj_t *s_storage_panel = NULL;   /* 存储空间子页面 */
static lv_obj_t *s_storage_labels[3];      /* SD总量/可用, Flash分区 */
static lv_obj_t *s_devinfo_panel = NULL;   /* 设备信息面板（设置内打开） */
static lv_obj_t *s_devinfo_catcher = NULL;

static void settings_update_label(lv_obj_t *item)
{
    uint32_t child_cnt = lv_obj_get_child_count(item);
    for (uint32_t i = 0; i < child_cnt; i++) {
        lv_obj_t *child = lv_obj_get_child(item, (int)i);
        if (!lv_obj_check_type(child, &lv_label_class)) continue;

        settings_item_def_t *def = lv_obj_get_user_data(item);
        if (!def) break;

        char buf[64];
        switch (def->type) {
        case SET_TYPE_TOGGLE: {
            bool on = player_dbg_is_on(def->dbg_item);
            /* 开关标记用「开/关」文字，不用 √：APHT.ttf 的 √ 是 fontTools
             * 手工补的字形，stb_truetype 渲染它死循环（2026-09-07 设置页
             * 第一次布局即卡死根因）。 */
            snprintf(buf, sizeof(buf), "%s %s", on ? "开" : "关", def->label);
            break;
        }
        case SET_TYPE_RF: {
            bool on = wifi_discovery_radio_is_enabled();
            snprintf(buf, sizeof(buf), "%s %s", on ? "开" : "关", def->label);
            break;
        }
        case SET_TYPE_USB: {
            bool on = usb_msc_is_active();
            snprintf(buf, sizeof(buf), "%s %s", on ? "开" : "关", def->label);
            break;
        }
        case SET_TYPE_ACTION:
        case SET_TYPE_DEVINFO:
        case SET_TYPE_DEBUG:
            snprintf(buf, sizeof(buf), "  %s  >", def->label);
            break;
        }
        lv_label_set_text(child, buf);
        break;
    }
}

static lv_obj_t *s_storage_catcher = NULL;

/* 按类型查找设置列表条目对象（ESC 关闭子页后把焦点回落回对应条目）。
 * 用类型查找而非硬编码索引，避免列表项插入/移动导致焦点落到错误条目。 */
static lv_obj_t *settings_item_by_type(settings_item_type_t type)
{
    for (int i = 0; i < (int)SETTINGS_ITEM_COUNT; i++) {
        if (s_settings_defs[i].type == type) return s_settings_items[i];
    }
    return NULL;
}

static void storage_panel_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_KEY) {
        uint32_t key = lv_indev_get_key(lv_indev_active());
        if (key == LV_KEY_ESC) {
            /* 关闭存储子页面，焦点回到设置列表的「存储空间」条目 */
            if (s_storage_panel) lv_obj_add_flag(s_storage_panel, LV_OBJ_FLAG_HIDDEN);
            lv_obj_t *storage_item = settings_item_by_type(SET_TYPE_ACTION);
            if (storage_item) lv_group_focus_obj(storage_item);
            return;  /* 吞掉 ESC，不往上传递 */
        }
    }
}

static void build_sub_storage(void)
{
    /* 面板容器 */
    s_storage_panel = make_panel(lv_screen_active(), SUB_W, 180);
    lv_obj_center(s_storage_panel);

    /* 标题 */
    lv_obj_t *title = lv_label_create(s_storage_panel);
    lv_label_set_text(title, "存储空间");
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, s_font_big, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    /* 信息行（纵向排列） */
    lv_obj_t *list = lv_obj_create(s_storage_panel);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, SUB_W - 16, 100);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 42);
    lv_obj_set_layout(list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_row(list, 6, 0);

    for (int i = 0; i < 3; i++) {
        s_storage_labels[i] = lv_label_create(list);
        lv_obj_set_style_text_color(s_storage_labels[i], lv_color_hex(COL_DIM), 0);
        lv_obj_set_style_text_font(s_storage_labels[i], s_font_small, 0);
        lv_label_set_text(s_storage_labels[i], "---");
    }

    /* 按键捕获 */
    lv_obj_t *c = lv_obj_create(s_storage_panel);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_event_cb(c, storage_panel_cb, LV_EVENT_KEY, NULL);
    lv_group_add_obj(s_sub_group, c);
    s_storage_catcher = c;

    lv_obj_add_flag(s_storage_panel, LV_OBJ_FLAG_HIDDEN);
}

static void storage_show(void)
{
    if (!s_storage_panel) return;

    /* SD 卡信息 */
    sd_card_space_t sd_space;
    if (sd_card_get_space(&sd_space)) {
        lv_label_set_text_fmt(s_storage_labels[0], "SD总量  %uM",
                              (unsigned)(sd_space.total_kb / 1024));
        lv_label_set_text_fmt(s_storage_labels[1], "SD可用  %uM",
                              (unsigned)(sd_space.free_kb / 1024));
    } else {
        lv_label_set_text(s_storage_labels[0], "SD总量  (无卡)");
        lv_label_set_text(s_storage_labels[1], "SD可用  ---");
    }

    /* Flash 分区信息 */
    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, NULL);
    if (part) {
        lv_label_set_text_fmt(s_storage_labels[2], "Flash    %uM",
                              (unsigned)(part->size / 1024 / 1024));
    } else {
        lv_label_set_text(s_storage_labels[2], "Flash    ---");
    }

    /* 显示面板并聚焦 */
    lv_obj_remove_flag(s_storage_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_storage_panel);
    if (s_storage_catcher) lv_group_focus_obj(s_storage_catcher);
}

/* ---- 屏幕亮度（2026-09-07 从设置子页移到主页面滑条） ---- */

/* 步进自适应：低亮度更精细（大范围调光的关键），高亮度大步快调。
 * 主页面亮度滑条 LEFT/RIGHT 每按一次调用，实时写背光 + NVS write-through。 */
static void brightness_adjust(int dir)
{
    int step;
    if (s_brightness_pct < 10)      step = 1;
    else if (s_brightness_pct < 30) step = 2;
    else if (s_brightness_pct < 60) step = 5;
    else                            step = 10;

    int pct = (int)s_brightness_pct;
    if (dir > 0) {
        pct += step;
        if (pct > 100) pct = 100;
    } else {
        pct -= step;
        if (pct < 1) pct = 1;   /* 最低保留 1%，避免"黑屏像坏了" */
    }
    if (pct == (int)s_brightness_pct) return;

    s_brightness_pct = (uint8_t)pct;
    st7789_set_brightness(s_brightness_pct);
    settings_save_brightness_pct(pct);   /* write-through 持久化 */

    /* 同步主页面滑条 + 百分比标签 */
    if (s_bl_slider) lv_slider_set_value(s_bl_slider, (int)s_brightness_pct, LV_ANIM_OFF);
    if (s_bl_pct_lbl) lv_label_set_text_fmt(s_bl_pct_lbl, "%u%%", (unsigned)s_brightness_pct);
}

/* 切换调试开关 + 持久化 + 刷新条目标签（设置页与开发调试面板共用） */
static void settings_toggle_dbg(settings_item_def_t *def, lv_obj_t *item)
{
    player_dbg_toggle(def->dbg_item);
    settings_update_label(item);
    switch (def->dbg_item) {
    case PLAYER_DBG_PERF_MONITOR:
        settings_save_dbg_perf(player_dbg_is_on(def->dbg_item)); break;
    case PLAYER_DBG_ANIM_NAME:
        settings_save_dbg_anim(player_dbg_is_on(def->dbg_item)); break;
    case PLAYER_DBG_MEMORY:
        settings_save_dbg_mem(player_dbg_is_on(def->dbg_item)); break;
    default: break;
    }
}

static void settings_item_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    if (lv_event_get_code(e) != LV_EVENT_KEY) return;

    uint32_t key = lv_indev_get_key(lv_indev_active());
    if (app_handle_nav_key(key)) return;

    if (key == LV_KEY_ENTER) {
        settings_item_def_t *def = lv_obj_get_user_data(obj);
        if (!def) return;

        switch (def->type) {
        case SET_TYPE_TOGGLE:
            settings_toggle_dbg(def, obj);
            break;
        case SET_TYPE_DEVINFO:
            /* 打开设备信息面板（2026-09-07 从主菜单子页移入设置） */
            device_info_show();
            break;
        case SET_TYPE_DEBUG:
            debug_panel_show();
            break;
        case SET_TYPE_RF:
            /* 无线射频电源开关：取反并持久化（扫描恢复在 set_radio_enabled(true) 内处理） */
            {
                bool on = wifi_discovery_radio_is_enabled();
                wifi_discovery_set_radio_enabled(!on);
                settings_save_rf_enabled(!on);
                settings_update_label(obj);
            }
            break;
        case SET_TYPE_USB:
            /* USB 模式（MSC U 盘）：运行时开关，故意不持久化（重启自动回关，
             * 保证 USB 口默认恢复为 USB-Serial-JTAG 日志/烧录/JTAG）。开启后
             * /user 让给 PC（is_mounted=false，各读取方走 /sd 回退） */
            {
                esp_err_t err = usb_msc_is_active() ? usb_msc_stop() : usb_msc_start();
                if (err != ESP_OK) {
                    ESP_LOGW("menu", "usb mode toggle failed: %s", esp_err_to_name(err));
                }
                settings_update_label(obj);
            }
            break;
        case SET_TYPE_ACTION:
            storage_show();
            break;
        }
    }
}

static void build_sub_settings(void)
{
    lv_obj_t *p = make_panel(lv_screen_active(), SUB_W, SUB_H);
    lv_obj_center(p);
    s_sub[1] = p;

    /* 标题 */
    lv_obj_t *title = lv_label_create(p);
    lv_label_set_text(title, "设置");
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, s_font_big, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    /* 可滚动列表 */
    lv_obj_t *list = lv_obj_create(p);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, SUB_W, SUB_H - SUB_TITLE_H);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, SUB_TITLE_H - 4);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_layout(list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 2, 0);

    for (int i = 0; i < (int)SETTINGS_ITEM_COUNT; i++) {
        settings_item_def_t *def = &s_settings_defs[i];

        /* 先建一个占位标签（settings_update_label 会覆盖） */
        lv_obj_t *it = make_item(list, def->label);
        lv_obj_set_size(it, SUB_W - 8, ANIM_ITEM_H);
        lv_obj_set_user_data(it, (void *)def);
        lv_obj_add_event_cb(it, settings_item_cb, LV_EVENT_KEY, NULL);
        lv_group_add_obj(s_sub_group, it);
        s_settings_items[i] = it;
        if (i == 0) s_sub_target[1] = it;

        /* 更新标签文字 */
        settings_update_label(it);
    }

    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
}

/* ---- 开发调试面板（设置内打开，收纳三个调试开关） ---- */

/* ESC 在此吞掉：关调试面板回设置列表「开发调试」条目，不上抛关设置子页 */
static void debug_item_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    if (lv_event_get_code(e) != LV_EVENT_KEY) return;

    uint32_t key = lv_indev_get_key(lv_indev_active());
    if (key == LV_KEY_ESC) {
        if (s_debug_panel) lv_obj_add_flag(s_debug_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_t *item = settings_item_by_type(SET_TYPE_DEBUG);
        if (item) lv_group_focus_obj(item);
        return;
    }
    if (app_handle_nav_key(key)) return;

    if (key == LV_KEY_ENTER) {
        settings_item_def_t *def = lv_obj_get_user_data(obj);
        if (def && def->type == SET_TYPE_TOGGLE) {
            settings_toggle_dbg(def, obj);
        } else if (def && def->type == SET_TYPE_ACTION) {
            battery_calib_show();   /* 开发调试内目前仅「电池校准」一个 ACTION */
        }
    }
}

static void build_debug_panel(void)
{
    s_debug_panel = make_panel(lv_screen_active(), SUB_W, 190);
    lv_obj_center(s_debug_panel);

    /* 标题 */
    lv_obj_t *title = lv_label_create(s_debug_panel);
    lv_label_set_text(title, "开发调试");
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, s_font_big, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    /* 条目列表（同设置列表样式） */
    lv_obj_t *list = lv_obj_create(s_debug_panel);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, SUB_W, 3 * ANIM_ITEM_H + 8);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 42);
    lv_obj_set_layout(list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 2, 0);

    for (int i = 0; i < (int)DEBUG_ITEM_COUNT; i++) {
        settings_item_def_t *def = &s_debug_defs[i];
        lv_obj_t *it = make_item(list, def->label);
        lv_obj_set_size(it, SUB_W - 8, ANIM_ITEM_H);
        lv_obj_set_user_data(it, (void *)def);
        lv_obj_add_event_cb(it, debug_item_cb, LV_EVENT_KEY, NULL);
        lv_group_add_obj(s_sub_group, it);
        s_debug_items[i] = it;
        if (def->type == SET_TYPE_ACTION) s_batcal_entry_item = it;
        settings_update_label(it);
    }

    lv_obj_add_flag(s_debug_panel, LV_OBJ_FLAG_HIDDEN);
}

static void debug_panel_show(void)
{
    if (!s_debug_panel) return;
    lv_obj_remove_flag(s_debug_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_debug_panel);
    if (s_debug_items[0]) lv_group_focus_obj(s_debug_items[0]);
}

/* ---- 电池校准面板 ----
 *
 * 流程（用户 2026-09-08 定案）：
 *   1. 插充电器充电 → 等待「充满」（TP4057 STB 低）
 *   2. 充满后拔出充电器 → 5s 稳定（电压从浮充回落）
 *   3. 取此时电压为满电基准，NVS 持久化，电量显示改按此基准换算
 * 校准起点（2026-09-08 用户定案）：充满电且充电器连接（TP4057 STB 低）
 * 才开始；不满足只提示，不算失败。
 * 失败（不落盘）：
 *   - 5s 稳定期内重新插上充电器
 *   - 采样电压超出 3800~4400mV 合理区间
 *   - 校准中按 ESC 主动取消 */

typedef enum {
    CAL_WAIT_READY,    /* 未满足「充满+充电器连接」：显示提示，满足后自动开始 */
    CAL_WAIT_UNPLUG,   /* 已充满，等拔出 */
    CAL_SETTLE,        /* 已拔出，5s 倒计时 */
    CAL_DONE_OK,       /* 成功 */
    CAL_DONE_FAIL,     /* 失败（显示原因） */
} batcal_state_t;

#define BATCAL_POLL_MS      500
#define BATCAL_SETTLE_TICKS 10          /* 10 × 500ms = 5s */

static batcal_state_t s_cal_state = CAL_WAIT_READY;
static int s_cal_ticks = 0;             /* SETTLE 剩余 tick */

static void batcal_update_base_lbl(void)
{
    if (!s_batcal_base_lbl) return;
    lv_label_set_text_fmt(s_batcal_base_lbl, "当前基准 %dmV", battery_source_full_mv());
}

static void batcal_status(const char *txt)
{
    if (s_batcal_status_lbl) lv_label_set_text(s_batcal_status_lbl, txt);
}

static void batcal_finish(bool ok, const char *reason)
{
    if (s_batcal_timer) {
        lv_timer_delete(s_batcal_timer);
        s_batcal_timer = NULL;
    }
    s_cal_state = ok ? CAL_DONE_OK : CAL_DONE_FAIL;
    if (ok) {
        batcal_update_base_lbl();
        batcal_status("校准完成，电量已按新基准显示\n按返回键退出");
    } else {
        batcal_status(reason);
    }
}

static void batcal_tick(lv_timer_t *t)
{
    LV_UNUSED(t);
    charge_state_t st = battery_source_get_charge_state();

    switch (s_cal_state) {
    case CAL_WAIT_READY:
        /* 2026-09-08 用户定案：只有「充满电且充电器连接」才允许开始校准。
         * 不满足时仅提示（不判失败）—— 满足后自动进入等拔出阶段。 */
        if (st == CHARGE_FULL) {
            s_cal_state = CAL_WAIT_UNPLUG;
            batcal_status("已充满，请拔出充电器");
        } else {
            batcal_status("请在设备充满电且连接充电器\n后进行校准");
        }
        break;

    case CAL_WAIT_UNPLUG:
        if (st == CHARGE_NONE) {
            s_cal_state = CAL_SETTLE;
            s_cal_ticks = BATCAL_SETTLE_TICKS;
            batcal_status("已拔出，测量中… 5s");
        } else if (st == CHARGE_CHARGING) {
            /* 充满后又插回：回到起点（继续充满再拔） */
            s_cal_state = CAL_WAIT_READY;
            batcal_status("请在设备充满电且连接充电器\n后进行校准");
        }
        break;

    case CAL_SETTLE:
        if (st != CHARGE_NONE) {
            batcal_finish(false, "校准失败：稳定期内重新插入充电器\n按返回键退出");
            break;
        }
        s_cal_ticks--;
        if (s_cal_ticks > 0) {
            char buf[48];
            snprintf(buf, sizeof(buf), "已拔出，测量中… %ds", (s_cal_ticks + 1) / 2);
            batcal_status(buf);
        } else {
            /* 采样：多轮取平均进一步滤波（get_voltage_mv 内部已 4 次平均） */
            int mv = 0;
            for (int i = 0; i < 4; i++) mv += battery_source_get_voltage_mv();
            mv /= 4;
            if (mv < 3800 || mv > 4400) {
                batcal_finish(false, "校准失败：采样电压异常\n按返回键退出");
            } else {
                battery_source_set_full_mv(mv);
                batcal_finish(true, NULL);
            }
        }
        break;

    default:
        break;
    }
}

static void batcal_catcher_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_KEY) {
        uint32_t key = lv_indev_get_key(lv_indev_active());
        if (key == LV_KEY_ESC) {
            /* 校准未完成时 ESC = 主动取消，不落盘 */
            battery_calib_hide();
            return;
        }
        /* 其余键吞掉：校准期间不响应导航（面板外无其他焦点） */
    }
}

static void build_battery_calib_panel(void)
{
    s_batcal_panel = make_panel(lv_screen_active(), SUB_W, 190);
    lv_obj_center(s_batcal_panel);

    lv_obj_t *title = lv_label_create(s_batcal_panel);
    lv_label_set_text(title, "电池校准");
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, s_font_big, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    /* 当前核准基准（校准成功后刷新） */
    s_batcal_base_lbl = lv_label_create(s_batcal_panel);
    lv_obj_set_style_text_color(s_batcal_base_lbl, lv_color_hex(COL_DIM), 0);
    lv_obj_set_style_text_font(s_batcal_base_lbl, s_font_small, 0);
    lv_obj_align(s_batcal_base_lbl, LV_ALIGN_TOP_MID, 0, 42);
    batcal_update_base_lbl();

    /* 状态文字（多行，动态更新） */
    s_batcal_status_lbl = lv_label_create(s_batcal_panel);
    lv_obj_set_style_text_color(s_batcal_status_lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(s_batcal_status_lbl, s_font_small, 0);
    lv_obj_set_style_text_align(s_batcal_status_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(s_batcal_status_lbl, LV_ALIGN_TOP_MID, 0, 90);
    lv_label_set_text(s_batcal_status_lbl, "");

    /* 按键捕获层 */
    lv_obj_t *c = lv_obj_create(s_batcal_panel);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_event_cb(c, batcal_catcher_cb, LV_EVENT_KEY, NULL);
    lv_group_add_obj(s_sub_group, c);
    s_batcal_catcher = c;

    lv_obj_add_flag(s_batcal_panel, LV_OBJ_FLAG_HIDDEN);
}

static void battery_calib_show(void)
{
    if (!s_batcal_panel) return;
    s_cal_state = CAL_WAIT_READY;
    batcal_update_base_lbl();
    batcal_status("请在设备充满电且连接充电器\\n后进行校准");
    lv_obj_remove_flag(s_batcal_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_batcal_panel);
    if (s_batcal_catcher) lv_group_focus_obj(s_batcal_catcher);
    if (s_batcal_timer) lv_timer_delete(s_batcal_timer);
    s_batcal_timer = lv_timer_create(batcal_tick, BATCAL_POLL_MS, NULL);
}

/* 关闭校准面板：停轮询、隐藏、焦点回开发调试「电池校准」条目。
 * 校准未完成即关（ESC / sub_close 兜底）= 放弃，不落盘。 */
static void battery_calib_hide(void)
{
    if (s_batcal_timer) {
        lv_timer_delete(s_batcal_timer);
        s_batcal_timer = NULL;
    }
    if (s_batcal_panel) lv_obj_add_flag(s_batcal_panel, LV_OBJ_FLAG_HIDDEN);
    if (s_batcal_entry_item) lv_group_focus_obj(s_batcal_entry_item);
}

/* ---- 扩列交友：WiFi 近场发现 + 指示器样式选择 ---- */

#define FRIEND_INDICATOR_COUNT 2
#define FRIEND_DIST_COUNT      3
#define FRIEND_SETTING_COUNT   4
#define MAX_FRIEND_DEVICE_LABELS 8

static const char *s_friend_indicator_names[] = {"圆点", "箭头"};
static int         s_friend_indicator_idx = 0;
static const char *s_friend_dist_names[] = {"很近", "附近", "稍远"};
static int         s_friend_dist_idx  = 1;  /* 默认 "附近" */
static const char *s_friend_color_names[] = {"绿色", "红色", "蓝色", "橙色", "白色", "青色"};
static int         s_friend_color_idx = 0;
static bool        s_friend_discovery_on = false;

static lv_obj_t   *s_friend_items[FRIEND_SETTING_COUNT];
static lv_obj_t   *s_friend_dev_header = NULL;
static lv_obj_t   *s_friend_dev_labels[MAX_FRIEND_DEVICE_LABELS];
static lv_timer_t *s_friend_refresh_timer = NULL;

static void friend_discovery_update_label(lv_obj_t *item)
{
    uint32_t child_cnt = lv_obj_get_child_count(item);
    for (uint32_t i = 0; i < child_cnt; i++) {
        lv_obj_t *child = lv_obj_get_child(item, (int)i);
        if (!lv_obj_check_type(child, &lv_label_class)) continue;

        intptr_t idx = (intptr_t)lv_obj_get_user_data(item);
        char buf[64];
        switch (idx) {
        case 0: /* 指示样式 */
            snprintf(buf, sizeof(buf), "指示  %s  >", s_friend_indicator_names[s_friend_indicator_idx]);
            break;
        case 1: /* 触发距离 */
            snprintf(buf, sizeof(buf), "距离  %s  >", s_friend_dist_names[s_friend_dist_idx]);
            break;
        case 2: /* 颜色 */
            snprintf(buf, sizeof(buf), "颜色  %s  >", s_friend_color_names[s_friend_color_idx]);
            break;
        case 3: /* 发现开关 */
            snprintf(buf, sizeof(buf), "发现  %s", s_friend_discovery_on ? "[停止]" : "[开始]");
            break;
        }
        lv_label_set_text(child, buf);
        break;
    }
}

static void friend_refresh_device_list(void)
{
    if (!s_friend_dev_header) return;

    /* 无线射频关闭：不查询驱动，显示「(无线已关)」并隐藏设备列表 */
    if (!wifi_discovery_radio_is_enabled()) {
        if (s_friend_dev_labels[0]) {
            lv_label_set_text(s_friend_dev_labels[0], "(无线已关)");
            lv_obj_remove_flag(s_friend_dev_labels[0], LV_OBJ_FLAG_HIDDEN);
        }
        for (int i = 1; i < MAX_FRIEND_DEVICE_LABELS; i++) {
            if (s_friend_dev_labels[i]) {
                lv_obj_add_flag(s_friend_dev_labels[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
        return;
    }

    friend_device_t devices[16];
    int count = wifi_discovery_get_devices(devices, 16);

    for (int i = 0; i < MAX_FRIEND_DEVICE_LABELS; i++) {
        if (!s_friend_dev_labels[i]) continue;

        if (i < count) {
            lv_label_set_text_fmt(s_friend_dev_labels[i], "%s%s  %ddBm",
                                  devices[i].name,
                                  friend_distance_name(devices[i].distance),
                                  devices[i].rssi);
            lv_obj_remove_flag(s_friend_dev_labels[i], LV_OBJ_FLAG_HIDDEN);
        } else if (i == 0 && count == 0) {
            lv_label_set_text(s_friend_dev_labels[0], "(没有发现设备)");
            lv_obj_remove_flag(s_friend_dev_labels[0], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_friend_dev_labels[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void friend_discovery_item_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    if (lv_event_get_code(e) != LV_EVENT_KEY) return;

    uint32_t key = lv_indev_get_key(lv_indev_active());
    if (app_handle_nav_key(key)) return;

    if (key == LV_KEY_ENTER) {
        intptr_t idx = (intptr_t)lv_obj_get_user_data(obj);

        switch (idx) {
        case 0: /* 指示样式 */
            s_friend_indicator_idx = (s_friend_indicator_idx + 1) % FRIEND_INDICATOR_COUNT;
            player_set_friend_indicator_style((friend_indicator_style_t)s_friend_indicator_idx);
            friend_discovery_update_label(obj);
            break;

        case 1: /* 触发距离 */
            s_friend_dist_idx = (s_friend_dist_idx + 1) % FRIEND_DIST_COUNT;
            {
                /* 映射: 0=很近(IMMEDIATE), 1=附近(NEAR), 2=稍远(MEDIUM) */
                friend_distance_t map[] = {
                    FRIEND_DIST_IMMEDIATE, FRIEND_DIST_NEAR, FRIEND_DIST_MEDIUM
                };
                player_set_friend_distance_threshold(map[s_friend_dist_idx]);
            }
            friend_discovery_update_label(obj);
            break;

        case 2: /* 颜色 */
            s_friend_color_idx = (s_friend_color_idx + 1) % FRIEND_COLOR_COUNT;
            player_set_friend_indicator_color((friend_indicator_color_t)s_friend_color_idx);
            friend_discovery_update_label(obj);
            break;

        case 3: /* 发现开关 */
            s_friend_discovery_on = !s_friend_discovery_on;
            if (s_friend_discovery_on) {
                wifi_discovery_start();
                player_set_friend_discovery_enabled(true);
            } else {
                wifi_discovery_stop();
                player_set_friend_discovery_enabled(false);
            }
            friend_discovery_update_label(obj);
            /* 列表区显隐 */
            if (s_friend_dev_header) {
                s_friend_discovery_on
                    ? lv_obj_remove_flag(s_friend_dev_header, LV_OBJ_FLAG_HIDDEN)
                    : lv_obj_add_flag(s_friend_dev_header, LV_OBJ_FLAG_HIDDEN);
                for (int i = 0; i < MAX_FRIEND_DEVICE_LABELS; i++) {
                    if (s_friend_dev_labels[i]) {
                        s_friend_discovery_on
                            ? lv_obj_remove_flag(s_friend_dev_labels[i], LV_OBJ_FLAG_HIDDEN)
                            : lv_obj_add_flag(s_friend_dev_labels[i], LV_OBJ_FLAG_HIDDEN);
                    }
                }
            }
            break;
        }
    }
}

/* ---- 手机同步：WiFi 热点 + HTTP 内容管理 ---- */

static void psync_timer_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    if (!s_psync_labels[2]) return;
    if (!wifi_discovery_radio_is_enabled()) {
        lv_label_set_text(s_psync_labels[2], "(无线已关)");
        return;
    }
    if (!phone_sync_is_running()) {
        lv_label_set_text(s_psync_labels[2], "Starting...");
        return;
    }
    int n = phone_sync_client_count();
    if (n > 0) {
        lv_label_set_text_fmt(s_psync_labels[2], "%d phone connected", n);
    } else {
        lv_label_set_text(s_psync_labels[2], "Idle - waiting phone");
    }
}

static void build_sub_phone_sync(void)
{
    lv_obj_t *p = make_panel(lv_screen_active(), SUB_W, SUB_H);
    lv_obj_center(p);
    s_sub[2] = p;

    /* 标题 */
    lv_obj_t *title = lv_label_create(p);
    lv_label_set_text(title, "手机同步");
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, s_font_big, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    /* 热点名（= 设备名；IP 固定 192.168.4.1 不显示，手机 app 固定请求） */
    char line[96];
    snprintf(line, sizeof(line), "WiFi: %s", wifi_discovery_get_my_name());
    lv_obj_t *lbl = lv_label_create(p);
    lv_label_set_text(lbl, line);
    lv_obj_set_style_text_color(lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(lbl, s_font_small, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_MID, 0, 70);
    s_psync_labels[0] = lbl;

    /* 状态行（每秒刷新） */
    lbl = lv_label_create(p);
    lv_label_set_text(lbl, "Idle");
    lv_obj_set_style_text_color(lbl, lv_color_hex(COL_DIM), 0);
    lv_obj_set_style_text_font(lbl, s_font_small, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_MID, 0, 110);
    s_psync_labels[2] = lbl;

    /* 操作说明（ASCII） */
    lv_obj_t *hint = lv_label_create(p);
    lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
    lv_label_set_text(hint, "Phone: join this WiFi,\nthen sync via epass app.\n\nUpload: animation (mjpeg),\nfriend.raw, device name & bio.");
    lv_obj_set_style_text_color(hint, lv_color_hex(COL_DIM), 0);
    lv_obj_set_style_text_font(hint, s_font_small, 0);
    lv_obj_set_width(hint, SUB_W - 14);
    lv_obj_align(hint, LV_ALIGN_TOP_MID, 0, 150);

    /* 按键捕获层（ESC 返回菜单） */
    lv_obj_t *c = lv_obj_create(p);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_event_cb(c, sub_catcher_cb, LV_EVENT_KEY, NULL);
    lv_group_add_obj(s_sub_group, c);
    s_sub_target[2] = c;

    s_psync_timer = lv_timer_create(psync_timer_cb, 1000, NULL);
    lv_timer_pause(s_psync_timer);

    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
}

/* ---- 用户页：个人名字 / WiFi 名 / 简介（meta.json，手机同步可改） ---- */

static lv_obj_t *s_user_name_lbl = NULL;
static lv_obj_t *s_user_wifi_lbl = NULL;
static lv_obj_t *s_user_bio_lbl  = NULL;

/* 进入时刷新：user/bio 经手机同步 /api/meta 即时生效（内存缓存），
 * WiFi 名读 wifi_discovery（设备名改动需重启，这里读到的即当前 SSID） */
static void user_page_refresh(void)
{
    if (!s_user_name_lbl) return;
    const char *user = phone_sync_get_user();
    lv_label_set_text_fmt(s_user_name_lbl, "名字: %s", user[0] ? user : "未设置");
    lv_label_set_text_fmt(s_user_wifi_lbl, "WiFi: %s", wifi_discovery_get_my_name());
    const char *bio = phone_sync_get_bio();
    lv_label_set_text(s_user_bio_lbl, bio[0] ? bio : "暂无简介");
}

static void build_sub_user(void)
{
    lv_obj_t *p = make_panel(lv_screen_active(), SUB_W, SUB_H);
    lv_obj_center(p);
    s_sub[6] = p;

    /* 标题 */
    lv_obj_t *title = lv_label_create(p);
    lv_label_set_text(title, "用户");
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, s_font_big, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    /* 个人名字（meta.json 的 user 字段） */
    lv_obj_t *lbl = lv_label_create(p);
    lv_label_set_text(lbl, "名字: ");
    lv_obj_set_style_text_color(lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(lbl, s_font_small, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 12, 70);
    s_user_name_lbl = lbl;

    /* WiFi 名（= 设备名，即热点 SSID） */
    lbl = lv_label_create(p);
    lv_label_set_text(lbl, "WiFi: ");
    lv_obj_set_style_text_color(lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(lbl, s_font_small, 0);
    lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 12, 100);
    s_user_wifi_lbl = lbl;

    /* 简介（meta.json 的 bio 字段，自动换行） */
    lv_obj_t *bio_title = lv_label_create(p);
    lv_label_set_text(bio_title, "简介");
    lv_obj_set_style_text_color(bio_title, lv_color_hex(COL_DIM), 0);
    lv_obj_set_style_text_font(bio_title, s_font_small, 0);
    lv_obj_align(bio_title, LV_ALIGN_TOP_LEFT, 12, 140);

    lbl = lv_label_create(p);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(lbl, "");
    lv_obj_set_style_text_color(lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(lbl, s_font_small, 0);
    lv_obj_set_width(lbl, SUB_W - 24);
    lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 12, 168);
    s_user_bio_lbl = lbl;

    /* 按键捕获层（ESC 返回菜单） */
    lv_obj_t *c = lv_obj_create(p);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_event_cb(c, sub_catcher_cb, LV_EVENT_KEY, NULL);
    lv_group_add_obj(s_sub_group, c);
    s_sub_target[6] = c;

    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
}

static void build_sub_friend_discovery(void)
{
    lv_obj_t *p = make_panel(lv_screen_active(), SUB_W, SUB_H);
    lv_obj_center(p);
    s_sub[3] = p;

    /* 标题 */
    lv_obj_t *title = lv_label_create(p);
    lv_label_set_text(title, "扩列交友");
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, s_font_big, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    /* 可滚动列表 */
    lv_obj_t *list = lv_obj_create(p);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, SUB_W, SUB_H - SUB_TITLE_H);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, SUB_TITLE_H - 4);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_layout(list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 2, 0);

    /* 4 个设置项：指示样式 / 触发距离 / 颜色 / 发现开关 */
    for (int i = 0; i < FRIEND_SETTING_COUNT; i++) {
        lv_obj_t *it = make_item(list, "");
        lv_obj_set_size(it, SUB_W - 8, ANIM_ITEM_H);
        lv_obj_set_user_data(it, (void *)(intptr_t)i);
        lv_obj_add_event_cb(it, friend_discovery_item_cb, LV_EVENT_KEY, NULL);
        lv_group_add_obj(s_sub_group, it);
        s_friend_items[i] = it;
        if (i == 0) s_sub_target[3] = it;
        friend_discovery_update_label(it);
    }

    /* 设备列表区（默认隐藏，开启发现后显示） */
    s_friend_dev_header = lv_label_create(list);
    lv_label_set_text(s_friend_dev_header, "附近设备:");
    lv_obj_set_style_text_color(s_friend_dev_header, lv_color_hex(COL_DIM), 0);
    lv_obj_set_style_text_font(s_friend_dev_header, s_font_small, 0);
    lv_obj_set_style_pad_top(s_friend_dev_header, 8, 0);
    lv_obj_add_flag(s_friend_dev_header, LV_OBJ_FLAG_HIDDEN);

    for (int i = 0; i < MAX_FRIEND_DEVICE_LABELS; i++) {
        s_friend_dev_labels[i] = lv_label_create(list);
        lv_obj_set_style_text_color(s_friend_dev_labels[i], lv_color_hex(COL_DIM), 0);
        lv_obj_set_style_text_font(s_friend_dev_labels[i], s_font_small, 0);
        lv_obj_add_flag(s_friend_dev_labels[i], LV_OBJ_FLAG_HIDDEN);
    }

    /* 刷新定时器：每秒更新一次设备列表 */
    s_friend_refresh_timer = lv_timer_create(
        (lv_timer_cb_t)friend_refresh_device_list, 1000, NULL);
    lv_timer_pause(s_friend_refresh_timer);

    /* 从 NVS 恢复 UI 索引（player 已从 NVS 加载并应用到 friend_overlay） */
    s_friend_indicator_idx = (int)friend_overlay_get_style();
    s_friend_color_idx     = (int)friend_overlay_get_color();
    {
        friend_distance_t d = player_get_friend_distance_threshold();
        if (d == FRIEND_DIST_IMMEDIATE) s_friend_dist_idx = 0;
        else if (d == FRIEND_DIST_NEAR) s_friend_dist_idx = 1;
        else s_friend_dist_idx = 2;
    }
    /* 恢复发现开关状态 */
    s_friend_discovery_on = player_get_friend_discovery_enabled();
    if (s_friend_discovery_on) {
        /* 设备列表区已在 player_load_settings 中启动了 WiFi 和轮询，这里同步 UI */
        if (s_friend_dev_header) lv_obj_remove_flag(s_friend_dev_header, LV_OBJ_FLAG_HIDDEN);
        for (int i = 0; i < MAX_FRIEND_DEVICE_LABELS; i++) {
            if (s_friend_dev_labels[i]) lv_obj_remove_flag(s_friend_dev_labels[i], LV_OBJ_FLAG_HIDDEN);
        }
        if (s_friend_refresh_timer) lv_timer_resume(s_friend_refresh_timer);
    }
    for (int i = 0; i < FRIEND_SETTING_COUNT; i++) {
        if (s_friend_items[i]) friend_discovery_update_label(s_friend_items[i]);
    }

    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
}

/* ---- 扩列图：加载 friend.raw（/user 优先，/sd 回退）全尺寸显示 ---- */

#define FRIEND_RAW_W  EPASS_SCREEN_W
#define FRIEND_RAW_H  EPASS_SCREEN_H

static void free_friend_image(void)
{
    if (s_friend_pixels) {
        heap_caps_free(s_friend_pixels);
        s_friend_pixels = NULL;
    }
    if (s_friend_dsc) {
        lv_free(s_friend_dsc);
        s_friend_dsc = NULL;
    }
}

/* 手机同步上传 friend.raw 后重建扩列图子页 */
static void rebuild_sub_friend_image(void)
{
    if (!s_friend_dirty) return;
    s_friend_dirty = false;

    if (s_sub[4]) {
        lv_obj_delete(s_sub[4]);
        s_sub[4] = NULL;
        s_sub_target[4] = NULL;
        free_friend_image();
    }
    build_sub_friend_image();
}

static void build_sub_friend_image(void)
{
    /* 全屏图片（2026-08-11 用户定案）：friend.raw 即屏幕尺寸（240×320），1:1 铺满整屏，
     * 无标题文字。盖住整屏 → mjpeg cover 仍是全屏，present 定时器零重绘。 */
    lv_obj_t *p = make_panel(lv_screen_active(), MENU_W, EPASS_SCREEN_H);
    lv_obj_set_pos(p, 0, 0);
    lv_obj_set_style_radius(p, 0, 0);
    s_sub[4] = p;

    /* 加载 raw 图片：内置用户分区优先（2026-09-07 迁移），SD 回退 */
    FILE *f = NULL;
    for (int i = 0; i < 2 && !f; i++) {
        static const char *raw_paths[] = { "/user/friend.raw", "/sd/friend.raw" };
        f = fopen(raw_paths[i], "rb");
    }
    if (!f) {
        lv_obj_t *d = lv_label_create(p);
        lv_label_set_text(d, "(无扩列图)");
        lv_obj_set_style_text_color(d, lv_color_hex(COL_DIM), 0);
        lv_obj_set_style_text_font(d, s_font_small, 0);
        lv_obj_center(d);
        goto catcher;
    }

    size_t size = FRIEND_RAW_W * FRIEND_RAW_H * 2;
    s_friend_pixels = heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
    if (!s_friend_pixels) {
        fclose(f);
        lv_obj_t *d = lv_label_create(p);
        lv_label_set_text(d, "(内存不足)");
        lv_obj_set_style_text_color(d, lv_color_hex(COL_DIM), 0);
        lv_obj_set_style_text_font(d, s_font_small, 0);
        lv_obj_center(d);
        goto catcher;
    }

    size_t rd = fread(s_friend_pixels, 1, size, f);
    fclose(f);
    if (rd != size) {
        ESP_LOGW("menu", "friend.raw read %u/%u bytes", (unsigned)rd, (unsigned)size);
    }

    s_friend_dsc = lv_malloc(sizeof(lv_image_dsc_t));
    if (!s_friend_dsc) {
        ESP_LOGW("menu", "friend.raw dsc alloc failed");
        heap_caps_free(s_friend_pixels);
        s_friend_pixels = NULL;
        lv_obj_t *d = lv_label_create(p);
        lv_label_set_text(d, "(内存不足)");
        lv_obj_set_style_text_color(d, lv_color_hex(COL_DIM), 0);
        lv_obj_set_style_text_font(d, s_font_small, 0);
        lv_obj_center(d);
        goto catcher;
    }
    memset(s_friend_dsc, 0, sizeof(*s_friend_dsc));
    s_friend_dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
    s_friend_dsc->header.cf = LV_COLOR_FORMAT_RGB565;
    s_friend_dsc->header.w = FRIEND_RAW_W;
    s_friend_dsc->header.h = FRIEND_RAW_H;
    s_friend_dsc->header.stride = FRIEND_RAW_W * 2;
    s_friend_dsc->data = s_friend_pixels;
    s_friend_dsc->data_size = size;

    lv_obj_t *img = lv_image_create(p);
    lv_image_set_src(img, s_friend_dsc);
    lv_obj_center(img);   /* 1:1 铺满（240×320 == 屏幕） */

catcher:
    /* 按键捕获层 */
    lv_obj_t *c = lv_obj_create(p);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_event_cb(c, sub_catcher_cb, LV_EVENT_KEY, NULL);
    lv_group_add_obj(s_sub_group, c);
    s_sub_target[4] = c;

    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
}

/* ---- 碰一碰：WiFi 单向文件交换 ---- */

#define MAX_BUMP_DEVICES 6

static lv_obj_t   *s_bump_status_label = NULL;
static lv_obj_t   *s_bump_dev_labels[MAX_BUMP_DEVICES];
static lv_obj_t   *s_bump_dev_items[MAX_BUMP_DEVICES];
static lv_timer_t *s_bump_refresh_timer = NULL;
static char        s_bump_msg[64];

static void bump_refresh_devices(void)
{
    /* 无线射频关闭：不监听、不查询驱动，状态行显示「(无线已关)」并隐藏设备列表 */
    if (!wifi_discovery_radio_is_enabled()) {
        if (s_bump_status_label) lv_label_set_text(s_bump_status_label, "(无线已关)");
        for (int i = 0; i < MAX_BUMP_DEVICES; i++) {
            if (s_bump_dev_items[i]) lv_obj_add_flag(s_bump_dev_items[i], LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }

    /* 状态行 */
    if (s_bump_status_label) {
        bump_status_t st = bump_transfer_get_status();
        switch (st.state) {
        case BUMP_STATE_IDLE:        snprintf(s_bump_msg, sizeof(s_bump_msg), "%s", "就绪"); break;
        case BUMP_STATE_SENDING:     snprintf(s_bump_msg, sizeof(s_bump_msg), "发送中 -> %s", st.peer_name); break;
        case BUMP_STATE_RECEIVING:   snprintf(s_bump_msg, sizeof(s_bump_msg), "接收中..."); break;
        case BUMP_STATE_DONE_OK:     snprintf(s_bump_msg, sizeof(s_bump_msg), "%s", st.msg); break;
        case BUMP_STATE_DONE_ERR:    snprintf(s_bump_msg, sizeof(s_bump_msg), "%s", st.msg); break;
        }
        lv_label_set_text(s_bump_status_label, s_bump_msg);
    }

    /* 设备列表 */
    friend_device_t devices[16];
    int count = wifi_discovery_get_devices(devices, 16);
    if (count > MAX_BUMP_DEVICES) count = MAX_BUMP_DEVICES;

    for (int i = 0; i < MAX_BUMP_DEVICES; i++) {
        if (i < count) {
            lv_label_set_text_fmt(s_bump_dev_labels[i], "%s%s %ddBm",
                                  devices[i].name,
                                  friend_distance_name(devices[i].distance),
                                  devices[i].rssi);
            lv_obj_remove_flag(s_bump_dev_items[i], LV_OBJ_FLAG_HIDDEN);
        } else if (i == 0 && count == 0) {
            lv_label_set_text(s_bump_dev_labels[0], "(没有发现设备)");
            lv_obj_remove_flag(s_bump_dev_items[0], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_bump_dev_items[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static void bump_item_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    if (lv_event_get_code(e) != LV_EVENT_KEY) return;

    uint32_t key = lv_indev_get_key(lv_indev_active());
    if (app_handle_nav_key(key)) return;

    if (key == LV_KEY_ENTER) {
        /* 无线射频关闭：拒绝发起传输 */
        if (!wifi_discovery_radio_is_enabled()) return;
        for (int i = 0; i < MAX_BUMP_DEVICES; i++) {
            if (obj != s_bump_dev_items[i]) continue;
            if (lv_obj_has_flag(s_bump_dev_items[i], LV_OBJ_FLAG_HIDDEN)) return;

            friend_device_t devices[16];
            int count = wifi_discovery_get_devices(devices, 16);
            if (i < count) {
                esp_err_t err = bump_transfer_start_send(devices[i].name);
                if (err != ESP_OK) {
                    lv_label_set_text(s_bump_status_label, "忙碌中");
                }
            }
            break;
        }
    }
}

static void build_sub_bump(void)
{
    lv_obj_t *p = make_panel(lv_screen_active(), SUB_W, SUB_H);
    lv_obj_center(p);
    s_sub[5] = p;

    /* 标题 */
    lv_obj_t *title = lv_label_create(p);
    lv_label_set_text(title, "碰一碰");
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, s_font_big, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    /* 状态行：固定单行（超长省略号），避免换行撑高后与列表重叠 */
    s_bump_status_label = lv_label_create(p);
    lv_label_set_text(s_bump_status_label, "就绪");
    lv_obj_set_style_text_color(s_bump_status_label, lv_color_hex(COL_DIM), 0);
    lv_obj_set_style_text_font(s_bump_status_label, s_font_small, 0);
    lv_label_set_long_mode(s_bump_status_label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(s_bump_status_label, SUB_W - 12);
    lv_obj_align(s_bump_status_label, LV_ALIGN_TOP_MID, 0, SUB_TITLE_H - 8);

    /* 可滚动设备列表（起始于状态行下方，避免遮挡状态文字） */
    lv_obj_t *list = lv_obj_create(p);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, SUB_W, SUB_H - 66);
    lv_obj_align(list, LV_ALIGN_TOP_MID, 0, 66);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_layout(list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 2, 0);

    for (int i = 0; i < MAX_BUMP_DEVICES; i++) {
        lv_obj_t *it = make_item(list, "---");
        lv_obj_set_size(it, SUB_W - 8, ANIM_ITEM_H);
        lv_obj_add_event_cb(it, bump_item_cb, LV_EVENT_KEY, NULL);
        lv_group_add_obj(s_sub_group, it);
        s_bump_dev_items[i] = it;
        if (i == 0) s_sub_target[5] = it;

        /* make_item 已创建一个居中 label，直接引用它来更新文本 */
        lv_obj_t *lbl = lv_obj_get_child(it, 0);
        s_bump_dev_labels[i] = lbl;
    }

    /* 每秒刷新状态 + 设备列表 */
    s_bump_refresh_timer = lv_timer_create((lv_timer_cb_t)bump_refresh_devices, 1000, NULL);
    lv_timer_pause(s_bump_refresh_timer);

    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
}

/* ---- 设备信息（2026-09-07 从主菜单子页移入设置，改为设置内浮层面板） ---- */

static lv_obj_t *device_info_line(lv_obj_t *parent, const char *text)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_color(lbl, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(lbl, s_font_small, 0);
    lv_label_set_long_mode(lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(lbl, SUB_W - 14);
    return lbl;
}

static void device_info_panel_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_KEY) return;

    uint32_t key = lv_indev_get_key(lv_indev_active());
    if (key == LV_KEY_ESC) {
        /* 关闭面板，焦点回到设置列表的「设备信息」条目 */
        if (s_devinfo_panel) lv_obj_add_flag(s_devinfo_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_t *item = settings_item_by_type(SET_TYPE_DEVINFO);
        if (item) lv_group_focus_obj(item);
        return;  /* 吞掉 ESC，不往上传递 */
    }
}

static void build_device_info_panel(void)
{
    lv_obj_t *p = make_panel(lv_screen_active(), SUB_W, SUB_H);
    lv_obj_center(p);
    s_devinfo_panel = p;

    /* 标题 */
    lv_obj_t *title = lv_label_create(p);
    lv_label_set_text(title, "设备信息");
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, s_font_big, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    /* 信息行容器（超高时滚动） */
    lv_obj_t *box = lv_obj_create(p);
    lv_obj_remove_style_all(box);
    lv_obj_set_size(box, SUB_W, SUB_H - SUB_TITLE_H - 6);
    lv_obj_align(box, LV_ALIGN_TOP_MID, 0, SUB_TITLE_H - 4);
    lv_obj_set_scroll_dir(box, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(box, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_layout(box, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(box, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_all(box, 0, 0);
    lv_obj_set_style_pad_row(box, 2, 0);

    char line[96];

    /* 设备名（WiFi 广播名，来自 meta.json 或默认；热点 IP 固定 192.168.4.1 不显示） */
    snprintf(line, sizeof(line), "设备名: %s", wifi_discovery_get_my_name());
    device_info_line(box, line);

    /* 设备简介（手机同步设置，meta.json 的 bio 字段） */
    const char *bio = phone_sync_get_bio();
    if (bio && bio[0]) {
        snprintf(line, sizeof(line), "简介: %s", bio);
        device_info_line(box, line);
    }

    /* 芯片型号 */
    esp_chip_info_t ci;
    esp_chip_info(&ci);
    const char *model = "ESP32-x";
    switch (ci.model) {
    case CHIP_ESP32:    model = "ESP32";      break;
    case CHIP_ESP32S2:  model = "ESP32-S2";   break;
    case CHIP_ESP32S3:  model = "ESP32-S3";   break;
    case CHIP_ESP32C3:  model = "ESP32-C3";   break;
    case CHIP_ESP32C6:  model = "ESP32-C6";   break;
    default:                                  break;
    }
    snprintf(line, sizeof(line), "芯片: %s", model);
    device_info_line(box, line);

    /* 芯片修订版 + 内核数 */
    snprintf(line, sizeof(line), "版本: v%u.%u, %u核",
             ci.revision / 100, ci.revision % 100, ci.cores);
    device_info_line(box, line);

    /* 芯片唯一 ID（eFuse 出厂 MAC，每颗芯片唯一） */
    uint8_t mac[6];
    if (esp_efuse_mac_get_default(mac) == ESP_OK) {
        snprintf(line, sizeof(line), "唯一ID: %02x:%02x:%02x:%02x:%02x:%02x",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        snprintf(line, sizeof(line), "唯一ID: <读取失败>");
    }
    device_info_line(box, line);

    /* Flash / PSRAM 容量 */
    uint32_t flash_sz = 0;
    esp_flash_get_size(NULL, &flash_sz);
    snprintf(line, sizeof(line), "Flash: %uMB", (unsigned)(flash_sz >> 20));
    device_info_line(box, line);

    snprintf(line, sizeof(line), "PSRAM: %uMB",
             (unsigned)(esp_psram_get_size() >> 20));
    device_info_line(box, line);

    /* CPU 频率（编译期配置） */
    snprintf(line, sizeof(line), "频率: %dMHz", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ);
    device_info_line(box, line);

    /* 固件版本 + IDF 版本 */
    const esp_app_desc_t *desc = esp_app_get_description();
    snprintf(line, sizeof(line), "固件: %s", desc ? desc->version : "?");
    device_info_line(box, line);
    snprintf(line, sizeof(line), "IDF: %s", desc ? desc->idf_ver : "?");
    device_info_line(box, line);

    /* 内存剩余（内部 RAM / PSRAM，KB） */
    size_t free_dram  = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) >> 10;
    size_t free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM) >> 10;
    snprintf(line, sizeof(line), "RAM: %uK/%uK", (unsigned)free_dram, (unsigned)free_psram);
    device_info_line(box, line);

    /* 按键捕获层（ESC 关闭面板回设置列表） */
    lv_obj_t *c = lv_obj_create(p);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_event_cb(c, device_info_panel_cb, LV_EVENT_KEY, NULL);
    lv_group_add_obj(s_sub_group, c);
    s_devinfo_catcher = c;

    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
}

static void device_info_show(void)
{
    if (!s_devinfo_panel) return;
    lv_obj_remove_flag(s_devinfo_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_devinfo_panel);
    if (s_devinfo_catcher) lv_group_focus_obj(s_devinfo_catcher);
}

/* ---------------------------------------------------------------- */
/* 对外接口                                                            */

void menu_create(lv_obj_t *screen, const lv_font_t *font_small, const lv_font_t *font_big)
{
    LV_UNUSED(screen);
    s_font_small = font_small;
    s_font_big   = font_big;
    s_sub_group  = lv_group_create();

    build_menu();
    build_sub_anim_list();
    build_sub_storage();
    build_shutdown_panel();
    build_device_info_panel();
    build_debug_panel();
    build_battery_calib_panel();
    /* 子页全量构建。⚠️ 不能依赖 s_items 表驱动：设置页（sub 1）已改由主菜单
     * 底部按钮进入，s_items 里没有 sub_id==1 的条目，漏建会导致 s_sub[1]==NULL，
     * sub_open 传 NULL 给 lv_obj_remove_flag → LV_ASSERT_OBJ 内嵌 while(1) 死循环
     * （2026-09-07「进设置死机」根因）。 */
    build_sub_settings();
    build_sub_phone_sync();
    build_sub_friend_discovery();
    build_sub_friend_image();
    build_sub_bump();
    build_sub_user();
}

/* 上滑抽屉过渡（2026-09-08 用户需求）：播放器按 BACK 呼出菜单时菜单从
 * 屏底滑入，返回播放器时滑出。动画期间视频 cover 按菜单实际 bounds 逐帧
 * 跟随，露出的条带视频持续刷新（无定格、无闪白）。 */
#define MENU_SLIDE_MS  450

static void menu_slide_y_cb(void *var, int32_t v)
{
    lv_obj_set_y((lv_obj_t *)var, v);
    menu_video_cover_update();
}

static void menu_slide_out_done(lv_anim_t *a)
{
    LV_UNUSED(a);
    lv_obj_add_flag(s_menu, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(s_menu, 0);            /* 归位，下次呼出从屏底滑入 */
    menu_video_cover_update();
}

static void menu_slide(int32_t to, lv_anim_ready_cb_t ready)
{
    lv_anim_delete(s_menu, menu_slide_y_cb);   /* 打断旧动画：从当前位置续滑 */
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_menu);
    lv_anim_set_exec_cb(&a, menu_slide_y_cb);
    lv_anim_set_values(&a, lv_obj_get_style_y(s_menu, 0), to);
    lv_anim_set_duration(&a, MENU_SLIDE_MS);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_ready_cb(&a, ready);
    lv_anim_start(&a);
}

void menu_open(void)
{
    if (lv_obj_has_flag(s_menu, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_remove_flag(s_menu, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_menu);   /* 保证浮层在视频之上 */
        lv_obj_set_y(s_menu, EPASS_SCREEN_H);   /* 从屏底上滑入场 */
        menu_slide(0, NULL);
        menu_video_cover_update();
    } else if (lv_obj_get_style_y(s_menu, 0) != 0) {
        menu_slide(0, NULL);   /* 滑出动画被打断：从当前位置滑回 */
    }
    lv_group_focus_obj(s_items_obj[0]);
}

void menu_close(void)
{
    /* 关机确认面板开着时一并收起（catcher 从菜单组移除，防焦点泄漏） */
    if (s_shutdown_panel && !lv_obj_has_flag(s_shutdown_panel, LV_OBJ_FLAG_HIDDEN)) {
        shutdown_dismiss();
    }
    if (lv_obj_has_flag(s_menu, LV_OBJ_FLAG_HIDDEN)) return;
    menu_slide(EPASS_SCREEN_H, menu_slide_out_done);
}

void menu_video_cover_update(void)
{
    mjpeg_player_t *pl = player_get_mjpeg();
    if (!pl) return;

    /* cover = 浮层实际盖住视频的矩形。子页/存储面板全屏 → 整屏捷径；
     * 否则若菜单可见，取菜单实际 bounds（上滑动画期间 y 逐帧变化，本函数
     * 每帧跟随调用，露出的条带视频持续刷新）；静止时菜单即整屏，效果同
     * 旧二值实现。屏外部分与屏幕矩形求交剔除。 */
    for (int i = 0; i < (int)SUB_SLOTS; i++) {
        if (s_sub[i] && !lv_obj_has_flag(s_sub[i], LV_OBJ_FLAG_HIDDEN)) {
            mjpeg_player_set_cover(pl, 0, 0, EPASS_SCREEN_W, EPASS_SCREEN_H);
            return;
        }
    }
    if (s_menu && !lv_obj_has_flag(s_menu, LV_OBJ_FLAG_HIDDEN)) {
        lv_area_t a;
        lv_obj_get_coords(s_menu, &a);
        int32_t x1 = LV_MAX(a.x1, 0);
        int32_t y1 = LV_MAX(a.y1, 0);
        int32_t x2 = LV_MIN(a.x2, EPASS_SCREEN_W - 1);
        int32_t y2 = LV_MIN(a.y2, EPASS_SCREEN_H - 1);
        if (x1 > x2 || y1 > y2) {
            mjpeg_player_set_cover(pl, 0, 0, 0, 0);   /* 全在屏外（滑入/出端点） */
        } else {
            mjpeg_player_set_cover(pl, x1, y1, x2 - x1 + 1, y2 - y1 + 1);
        }
        return;
    }
    mjpeg_player_set_cover(pl, 0, 0, 0, 0);
}

void sub_open(int sub_id)
{
    if (sub_id < 0 || sub_id >= (int)SUB_SLOTS) return;
    /* 菜单上滑动画未完成时直接进子页：先终止动画并归位（子页以
     * 全屏菜单为底，半路的菜单位置会让画面错位） */
    lv_anim_delete(s_menu, menu_slide_y_cb);
    lv_obj_set_y(s_menu, 0);
    for (int i = 0; i < (int)SUB_SLOTS; i++) {
        if (s_sub[i]) lv_obj_add_flag(s_sub[i], LV_OBJ_FLAG_HIDDEN);
    }

    /* 手机同步上传后重建子页内容（动画列表 / 扩列图） */
    if (sub_id == 0) rebuild_anim_list();
    if (sub_id == 4) rebuild_sub_friend_image();
    /* 用户页进时刷新（user/bio 手机同步可即时改） */
    if (sub_id == 6) user_page_refresh();

    lv_obj_remove_flag(s_sub[sub_id], LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_sub[sub_id]);   /* 保证子页在视频之上 */
    if (s_sub_target[sub_id]) lv_group_focus_obj(s_sub_target[sub_id]);

    /* 进入手机同步页时启动 HTTP server（射频开时）+ 恢复状态刷新 */
    if (sub_id == 2) {
        if (wifi_discovery_radio_is_enabled()) phone_sync_start();
        if (s_psync_timer) lv_timer_resume(s_psync_timer);
    }
    /* 进入扩列页时恢复设备列表刷新 */
    if (sub_id == 3 && s_friend_refresh_timer) {
        lv_timer_resume(s_friend_refresh_timer);
    }
    /* 进入碰一碰页时开启接收监听（无线射频关闭时不监听） */
    if (sub_id == 5) {
        if (wifi_discovery_radio_is_enabled()) bump_transfer_start_listen();
        if (s_bump_refresh_timer) lv_timer_resume(s_bump_refresh_timer);
    }
    /* 进入设置页时无需特殊处理（存储空间已改为子页面） */
}

void sub_close(void)
{
    for (int i = 0; i < (int)SUB_SLOTS; i++) {
        if (s_sub[i]) lv_obj_add_flag(s_sub[i], LV_OBJ_FLAG_HIDDEN);
    }
    if (s_storage_panel) lv_obj_add_flag(s_storage_panel, LV_OBJ_FLAG_HIDDEN);
    if (s_devinfo_panel) lv_obj_add_flag(s_devinfo_panel, LV_OBJ_FLAG_HIDDEN);
    battery_calib_hide();   /* 校准面板可能还开着（导航离开后直接 ESC 出设置） */
    if (s_debug_panel) lv_obj_add_flag(s_debug_panel, LV_OBJ_FLAG_HIDDEN);
    shutdown_dismiss();   /* hide + catcher 出组（通常本就未打开） */

    /* 离开手机同步页：停止 HTTP server（恢复扫描在 stop 内配对） */
    if (s_psync_timer) {
        lv_timer_pause(s_psync_timer);
    }
    phone_sync_stop();
    /* 离开扩列页时暂停设备列表刷新 */
    if (s_friend_refresh_timer) {
        lv_timer_pause(s_friend_refresh_timer);
    }
    /* 离开碰一碰页时停止接收监听 */
    bump_transfer_stop_listen();
    if (s_bump_refresh_timer) {
        lv_timer_pause(s_bump_refresh_timer);
    }
}

void menu_set_current_anim(int idx)
{
    if (!s_anim_dot) return;
    if (idx < 0 || idx >= s_anim_item_count) return;
    if (idx == s_current_anim) return;

    /* 把圆点重新挂到新条目上 */
    lv_obj_set_parent(s_anim_dot, s_anim_items[idx]);
    lv_obj_align(s_anim_dot, LV_ALIGN_LEFT_MID, 10, 0);
    s_current_anim = idx;
}

void menu_mark_anims_dirty(void)
{
    s_anim_list_dirty = true;
}

void menu_mark_friend_dirty(void)
{
    s_friend_dirty = true;
}
