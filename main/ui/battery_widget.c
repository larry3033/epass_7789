/*
 * battery_widget.c - 电池状态图标（canvas 自绘电池）
 *
 * 2026-08-30 布局更新（TP4057 + ADC 直测真实电压）：
 *   - 未充电：全白色电池图标（壳+填充均白色）
 *   - 充电中/已充满：绿色填充 + 电池左侧状态符号
 *     （"+" = 充电中，">=" = 已充满）
 *   - 删除原充电动画（脉冲/文字提示），充电状态由 TP4057 CHRG/STB 引脚给出
 *   - 电量按真实电压换算：3.4~4.2V 线性映射 0~100%
 * lv_timer 每 500ms 刷新一次，电压来自 battery_source（4 次采样均值）。
 */
#include "battery_widget.h"
#include "battery_source.h"
#include <stdbool.h>

#define CV_W 24
#define CV_H 14
#define REFRESH_MS 500

#define COL_WHITE   0xFFFFFF
#define COL_GREEN   0x00E676
#define COL_BG      0x000000

static lv_obj_t   *s_canvas = NULL;
static lv_color_t *s_buf    = NULL;
static lv_timer_t *s_timer  = NULL;

static void px(int x, int y, uint32_t c)
{
    if (x < 0 || y < 0 || x >= CV_W || y >= CV_H) return;
    lv_canvas_set_px(s_canvas, x, y, lv_color_hex(c), LV_OPA_COVER);
}

static void fill_rect(int x0, int y0, int x1, int y1, uint32_t c)
{
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) px(x, y, c);
}

static void border_rect(int x0, int y0, int x1, int y1, uint32_t c)
{
    for (int x = x0; x <= x1; x++) { px(x, y0, c); px(x, y1, c); }
    for (int y = y0; y <= y1; y++) { px(x0, y, c); px(x1, y, c); }
}

/* 状态符号（在电池图标左上角覆盖绘制）：
 * 充电中 "+"（十字），已充满 "><"（一个实心小方块表示"已到顶"）。
 * 符号颜色与填充同色，绘制在电池壳内部（x 2-17 区域），不外扩。 */
static void draw_symbol(charge_state_t st, uint32_t col)
{
    if (st == CHARGE_CHARGING) {
        /* "+"：横 5 竖 5，居中在 (9, 4) */
        fill_rect(7, 4, 11, 4, col);    /* 横 */
        fill_rect(9, 2, 9, 6, col);     /* 竖 */
    } else if (st == CHARGE_FULL) {
        /* "满" 符号：双竖线 (2 条 2px 宽)，表示已到顶 */
        fill_rect(7, 2, 8, 7, col);
        fill_rect(10, 2, 11, 7, col);
    }
}

static void battery_redraw(void)
{
    int mv = battery_source_get_voltage_mv();
    charge_state_t st = battery_source_get_charge_state();

    /* 真实电压转百分比：3.4~4.2V 线性（TP4057 4.2V 满充截止） */
    int pct = (mv - 3400) * 100 / (4200 - 3400);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;

    uint32_t fill_col = (st == CHARGE_NONE) ? COL_WHITE : COL_GREEN;
    uint32_t shell_col = (st == CHARGE_NONE) ? COL_WHITE : COL_WHITE;

    lv_canvas_fill_bg(s_canvas, lv_color_hex(COL_BG), LV_OPA_COVER);
    /* 电池壳（白色描边恒定）+ 正极小头 */
    border_rect(0, 0, 19, 9, shell_col);
    fill_rect(20, 3, 21, 6, shell_col);

    /* 电量填充（0% 时无填充） */
    int fw = (18 * pct) / 100;
    if (fw > 0) fill_rect(1, 2, fw, 7, fill_col);

    /* 充电状态符号（充电中 "+"/充满 双竖线，画在填充层之上） */
    if (st != CHARGE_NONE) {
        draw_symbol(st, (st == CHARGE_CHARGING) ? COL_WHITE : COL_GREEN);
    }

    lv_obj_invalidate(s_canvas);
}

static void battery_timer_cb(lv_timer_t *t)
{
    LV_UNUSED(t);
    battery_redraw();
}

void battery_widget_create(lv_obj_t *parent, const lv_font_t *font)
{
    LV_UNUSED(font);   /* 无文字部分，字体参数保留接口兼容 */
    s_buf = (lv_color_t *)lv_malloc(CV_W * CV_H * sizeof(lv_color_t));
    if (!s_buf) return;

    s_canvas = lv_canvas_create(parent);
    lv_canvas_set_buffer(s_canvas, s_buf, CV_W, CV_H, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_size(s_canvas, CV_W, CV_H);
    lv_obj_align(s_canvas, LV_ALIGN_TOP_RIGHT, -4, 1);

    battery_redraw();
    s_timer = lv_timer_create(battery_timer_cb, REFRESH_MS, NULL);
}
