/*
 * WS2812 氛围灯驱动 header（换屏新增）
 *
 * 硬件（2026-08-30 布局更新）：仅 IO17 一路挂 12 颗 WS2812
 * （IO16 改作 TP4057 STB 充电状态脚，见 battery_source），
 * 逻辑编号 idx 0-11。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AMBIENT_LED_COUNT     12     /* 总颗数（单通道） */
#define AMBIENT_LED_GPIO      17     /* WS2812 数据线 */

/* 氛围灯模式（主菜单 RGB 行控制，NVS 持久化） */
typedef enum {
    AMBIENT_MODE_OFF = 0,    /* 关闭（全灭） */
    AMBIENT_MODE_SOLID,      /* 常亮（静态彩虹） */
    AMBIENT_MODE_BREATH,     /* 呼吸（彩虹 × 3s 正弦） */
    AMBIENT_MODE_BLINK,      /* 闪烁（1Hz） */
} ambient_mode_t;

#define AMBIENT_MODE_COUNT 4

/**
 * @brief 初始化 WS2812 灯链（led_strip RMT，单通道 12 颗）
 *
 * 初始化后不点亮（2026-09-07 测试图案移除，改为菜单 RGB 控制）。
 */
void ambient_led_init(void);

/**
 * @brief 设置氛围灯模式 + 亮度（立即生效并启停动画定时器）
 *
 * @param mode  关闭/常亮/呼吸/闪烁
 * @param pct   0-100（0 等效关闭）
 */
void ambient_led_set_config(ambient_mode_t mode, uint8_t pct);
ambient_mode_t ambient_led_get_mode(void);
uint8_t       ambient_led_get_brightness(void);

/**
 * @brief 设置单颗灯颜色（需随后调用 ambient_led_refresh 生效）
 *
 * @param idx  0-11
 * @param r/g/b  0-255
 */
void ambient_led_set(uint8_t idx, uint8_t r, uint8_t g, uint8_t b);

/**
 * @brief 批量设置后刷新输出（同时刷新两路）
 */
void ambient_led_refresh(void);

/**
 * @brief 全灭（刷新输出）
 */
void ambient_led_all_off(void);

#ifdef __cplusplus
}
#endif
