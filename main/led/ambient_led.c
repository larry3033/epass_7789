/*
 * WS2812 氛围灯驱动（换屏新增）
 *
 * 2026-08-30 布局更新：单通道 IO17 挂 12 颗 WS2812
 * （IO16 改作 TP4057 STB），用 led_strip（RMT 后端）驱动。
 *
 * 2026-09-07 主菜单改造：新增模式/亮度控制（menu 主页 RGB 行），
 * 4 种模式：关闭 / 常亮（静态彩虹）/ 呼吸（3s 正弦）/ 闪烁（1Hz）。
 * 呼吸/闪烁由 esp_timer（40ms 周期，独立于 LVGL 任务）驱动，
 * 常亮/关闭只刷新一次并停表省电。
 */
#include "led/ambient_led.h"

#include "esp_log.h"
#include "esp_check.h"
#include "esp_timer.h"
#include "led_strip.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "ambient";

static led_strip_handle_t s_strip;    /* IO17 单通道 */

/* 当前配置（LVGL 任务写 / esp_timer 任务读，短临界区保护） */
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static ambient_mode_t s_mode = AMBIENT_MODE_OFF;
static uint8_t       s_pct  = 0;      /* 0-100 */

static esp_timer_handle_t s_anim_timer;   /* 呼吸/闪烁动画定时器 */
static int64_t            s_anim_start;  /* 模式启动时刻（us），算相位 */

#define ANIM_PERIOD_MS 40     /* 呼吸/闪烁动画步进 */
#define BREATH_MS      3000   /* 呼吸周期 */
#define BLINK_MS       1000   /* 闪烁周期 */

/* 32 点正弦表（0..255 对应 sin 0..1）：呼吸系数查表，避免浮点 */
static const uint8_t s_sin_tab[32] = {
      0,  25,  50,  74,  98, 120, 142, 162, 180, 197, 212, 225,
    236, 244, 250, 254, 255, 254, 250, 244, 236, 225, 212, 197,
    180, 162, 142, 120,  98,  74,  50,  25,
};

/* ---- HSV → RGB（s=1 固定，v=0..255 亮度） ---- */

static void hsv_to_rgb(uint16_t hue, uint8_t v, uint8_t *r, uint8_t *g, uint8_t *b)
{
    /* hue 扇区：0-59红→黄 … 标准六扇区算法 */
    uint8_t region = (uint8_t)(hue / 60);
    uint8_t rem    = (uint8_t)((hue % 60) * 255 / 60);
    uint8_t p = 0;                     /* s=1 → p=0 */
    uint8_t q = (uint8_t)(255 - rem);  /* 下降段 */
    uint8_t t = rem;                   /* 上升段 */

    switch (region) {
    case 0:  *r = v;    *g = t;    *b = p;    break;
    case 1:  *r = q;    *g = v;    *b = p;    break;
    case 2:  *r = p;    *g = v;    *b = t;    break;
    case 3:  *r = p;    *g = q;    *b = v;    break;
    case 4:  *r = t;    *g = p;    *b = v;    break;
    default: *r = v;    *g = p;    *b = q;    break;
    }
}

/* 按给定配置/相位把整条灯链画出并刷新。
 * ⚠️ 必须 **无锁** 调用（临界区外）：led_strip_refresh → rmt_tx_wait_all_done
 * 会阻塞等 RMT 完成事件（依赖中断），放进 portENTER_CRITICAL 内会死锁
 * （关中断等事件 → 持 spinlock 死等 → interrupt WDT panic，2026-09-07 实测）。 */
