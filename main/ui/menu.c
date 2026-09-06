/*
 * menu.c - 菜单浮层 + 子页面
 *
 * 菜单为全屏不透明浮层（盖住视频），黑底、白字、暗红高亮焦点项。
 * 头部右侧有电池图标（canvas 自绘）。子页一律在全屏菜单之上打开，
 * 故菜单/子页可见期间视频完全隐藏（配合 mjpeg cover 机制零重绘）。
 * 子页：0=动画列表（可切换播放器动画），1=设置，3=扩列，4=扩列图，5=碰一碰，6=设备信息。
 */
#include "menu.h"

#include "app.h"
#include "player.h"
#include "video/mjpeg_player.h"
#include "anim_source.h"
#include "battery_widget.h"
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
#include "friend_overlay.h"
#include "settings_store.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_psram.h"
#include "esp_mac.h"
#include "esp_app_desc.h"

#define MENU_W    EPASS_SCREEN_W  /* 全屏菜单：整屏不透明盖住视频，导航时无需维持视频刷新 */
#define MENU_HEADER_H 26
#define ITEM_H    36
#define PANEL_PAD 6

#define COL_BG     0x000000
#define COL_BORDER 0x444444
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

static const menu_item_t s_items[] = {
    { "动画列表", 0 },
    { "设置",     1 },
    { "手机同步", 2 },
    { "扩列",     3 },
    { "扩列图",   4 },
    { "碰一碰",   5 },
    { "设备信息", 6 },
};
#define ITEM_COUNT (sizeof(s_items) / sizeof(s_items[0]))

static lv_obj_t   *s_menu        = NULL;
static lv_obj_t   *s_items_obj[ITEM_COUNT];
static lv_group_t *s_menu_group  = NULL;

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
static void build_sub_placeholder(int id, const char *title);
static void build_sub_friend_image(void);
static void build_sub_device_info(void);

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
    return p;
}

