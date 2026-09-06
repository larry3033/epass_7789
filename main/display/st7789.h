/*
 * ST7789 240x320 SPI LCD panel driver header（换屏：NV3007 → ST7789）
 *
 * 初始化序列来源：工程根目录 TFT.c（厂商参考代码，BOE3.2 + ST7789）。
 * 引脚（2026-08-29 换屏定案）：IO38=RST, IO39=SDA(MOSI), IO40=SCL(SCK),
 * IO41=CS, IO42=DC；背光 = IO2（高电平点亮，LEDC PWM 调光）。
 */
#pragma once

#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_dev.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ST7789 分辨率（240x320，无列/行偏移） */
#define ST7789_H_RES          240
#define ST7789_V_RES          320
#define ST7789_COLUMN_OFFSET  0
#define ST7789_LINE_OFFSET    0

/* 显示引脚（换屏后） */
#define PIN_LCD_SCK   40   /* SCL */
#define PIN_LCD_MOSI  39   /* SDA */
#define PIN_LCD_CS    41
#define PIN_LCD_DC    42
#define PIN_LCD_RST   38
#define PIN_LCD_BL    2    /* 背光，高电平点亮 */

/* LVGL 缓冲行数（全屏双缓冲，分配在 PSRAM 中） */
#define ST7789_BUFFER_LINES   ST7789_V_RES   /* 320 行，单帧 flush */

/**
 * @brief 初始化 SPI 总线、面板 IO、ST7789 面板（含厂商初始化序列）和背光 PWM
 *
 * @return 面板句柄
 */
esp_lcd_panel_handle_t st7789_init(void);

/**
 * @brief 获取面板 IO 句柄（esp_lvgl_port 添加显示时需要）
 */
esp_lcd_panel_io_handle_t st7789_get_io(void);

/**
 * @brief 设置背光亮度（LEDC PWM）
 *
 * @param percent  0-100（0=最暗/关，100=最亮）
 */
void st7789_set_brightness(uint8_t percent);

/**
 * @brief 获取当前背光亮度百分比
 */
uint8_t st7789_get_brightness(void);

#ifdef __cplusplus
}
#endif
