/*
 * app.c - 应用主控（实机版）
 *
 * 上下文：CTX_PLAYER（播放器）→ CTX_MENU（菜单浮层）→ CTX_SUB（子页）。
 * 按键经 lv_group 分发：UP/DOWN 由组导航处理；ENTER/ESC 由焦点对象回调到本文件。
 * 字体：Tiny TTF 按需渲染 —— /user/fonts 或 /sd/fonts 下任一 .ttf 优先，否则 flash 内嵌
 *       APHT.ttf 全字库（font_loader_init 填充 s_font_small/s_font_big）。
 *
 * 开机流程（白屏方案）：上电白屏，app_init() 在锁内加载字体 + 构建 UI
 * （白底背景），完成后调用 boot_anim_play(player_start) 播放开机动画并
 * 锁键；播完前主播放器在 boot 层之下起播，首帧呈现后撤 boot 层（无缝
 * 切换不闪白），解锁按键。
 */
#include "app.h"

#include "player.h"
#include "menu.h"
#include "anim_source.h"
#include "battery_source.h"
#include "font_loader.h"
#include "boot_anim.h"
#include "input/adc_keys.h"
#include "esp_lvgl_port.h"
#include "esp_log.h"

typedef enum { CTX_PLAYER, CTX_MENU, CTX_SUB } ctx_t;

static ctx_t        s_ctx          = CTX_PLAYER;
static lv_indev_t  *s_kb           = NULL;
static lv_group_t  *s_player_group = NULL;

/* 播放器中按 ENTER 直接打开扩列图（sub 4）时置位：
 * 该路径下 ESC 应回播放器而不是菜单 */
static bool s_sub_from_player = false;

/* 可变字体包装（font_loader_init 填充；须非 static） */
lv_font_t s_font_small;
lv_font_t s_font_big;

const lv_font_t *app_font_small(void) { return &s_font_small; }
const lv_font_t *app_font_big(void)   { return &s_font_big; }

static void set_focus_group(lv_group_t *g, lv_obj_t *obj)
{
    lv_indev_set_group(s_kb, g);
    lv_group_set_default(g);
    if (obj) lv_group_focus_obj(obj);
}

/* ---------------------------------------------------------------- */
/* 按键分发                                                           */

static void player_catcher_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_KEY) {
        uint32_t key = lv_indev_get_key(lv_indev_active());
        if (key == LV_KEY_ENTER) {
            /* 播放器中 ENTER：全屏打开扩列图（2026-09-07 用户定案），
             * ESC 关闭后回播放器（不经菜单） */
            s_sub_from_player = true;
            app_enter_sub(4);
            return;
        }
        app_handle_nav_key(key);
    }
}

static lv_group_t *current_context_group(void)
{
    switch (s_ctx) {
    case CTX_MENU:   return menu_group();
    case CTX_SUB:    return sub_group();
    case CTX_PLAYER: return s_player_group;
    }
    return NULL;
}

bool app_handle_nav_key(uint32_t key)
{
    if (key == LV_KEY_ESC) {
        app_handle_esc();
        return true;
    }
    if (key == LV_KEY_DOWN || key == LV_KEY_RIGHT) {
        lv_group_t *g = current_context_group();
        if (g) {
            lv_group_focus_next(g);
            lv_obj_t *f = lv_group_get_focused(g);
            if (f) lv_obj_scroll_to_view(f, LV_ANIM_ON);
        }
        return true;
    }
    if (key == LV_KEY_UP || key == LV_KEY_LEFT) {
        lv_group_t *g = current_context_group();
        if (g) {
            lv_group_focus_prev(g);
            lv_obj_t *f = lv_group_get_focused(g);
            if (f) lv_obj_scroll_to_view(f, LV_ANIM_ON);
        }
        return true;
    }
    return false;
}

void app_handle_esc(void)
{
    switch (s_ctx) {
    case CTX_PLAYER:                       /* 呼出菜单 */
        s_ctx = CTX_MENU;
        set_focus_group(menu_group(), NULL);
        menu_open();
        menu_video_cover_update();
        break;

    case CTX_MENU:                         /* 关闭菜单回播放器 */
        s_ctx = CTX_PLAYER;
        set_focus_group(s_player_group, player_get_catcher());
        menu_close();
        menu_video_cover_update();
        break;

    case CTX_SUB:                          /* 子页回菜单；扩列图自播放器打开时回播放器 */
        sub_close();
        if (s_sub_from_player) {
            s_sub_from_player = false;
            s_ctx = CTX_PLAYER;
            set_focus_group(s_player_group, player_get_catcher());
        } else {
            s_ctx = CTX_MENU;
            set_focus_group(menu_group(), NULL);
            menu_open();
        }
        menu_video_cover_update();
        break;
    }
}

void app_enter_sub(int sub_id)
{
    if (s_ctx != CTX_PLAYER) s_sub_from_player = false;  /* 菜单内进入的子页回菜单 */
    s_ctx = CTX_SUB;
    set_focus_group(sub_group(), NULL);
    sub_open(sub_id);
    menu_video_cover_update();
}

void app_select_animation(int idx)
{
    ESP_LOGI("app", "app_select_animation: idx=%d name=\"%s\"",
             idx, anim_source_get_name(idx));
    s_sub_from_player = false;   /* 保险：任何残留路径清零 */
    player_set_animation(idx);
    menu_set_current_anim(idx);  /* 更新动画列表中的蓝色指示圆点 */
    s_ctx = CTX_PLAYER;
    set_focus_group(s_player_group, player_get_catcher());
    sub_close();
    menu_close();
    menu_video_cover_update();
}

/* ---------------------------------------------------------------- */

void app_init(lv_display_t *disp)
{
    lvgl_port_lock(0);

    /* 1. 加载字体（/user/fonts → /sd/fonts 下任一 .ttf 优先，否则内嵌子集 APHT_mini.ttf）。
     *    白屏期间加载，无感。 */
    font_loader_init();

    /* 2. SD/电池等硬件 init */
    anim_source_init();
    battery_source_init();

    /* 白屏背景（用户定案：开机白屏等加载，加载完播开机动画） */
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0xFFFFFF), 0);
    /* screen 禁滚动：布局全为绝对定位；且菜单上滑动画期间菜单处于屏外，
     * scroll_to_view 会把 screen 滚走并在屏幕边缘显示 scrollbar
     * （2026-09-08 用户反馈"边上滚动条"根因，关 make_panel 不够）。 */
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    s_kb = adc_keys_get_indev();
    s_player_group = lv_group_create();

    /* 3. 构建 UI（不启动播放：开机动画播完后由 player_start() 启动） */
    player_skip_intro_fade();   /* 白屏直接切动画，无需黑屏淡出遮罩 */
    player_defer_autostart();   /* NVS 加载 + 播放启动延迟到开机动画后 */
    player_create(scr, app_font_small());
    lv_group_add_obj(s_player_group, player_get_catcher());
    lv_obj_add_event_cb(player_get_catcher(), player_catcher_cb, LV_EVENT_KEY, NULL);

    menu_create(scr, app_font_small(), app_font_big());
    menu_set_anim_select_cb(app_select_animation);

    s_ctx = CTX_PLAYER;
    set_focus_group(s_player_group, player_get_catcher());

    lvgl_port_unlock();

    /* 4. 加载完成后播放开机动画（内部自管锁）。播完前主播放器在 boot 层
     *    之下先起播，首帧呈现后才撤 boot 层 —— 切换无缝，不闪白。 */
    boot_anim_play(player_start);

    ESP_LOGI("app", "app ready, font source: %s", font_loader_source());
}