static lv_obj_t *make_item(lv_obj_t *parent, const char *text)
{
    lv_obj_t *it = lv_obj_create(parent);
    lv_obj_remove_style_all(it);
    lv_obj_set_size(it, MENU_W - 2 * PANEL_PAD, ITEM_H);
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

static void build_menu(void)
{
    /* 全屏菜单（2026-08-11）：整屏不透明盖住视频。所有子页在它之上打开，
     * 导航/子页切换期间视频完全隐藏 → 即使刷新掉帧用户也看不到；配合 mjpeg
     * cover 机制（cover=整屏），present 定时器每帧零 invalidate，视频完全不重绘。 */
    s_menu = make_panel(lv_screen_active(), MENU_W, EPASS_SCREEN_H);
    lv_obj_set_pos(s_menu, 0, 0);
    lv_obj_set_style_radius(s_menu, 0, 0);   /* 全屏无圆角 */

    /* 头部：右侧电池图标 */
    lv_obj_t *header = lv_obj_create(s_menu);
    lv_obj_remove_style_all(header);
    lv_obj_set_size(header, MENU_W, MENU_HEADER_H);
    lv_obj_align(header, LV_ALIGN_TOP_LEFT, 0, 0);
    battery_widget_create(header, s_font_small);

    /* 列表区（flex 纵向排列菜单项） */
    lv_obj_t *list = lv_obj_create(s_menu);
    lv_obj_remove_style_all(list);
    lv_obj_set_size(list, MENU_W, EPASS_SCREEN_H - MENU_HEADER_H);
    lv_obj_align(list, LV_ALIGN_TOP_LEFT, 0, MENU_HEADER_H);
    lv_obj_set_layout(list, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_all(list, PANEL_PAD, 0);
    lv_obj_set_style_pad_row(list, 2, 0);

    s_menu_group = lv_group_create();
    for (int i = 0; i < (int)ITEM_COUNT; i++) {
        s_items_obj[i] = make_item(list, s_items[i].name);
        lv_group_add_obj(s_menu_group, s_items_obj[i]);
        lv_obj_add_event_cb(s_items_obj[i], menu_item_cb, LV_EVENT_KEY, NULL);
    }

    lv_obj_add_flag(s_menu, LV_OBJ_FLAG_HIDDEN);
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

static void build_sub_placeholder(int id, const char *title)
{
    lv_obj_t *p = make_panel(lv_screen_active(), 220, 200);
    lv_obj_center(p);
    s_sub[id] = p;

    lv_obj_t *t = lv_label_create(p);
    lv_label_set_text(t, title);
    lv_obj_set_style_text_color(t, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(t, s_font_big, 0);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 12);

    lv_obj_t *d = lv_label_create(p);
    lv_label_set_text(d, "（开发中）");
    lv_obj_set_style_text_color(d, lv_color_hex(COL_DIM), 0);
    lv_obj_set_style_text_font(d, s_font_small, 0);
    lv_obj_center(d);

    /* 占位页按键捕获层 */
    lv_obj_t *c = lv_obj_create(p);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_event_cb(c, sub_catcher_cb, LV_EVENT_KEY, NULL);
    lv_group_add_obj(s_sub_group, c);
    s_sub_target[id] = c;

    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
}

/* ---- 设置子页面：亮度 / 存储空间 / 调试开关 ---- */

typedef enum {
    SET_TYPE_BRIGHTNESS, /* 打开调光子页（UP/DOWN 连续调 1-100%） */
    SET_TYPE_ACTION,     /* 按 ENTER 触发动作（如刷新存储空间） */
    SET_TYPE_TOGGLE,     /* 开关（调试项，状态源 player_dbg） */
    SET_TYPE_RF,         /* 无线射频开关：状态源 wifi_discovery_radio_is_enabled */
} settings_item_type_t;

typedef struct {
    const char        *label;
    settings_item_type_t type;
    player_dbg_item_t dbg_item;    /* SET_TYPE_TOGGLE */
} settings_item_def_t;

static settings_item_def_t s_settings_defs[] = {
    { "亮度",        SET_TYPE_BRIGHTNESS, .dbg_item = 0 },
    { "无线",        SET_TYPE_RF,         .dbg_item = 0 },
    { "存储空间",    SET_TYPE_ACTION,     .dbg_item = 0 },
    { "启动信息监控", SET_TYPE_TOGGLE, .dbg_item = PLAYER_DBG_PERF_MONITOR },
    { "显示动画名",  SET_TYPE_TOGGLE, .dbg_item = PLAYER_DBG_ANIM_NAME },
    { "显示内存占用", SET_TYPE_TOGGLE, .dbg_item = PLAYER_DBG_MEMORY },
};
#define SETTINGS_ITEM_COUNT (sizeof(s_settings_defs) / sizeof(s_settings_defs[0]))

static lv_obj_t *s_settings_items[SETTINGS_ITEM_COUNT];
static lv_obj_t *s_storage_panel = NULL;   /* 存储空间子页面 */
static lv_obj_t *s_storage_labels[3];      /* SD总量/可用, Flash分区 */

/* ---- 调光子页面状态 ---- */
static uint8_t    s_brightness_pct = 100;      /* 当前亮度 1-100 */
static lv_obj_t  *s_brightness_panel = NULL;   /* 调光面板 */
static lv_obj_t  *s_brightness_catcher = NULL; /* 面板按键捕获 */
static lv_obj_t  *s_brightness_pct_label = NULL;
static lv_obj_t  *s_brightness_bar = NULL;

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
            snprintf(buf, sizeof(buf), "%s %s", on ? "√" : " ", def->label);
            break;
        }
        case SET_TYPE_BRIGHTNESS:
            snprintf(buf, sizeof(buf), "%s %u%%", def->label,
                     (unsigned)s_brightness_pct);
            break;
        case SET_TYPE_RF: {
            bool on = wifi_discovery_radio_is_enabled();
            snprintf(buf, sizeof(buf), "%s %s", on ? "√" : " ", def->label);
            break;
        }
        case SET_TYPE_ACTION:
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

/* ---- 调光子页面：UP/DOWN 连续调节 1-100%，ENTER/ESC 确认退出 ---- */

static void brightness_update_ui(void)
{
    if (s_brightness_pct_label) {
        lv_label_set_text_fmt(s_brightness_pct_label, "%u%%", (unsigned)s_brightness_pct);
    }
    if (s_brightness_bar) {
        lv_bar_set_value(s_brightness_bar, (int)s_brightness_pct, LV_ANIM_OFF);
    }
}

/* 步进自适应：低亮度更精细（大范围调光的关键），高亮度大步快调 */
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

    brightness_update_ui();
    if (s_settings_items[0]) settings_update_label(s_settings_items[0]);  /* 同步设置列表行 */
}

static void brightness_panel_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_KEY) return;

    uint32_t key = lv_indev_get_key(lv_indev_active());
    if (key == LV_KEY_UP) {
        brightness_adjust(1);
        return;
    }
    if (key == LV_KEY_DOWN) {
        brightness_adjust(-1);
        return;
    }
    if (key == LV_KEY_ENTER || key == LV_KEY_ESC) {
        /* 确认/返回：关面板，焦点回到设置列表（亮度已实时持久化） */
        if (s_brightness_panel) lv_obj_add_flag(s_brightness_panel, LV_OBJ_FLAG_HIDDEN);
        if (s_settings_items[0]) lv_group_focus_obj(s_settings_items[0]);
        return;  /* 吞掉按键，不往上传递 */
    }
}

