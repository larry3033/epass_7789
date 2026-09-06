/*
 * NV3007 142x428 SPI LCD panel driver header
 */
#pragma once

#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_dev.h"

#ifdef __cplusplus
extern "C" {
#endif

/* NV3007 逻辑分辨率与列偏移（物理面板 154x428，逻辑使用 142x428，X 偏移 12） */
#define NV3007_H_RES          142
#define NV3007_V_RES          428
#define NV3007_COLUMN_OFFSET  14   /* 翻转后偏移微调：12→右侧2px，10→变大，18→过冲，14→试 */

/* 显示引脚（2026-08-07 重分配）：MOSI=38, SCK=39, DC=40, RST=41, CS=42, BLK=3 */
#define PIN_LCD_SCK   39
#define PIN_LCD_MOSI  38
#define PIN_LCD_CS    42
#define PIN_LCD_DC    40
#define PIN_LCD_RST   41
#define PIN_LCD_BL    3

/* LVGL 缓冲行数（全屏双缓冲，分配在 PSRAM 中） */
#define NV3007_BUFFER_LINES   NV3007_V_RES   /* 428 行，单帧 flush */

/**
 * @brief 创建 NV3007 面板句柄（自定义 esp_lcd 面板驱动，接口风格同 esp_lcd_new_panel_st7789）
 *
 * @param[in]  io                由 esp_lcd_new_panel_io_spi 创建的 IO 句柄
 * @param[in]  panel_dev_config  面板配置（bits_per_pixel=16, data_endian, reset_gpio_num 等）
 * @param[out] ret_panel         返回的面板句柄
 */
esp_err_t esp_lcd_new_panel_nv3007(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *panel_dev_config,
                                   esp_lcd_panel_handle_t *ret_panel);

/**
 * @brief 初始化 SPI 总线、面板 IO、NV3007 面板（含初始化序列）和背光
 *
 * @return 面板句柄
 */
esp_lcd_panel_handle_t nv3007_init(void);

/**
 * @brief 获取面板 IO 句柄（esp_lvgl_port 添加显示时需要）
 */
esp_lcd_panel_io_handle_t nv3007_get_io(void);

/**
 * @brief 设置背光亮度（LEDC PWM）
 *
 * @param percent  0-100（0=最暗/关，100=最亮）
 */
void nv3007_set_brightness(uint8_t percent);

/**
 * @brief 获取当前背光亮度百分比
 */
uint8_t nv3007_get_brightness(void);

#ifdef __cplusplus
}
#endif
