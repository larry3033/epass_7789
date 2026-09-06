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

/**
 * @brief 初始化 WS2812 灯链（led_strip RMT，单通道 12 颗）
 *
 * 初始化后点亮测试图案（红/绿/蓝循环，约 25% 亮度），验证数据链路。
 */
void ambient_led_init(void);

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
