/*
 * friend_overlay.c - 扩列指示器实现
 *
 * 两种样式：
 *   - 圆点：屏幕顶部中央 20px 实心圆，带光晕
 *   - 箭头：屏幕顶部中央小三角 ▼
 *
 * 检测到设备 → set_active(true) 显示；无设备 → set_active(false) 隐藏。
 * 颜色通过 set_color() 可配置。
 */
#include "friend_overlay.h"

#include "ui/screen.h"

static lv_obj_t *s_screen = NULL;
static bool      s_active = false;
static friend_indicator_style_t s_style = FRIEND_INDICATOR_DOT;
static friend_indicator_color_t s_color = FRIEND_COLOR_GREEN;

static lv_obj_t *s_dot   = NULL;
static lv_obj_t *s_arrow = NULL;

/* ---- 颜色表 ---- */

static lv_color_t color_val(friend_indicator_color_t c)
{
    switch (c) {
    case FRIEND_COLOR_GREEN:  return lv_color_hex(0x00FF66);
    case FRIEND_COLOR_RED:    return lv_color_hex(0xFF3333);
    case FRIEND_COLOR_BLUE:   return lv_color_hex(0x3399FF);
    case FRIEND_COLOR_ORANGE: return lv_color_hex(0xFF9900);
    case FRIEND_COLOR_WHITE:  return lv_color_hex(0xFFFFFF);
    case FRIEND_COLOR_CYAN:   return lv_color_hex(0x00FFFF);
    default:                  return lv_color_hex(0x00FF66);
    }
}

static void apply_color(void)
{
    if (!s_screen) return;
    lv_color_t c = color_val(s_color);

    /* dot: bg + shadow 跟随颜色（白色边框不变） */
    if (s_dot) {
        lv_obj_set_style_bg_color(s_dot, c, 0);
        lv_obj_set_style_shadow_color(s_dot, c, 0);
    }

    /* arrow: text + shadow 跟随颜色 */
    if (s_arrow) {
        lv_obj_t *lbl = lv_obj_get_child(s_arrow, 0);
        if (lbl) {
            lv_obj_set_style_text_color(lbl, c, 0);
        }
        lv_obj_set_style_shadow_color(s_arrow, c, 0);
    }
}

/* ---- 显隐控制 ---- */

static void show_one(lv_obj_t *obj)
{
    if (s_dot   && s_dot   != obj) lv_obj_add_flag(s_dot,   LV_OBJ_FLAG_HIDDEN);
    if (s_arrow && s_arrow != obj) lv_obj_add_flag(s_arrow, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(obj);
}

static void hide_all(void)
{
    if (s_dot)   lv_obj_add_flag(s_dot,   LV_OBJ_FLAG_HIDDEN);
    if (s_arrow) lv_obj_add_flag(s_arrow, LV_OBJ_FLAG_HIDDEN);
}

/* ---- 圆点：屏幕顶部中央 20px ---- */

static void dot_create(lv_obj_t *screen)
{
    s_dot = lv_obj_create(screen);
    lv_obj_remove_style_all(s_dot);
    lv_obj_set_size(s_dot, 20, 20);
    lv_obj_align(s_dot, LV_ALIGN_TOP_MID, 0, 2);
    lv_obj_set_style_radius(s_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(s_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_dot, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_width(s_dot, 2, 0);
    lv_obj_set_style_border_opa(s_dot, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(s_dot, 10, 0);
    lv_obj_set_style_shadow_opa(s_dot, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_dot, LV_OBJ_FLAG_HIDDEN);
}

/* ---- 箭头：屏幕顶部中央 ▼ ---- */

static void arrow_create(lv_obj_t *screen)
{
    s_arrow = lv_obj_create(screen);
    lv_obj_remove_style_all(s_arrow);
    lv_obj_set_size(s_arrow, 24, 14);
    lv_obj_align(s_arrow, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_set_style_bg_opa(s_arrow, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_arrow, 0, 0);

    lv_obj_t *lbl = lv_label_create(s_arrow);
    lv_label_set_text(lbl, LV_SYMBOL_DOWN);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
    lv_obj_center(lbl);

    lv_obj_set_style_shadow_width(s_arrow, 10, 0);
    lv_obj_set_style_shadow_opa(s_arrow, LV_OPA_COVER, 0);
    lv_obj_add_flag(s_arrow, LV_OBJ_FLAG_HIDDEN);
}

/* ---- 公开 API ---- */

void friend_overlay_create(lv_obj_t *screen)
{
    s_screen = screen;
    dot_create(screen);
    arrow_create(screen);
    apply_color();
}

void friend_overlay_set_style(friend_indicator_style_t style)
{
    if (style >= FRIEND_INDICATOR_COUNT) return;
    s_style = style;
    if (s_active) {
        hide_all();
        if (style == FRIEND_INDICATOR_DOT) {
            show_one(s_dot);
        } else {
            show_one(s_arrow);
        }
    }
}

void friend_overlay_set_color(friend_indicator_color_t c)
{
    if (c >= FRIEND_COLOR_COUNT) return;
    s_color = c;
    apply_color();
}

void friend_overlay_set_active(bool active)
{
    if (active == s_active) return;
    s_active = active;

    if (active) {
        if (s_style == FRIEND_INDICATOR_DOT) {
            show_one(s_dot);
        } else {
            show_one(s_arrow);
        }
    } else {
        hide_all();
    }
}

bool friend_overlay_is_active(void)
{
    return s_active;
}

friend_indicator_style_t friend_overlay_get_style(void)
{
    return s_style;
}

friend_indicator_color_t friend_overlay_get_color(void)
{
    return s_color;
}

const char *friend_indicator_style_name(friend_indicator_style_t s)
{
    switch (s) {
    case FRIEND_INDICATOR_DOT:   return "圆点";
    case FRIEND_INDICATOR_ARROW: return "箭头";
    default:                     return "?";
    }
}

const char *friend_indicator_color_name(friend_indicator_color_t c)
{
    switch (c) {
    case FRIEND_COLOR_GREEN:  return "绿色";
    case FRIEND_COLOR_RED:    return "红色";
    case FRIEND_COLOR_BLUE:   return "蓝色";
    case FRIEND_COLOR_ORANGE: return "橙色";
    case FRIEND_COLOR_WHITE:  return "白色";
    case FRIEND_COLOR_CYAN:   return "青色";
    default:                  return "?";
    }
}