static void build_sub_brightness(void)
{
    /* 面板容器（与存储空间子页同风格） */
    s_brightness_panel = make_panel(lv_screen_active(), SUB_W, 180);
    lv_obj_center(s_brightness_panel);

    /* 标题 */
    lv_obj_t *title = lv_label_create(s_brightness_panel);
    lv_label_set_text(title, "亮度");
    lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(title, s_font_big, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 10);

    /* 当前亮度百分比（大号） */
    s_brightness_pct_label = lv_label_create(s_brightness_panel);
    lv_obj_set_style_text_color(s_brightness_pct_label, lv_color_hex(COL_TEXT), 0);
    lv_obj_set_style_text_font(s_brightness_pct_label, s_font_big, 0);
    lv_obj_align(s_brightness_pct_label, LV_ALIGN_TOP_MID, 0, 58);

    /* 亮度条 */
    s_brightness_bar = lv_bar_create(s_brightness_panel);
    lv_obj_remove_style_all(s_brightness_bar);
    lv_obj_set_size(s_brightness_bar, SUB_W - 24, 8);
    lv_obj_align(s_brightness_bar, LV_ALIGN_TOP_MID, 0, 110);
    lv_obj_set_style_bg_color(s_brightness_bar, lv_color_hex(COL_BORDER), 0);
    lv_obj_set_style_bg_opa(s_brightness_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_brightness_bar, 4, 0);
    lv_obj_set_style_bg_color(s_brightness_bar, lv_color_hex(COL_HI), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(s_brightness_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_brightness_bar, 4, LV_PART_INDICATOR);
    lv_bar_set_range(s_brightness_bar, 1, 100);

    /* 按键捕获 */
    lv_obj_t *c = lv_obj_create(s_brightness_panel);
    lv_obj_remove_style_all(c);
    lv_obj_set_size(c, LV_PCT(100), LV_PCT(100));
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_add_event_cb(c, brightness_panel_cb, LV_EVENT_KEY, NULL);
    lv_group_add_obj(s_sub_group, c);
    s_brightness_catcher = c;

    lv_obj_add_flag(s_brightness_panel, LV_OBJ_FLAG_HIDDEN);
}

static void brightness_show(void)
{
    if (!s_brightness_panel) return;
    brightness_update_ui();
    lv_obj_remove_flag(s_brightness_panel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_brightness_panel);
    if (s_brightness_catcher) lv_group_focus_obj(s_brightness_catcher);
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
            player_dbg_toggle(def->dbg_item);
            settings_update_label(obj);
            /* 持久化调试开关 */
            switch (def->dbg_item) {
            case PLAYER_DBG_PERF_MONITOR:
                settings_save_dbg_perf(player_dbg_is_on(def->dbg_item)); break;
            case PLAYER_DBG_ANIM_NAME:
                settings_save_dbg_anim(player_dbg_is_on(def->dbg_item)); break;
            case PLAYER_DBG_MEMORY:
                settings_save_dbg_mem(player_dbg_is_on(def->dbg_item)); break;
            default: break;
            }
            break;
        case SET_TYPE_BRIGHTNESS:
            /* 打开调光子页面 */
            brightness_show();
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
        case SET_TYPE_ACTION:
            storage_show();
            break;
        }
    }
}

