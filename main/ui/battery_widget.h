/*
 * 电池状态图标（canvas 自绘电池）
 *
 * 2026-08-30 布局更新：充电状态由 TP4057 CHRG/STB 引脚给出。
 * 未充电 = 全白色图标；充电中/已充满 = 绿色填充 + 状态符号。
 */
#pragma once

#include "lvgl.h"

void battery_widget_create(lv_obj_t *parent, const lv_font_t *font);
