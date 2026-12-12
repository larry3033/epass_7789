/*
 * ADC 按键驱动（单 ADC 引脚分压，4 键）
 *
 * 电路：68K 上拉到 3.3V，4 键分别经 10/20/30/40K 下拉到地。
 *   10K=返回(≈525)  20K=确认(≈931)  30K=下(≈1253)  40K=上(≈1516)  无按键(≈4095)
 *   （数值为 12bit 原始读数；2026-08-29 实机确认按键顺序相反，按倒序映射）
 *
 * 采样任务持续采样 + 去抖，产出的按键事件经 LVGL KEYPAD indev 分发
 * （UP/DOWN/ENTER/ESC → LV_KEY_*），由应用层 app_handle_nav_key() 统一处理。
 */
#pragma once

#include "esp_err.h"
#include "lvgl.h"
#include "esp_adc/adc_oneshot.h"

typedef enum {
    EPASS_KEY_NONE = 0,
    EPASS_KEY_UP,
    EPASS_KEY_DOWN,
    EPASS_KEY_ENTER,
    EPASS_KEY_BACK,
} epass_key_t;

/**
 * @brief 初始化 ADC 采样任务 + 注册 LVGL KEYPAD indev
 */
esp_err_t adc_keys_init(void);

/**
 * @brief 获取按键 KEYPAD indev（app 层用它绑到当前上下文 group）
 */
lv_indev_t *adc_keys_get_indev(void);

/**
 * @brief 获取 ADC1 单元句柄（供电池等模块共用同一 ADC 单元）
 */
adc_oneshot_unit_handle_t adc_keys_get_unit(void);

/**
 * @brief 锁定/解锁按键（开机动画期间锁死，加载完成后解锁）
 *
 * 锁定时 indev 恒报 RELEASED，任何物理按键都被吞掉（含锁存的事件）。
 */
void adc_keys_set_locked(bool lock);

/**
 * @brief 查询按键是否处于锁定状态
 */
bool adc_keys_is_locked(void);

/**
 * @brief 查询当前去抖后的物理键（不经 LVGL 分发，锁定状态也有效）。
 *
 * boot 动画 loop 驻留期间轮询用：intro 播完后按任意物理键离开 boot。
 */
epass_key_t adc_keys_get_stable_key(void);