static void render(ambient_mode_t mode, uint8_t pct, int64_t anim_start)
{
    if (!s_strip) return;

    if (mode == AMBIENT_MODE_OFF || pct == 0) {
        led_strip_clear(s_strip);
        return;
    }

    uint8_t v = (uint8_t)((uint32_t)pct * 255 / 100);
    int64_t now_us = esp_timer_get_time();

    if (mode == AMBIENT_MODE_BREATH) {
        /* 正弦呼吸：系数 0.15..1.0（最低 15% 避免全黑看不出在呼吸） */
        int64_t t = (now_us - anim_start) / 1000;   /* ms */
        uint32_t step = (uint32_t)((t % BREATH_MS) * 32 / BREATH_MS);
        /* 系数 k = 150 + 850×sin/255 ∈ 150..1000，v×k/1000 */
        uint32_t k = 150 + 850 * s_sin_tab[step] / 255;
        if (k > 1000) k = 1000;
        v = (uint8_t)((uint32_t)v * k / 1000);
    } else if (mode == AMBIENT_MODE_BLINK) {
        int64_t t = (now_us - anim_start) / 1000;
        if ((t % BLINK_MS) >= BLINK_MS / 2) {
            led_strip_clear(s_strip);   /* 灭半周期 */
            return;
        }
    }
    /* AMBIENT_MODE_SOLID：v 不变 */

    for (int i = 0; i < AMBIENT_LED_COUNT; i++) {
        uint16_t hue = (uint16_t)(i * 360 / AMBIENT_LED_COUNT);  /* 静态彩虹 */
        uint8_t r, g, b;
        hsv_to_rgb(hue, v, &r, &g, &b);
        led_strip_set_pixel(s_strip, i, r, g, b);
    }
    led_strip_refresh(s_strip);
}

static void anim_timer_cb(void *arg)
{
    (void)arg;
    /* 锁内只取配置快照，RMT 传输（可能阻塞）放锁外 */
    portENTER_CRITICAL(&s_mux);
    ambient_mode_t mode = s_mode;
    uint8_t pct = s_pct;
    int64_t start = s_anim_start;
    portEXIT_CRITICAL(&s_mux);

    render(mode, pct, start);
}

/* 呼吸/闪烁需要周期刷新；常亮/关闭一次到位即停表 */
static void update_timer_state(void)
{
    bool need = (s_mode == AMBIENT_MODE_BREATH || s_mode == AMBIENT_MODE_BLINK);
    if (need && s_anim_timer) {
        esp_timer_start_periodic(s_anim_timer, ANIM_PERIOD_MS * 1000);
    } else if (s_anim_timer) {
        esp_timer_stop(s_anim_timer);
    }
}

/* ---------------------------------------------------------------- */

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

    const esp_timer_create_args_t tcfg = {
        .callback = anim_timer_cb,
        .name = "ambient",
    };
    ESP_ERROR_CHECK(esp_timer_create(&tcfg, &s_anim_timer));

    /* 不再点亮测试图案（2026-09-07 主菜单 RGB 控制上线）：
     * 默认配置（mode=关闭）由 menu 主页面构建时从 NVS 恢复。 */
    ESP_LOGI(TAG, "ambient LEDs ready: 1 ch x %d leds (GPIO%d)",
             AMBIENT_LED_COUNT, AMBIENT_LED_GPIO);
}

void ambient_led_set_config(ambient_mode_t mode, uint8_t pct)
{
    if (pct > 100) pct = 100;

    portENTER_CRITICAL(&s_mux);
    bool mode_changed = (mode != s_mode);
    s_mode = mode;
    s_pct  = pct;
    if (mode_changed) s_anim_start = esp_timer_get_time();
    int64_t start = s_anim_start;
    portEXIT_CRITICAL(&s_mux);

    render(mode, pct, start);   /* 锁外刷新（RMT 可能阻塞） */
    update_timer_state();
}

ambient_mode_t ambient_led_get_mode(void)
{
    return s_mode;
}

uint8_t ambient_led_get_brightness(void)
{
    return s_pct;
}

/* ---------------------------------------------------------------- */
/* 单灯底层接口（保留供测试/调试；与模式控制互不冲突时使用） */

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