static void build_sub_settings(void)
{
    /* 从 NVS 恢复亮度百分比（默认 100%，旧版档位索引自动迁移） */
    s_brightness_pct = (uint8_t)settings_load_brightness_pct(100);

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

    /* 应用当前亮度到硬件（使用 NVS 恢复的值） */
    st7789_set_brightness(s_brightness_pct);

    lv_obj_add_flag(p, LV_OBJ_FLAG_HIDDEN);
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

/* ---- 扩列图：加载 /sd/friend.raw 全尺寸显示 ---- */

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

    /* 加载 raw 图片 */
    FILE *f = fopen("/sd/friend.raw", "rb");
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

/* ---- 设备信息 ---- */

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

static void build_sub_device_info(void)
{
    lv_obj_t *p = make_panel(lv_screen_active(), SUB_W, SUB_H);
    lv_obj_center(p);
    s_sub[6] = p;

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

    /* 设备名（WiFi 广播名，来自 /sd/meta.json 或默认；热点 IP 固定 192.168.4.1 不显示） */
    snprintf(line, sizeof(line), "设备名: %s", wifi_discovery_get_my_name());
    device_info_line(box, line);

    /* 设备简介（手机同步设置，/sd/meta.json 的 bio 字段） */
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
    build_sub_brightness();
    for (int i = 0; i < (int)ITEM_COUNT; i++) {
        if (s_items[i].sub_id == 1) {
            build_sub_settings();
        } else if (s_items[i].sub_id == 2) {
            build_sub_phone_sync();
        } else if (s_items[i].sub_id == 3) {
            build_sub_friend_discovery();
        } else if (s_items[i].sub_id == 4) {
            build_sub_friend_image();
        } else if (s_items[i].sub_id == 5) {
            build_sub_bump();
        } else if (s_items[i].sub_id == 6) {
            build_sub_device_info();
        } else if (s_items[i].sub_id > 0) {
            build_sub_placeholder(s_items[i].sub_id, s_items[i].name);
        }
    }
}

void menu_open(void)
{
    lv_obj_remove_flag(s_menu, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_menu);   /* 保证浮层在视频之上 */
    lv_group_focus_obj(s_items_obj[0]);
}

void menu_close(void)
{
    lv_obj_add_flag(s_menu, LV_OBJ_FLAG_HIDDEN);
}

void menu_video_cover_update(void)
{
    mjpeg_player_t *pl = player_get_mjpeg();
    if (!pl) return;

    /* 全屏菜单：菜单或子页任一可见，整屏都被不透明浮层盖住（子页/存储面板都是
     * 全屏菜单的子集）→ 视频完全隐藏，cover=整屏，present 定时器可见条为空。
     * 若子页本身将来改非全屏，这里应改为取"盖住视频的最大不透明区域"（见旧实现）。 */
    bool covered = false;
    if (s_menu && !lv_obj_has_flag(s_menu, LV_OBJ_FLAG_HIDDEN)) covered = true;
    for (int i = 0; i < (int)SUB_SLOTS && !covered; i++) {
        if (s_sub[i] && !lv_obj_has_flag(s_sub[i], LV_OBJ_FLAG_HIDDEN)) covered = true;
    }

    if (covered) {
        mjpeg_player_set_cover(pl, 0, 0, EPASS_SCREEN_W, EPASS_SCREEN_H);
    } else {
        mjpeg_player_set_cover(pl, 0, 0, 0, 0);
    }
}

void sub_open(int sub_id)
{
    if (sub_id < 0 || sub_id >= (int)SUB_SLOTS) return;
    for (int i = 0; i < (int)SUB_SLOTS; i++) {
        if (s_sub[i]) lv_obj_add_flag(s_sub[i], LV_OBJ_FLAG_HIDDEN);
    }

    /* 手机同步上传后重建子页内容（动画列表 / 扩列图） */
    if (sub_id == 0) rebuild_anim_list();
    if (sub_id == 4) rebuild_sub_friend_image();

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
    if (s_brightness_panel) lv_obj_add_flag(s_brightness_panel, LV_OBJ_FLAG_HIDDEN);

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
