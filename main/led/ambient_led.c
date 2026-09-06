/*
 * WS2812 氛围灯驱动（换屏新增）
 *
 * 2026-08-30 布局更新：单通道 IO17 挂 12 颗 WS2812
 * （IO16 改作 TP4057 STB），用 led_strip（RMT 后端）驱动。
 */
#include "led/ambient_led.h"

#include "esp_log.h"
#include "esp_check.h"
#include "led_strip.h"

static const char *TAG = "ambient";

static led_strip_handle_t s_strip;    /* IO17 单通道 */

/* 点亮验证用的测试亮度（约 25%，避免全亮刺眼） */
#define TEST_BRIGHTNESS   64

void ambient_led_init(void)
{
    led_strip_config_t strip_cfg = {
        .strip_gpio_num = AMBIENT_LED_GPIO,
        .max_leds = AMBIENT_LED_COUNT,
        .led_model = LED_MODEL_WS2812,
        .led_pixel_format = LED_PIXEL_FORMAT_GRB,
        .flags = { .invert_out = false },
    };
    led_strip_rmt_config_t rmt_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,   /* 10MHz RMT 分辨率，WS2812 时序足够 */
        .mem_block_symbols = 0,              /* 自动 */
        .flags = { .with_dma = false },
    };
    ESP_ERROR_CHECK(led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_strip));
    ESP_ERROR_CHECK(led_strip_clear(s_strip));

    /* 测试图案：红/绿/蓝循环，验证数据链路 */
    for (int i = 0; i < AMBIENT_LED_COUNT; i++) {
        switch (i % 3) {
        case 0: ambient_led_set(i, TEST_BRIGHTNESS, 0, 0); break;
        case 1: ambient_led_set(i, 0, TEST_BRIGHTNESS, 0); break;
        default: ambient_led_set(i, 0, 0, TEST_BRIGHTNESS); break;
        }
    }
    ambient_led_refresh();

    ESP_LOGI(TAG, "ambient LEDs ready: 1 ch x %d leds (GPIO%d)",
             AMBIENT_LED_COUNT, AMBIENT_LED_GPIO);
}

void ambient_led_set(uint8_t idx, uint8_t r, uint8_t g, uint8_t b)
{
    if (idx >= AMBIENT_LED_COUNT || !s_strip) {
        return;
    }
    ESP_ERROR_CHECK(led_strip_set_pixel(s_strip, idx, r, g, b));
}

void ambient_led_refresh(void)
{
    if (s_strip) {
        ESP_ERROR_CHECK(led_strip_refresh(s_strip));
    }
}

void ambient_led_all_off(void)
{
    if (s_strip) {
        ESP_ERROR_CHECK(led_strip_clear(s_strip));
    }
}
