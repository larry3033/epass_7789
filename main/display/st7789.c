/*
 * ST7789 240x320 SPI LCD panel driver
 *
 * 自定义 esp_lcd 面板驱动（接口风格同 esp_lcd_panel_st7789，符号名错开避免冲突）。
 * 初始化序列来源：工程根目录 TFT.c（厂商参考代码）的 TFT_init()，字节流保持一致。
 */
#include "display/st7789.h"

#include <stdlib.h>
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_check.h"
#include "esp_lcd_panel_interface.h"
#include "esp_lcd_panel_commands.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "driver/ledc.h"

static const char *TAG = "st7789";

/* 背光 LEDC PWM */
#define BL_LEDC_TIMER      LEDC_TIMER_1
#define BL_LEDC_MODE       LEDC_LOW_SPEED_MODE
#define BL_LEDC_CHANNEL    LEDC_CHANNEL_1
#define BL_LEDC_DUTY_RES   LEDC_TIMER_13_BIT
#define BL_LEDC_FREQ       5000
#define BL_LEDC_MAX_DUTY   ((1 << 13) - 1)  /* 8191 */

static uint8_t s_brightness_pct = 100;

/*---------------------------------------------------------------
 * ST7789 初始化序列（转录自 TFT.c TFT_init()，字节流保持一致）
 *---------------------------------------------------------------*/
typedef struct {
    uint8_t cmd;
    const uint8_t *params;
    uint8_t len;
} st7789_init_seq_t;

#define ST7789_INIT_CMD(_cmd, ...) \
    { .cmd = (_cmd), .params = (const uint8_t[]){ __VA_ARGS__ }, .len = (uint8_t)sizeof((const uint8_t[]){ __VA_ARGS__ }) }

static const st7789_init_seq_t s_init_seq[] = {
    /* sleep out（之后延时 120ms） */
    ST7789_INIT_CMD(0x11),
    /* MADCTL 0x00：自然方向。旋转/翻转由 esp_lvgl_port 通过 ops 统一控制，
       此处保持自然方向，不要在这里写翻转值（会被 ops 覆盖）。 */
    ST7789_INIT_CMD(0x36, 0x00),
    /* 16bit RGB565 */
    ST7789_INIT_CMD(0x3A, 0x05),
    /* porch 设置 */
    ST7789_INIT_CMD(0xB2, 0x0C, 0x0C, 0x00, 0x33, 0x33),
    /* gate / VCOM / 电源 */
    ST7789_INIT_CMD(0xB7, 0x57),
    ST7789_INIT_CMD(0xBB, 0x1B),
    ST7789_INIT_CMD(0xC0, 0x2C),
    ST7789_INIT_CMD(0xC2, 0x01),
    ST7789_INIT_CMD(0xC3, 0x11),
    ST7789_INIT_CMD(0xC6, 0x0F),
    /* 厂商序列连发两次 0xD0（第一次仅 A7，第二次 A4 A1），按原样复刻 */
    ST7789_INIT_CMD(0xD0, 0xA7),
    ST7789_INIT_CMD(0xD0, 0xA4, 0xA1),
    /* 0xD6 非标准命令，厂商序列如此，原样保留 */
    ST7789_INIT_CMD(0xD6, 0xA1),
    /* gamma 正/负极性 */
    ST7789_INIT_CMD(0xE0, 0xF0, 0x04, 0x09, 0x08, 0x09, 0x05, 0x32, 0x54,
                          0x48, 0x38, 0x12, 0x13, 0x2B, 0x35),
    ST7789_INIT_CMD(0xE1, 0xF0, 0x06, 0x0B, 0x0A, 0x07, 0x13, 0x31, 0x54,
                          0x47, 0x3A, 0x14, 0x15, 0x2C, 0x32),
    /* 反色（IPS 面板需要） */
    ST7789_INIT_CMD(0x21),
    /* display on */
    ST7789_INIT_CMD(0x29),
};

#define ST7789_INIT_SEQ_COUNT       (sizeof(s_init_seq) / sizeof(s_init_seq[0]))
#define ST7789_SLEEPOUT_DELAY_MS    120
#define ST7789_PRE_INIT_DELAY_MS    120   /* 复位后、sleep out 前的延时（TFT.c 同款） */

/*---------------------------------------------------------------
 * 自定义面板驱动
 *---------------------------------------------------------------*/
typedef struct {
    esp_lcd_panel_t base;
    esp_lcd_panel_io_handle_t io;
    gpio_num_t reset_gpio_num;
    bool reset_level;
    int x_gap;
    int y_gap;
    uint8_t fb_bits_per_pixel;
    lcd_rgb_data_endian_t data_endian;
    uint8_t madctl_val;
} st7789_panel_t;

static esp_err_t panel_st7789_del(esp_lcd_panel_t *panel);
static esp_err_t panel_st7789_reset(esp_lcd_panel_t *panel);
static esp_err_t panel_st7789_init(esp_lcd_panel_t *panel);
static esp_err_t panel_st7789_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start,
                                          int x_end, int y_end, const void *color_data);
static esp_err_t panel_st7789_invert_color(esp_lcd_panel_t *panel, bool invert_color_data);
static esp_err_t panel_st7789_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y);
static esp_err_t panel_st7789_swap_xy(esp_lcd_panel_t *panel, bool swap_axes);
static esp_err_t panel_st7789_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap);
static esp_err_t panel_st7789_disp_on_off(esp_lcd_panel_t *panel, bool on_off);
static esp_err_t panel_st7789_disp_sleep(esp_lcd_panel_t *panel, bool sleep);

esp_err_t epass_lcd_new_panel_st7789(esp_lcd_panel_io_handle_t io,
                                     const esp_lcd_panel_dev_config_t *panel_dev_config,
                                     esp_lcd_panel_handle_t *ret_panel)
{
    esp_err_t ret = ESP_OK;
    st7789_panel_t *st7789 = NULL;
    ESP_GOTO_ON_FALSE(io && panel_dev_config && ret_panel, ESP_ERR_INVALID_ARG, err, TAG, "invalid argument");
    st7789 = calloc(1, sizeof(st7789_panel_t));
    ESP_GOTO_ON_FALSE(st7789, ESP_ERR_NO_MEM, err, TAG, "no mem for st7789 panel");

    if (panel_dev_config->reset_gpio_num >= 0) {
        gpio_config_t io_conf = {
            .mode = GPIO_MODE_OUTPUT,
            .pin_bit_mask = 1ULL << panel_dev_config->reset_gpio_num,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&io_conf), err, TAG, "configure GPIO for RST line failed");
    }

    /* ST7789 硬件基线 MADCTL=0x00（不含 BGR 位，由 rgb_ele_order 单独控制） */
    st7789->madctl_val = 0x00;   // 自然方向基线（旋转/翻转由 ops 修改）
    if (panel_dev_config->rgb_ele_order == LCD_RGB_ELEMENT_ORDER_BGR) {
        st7789->madctl_val |= LCD_CMD_BGR_BIT;
    }
    switch (panel_dev_config->bits_per_pixel) {
    case 16: // RGB565
        st7789->fb_bits_per_pixel = 16;
        break;
    default:
        ESP_GOTO_ON_FALSE(false, ESP_ERR_NOT_SUPPORTED, err, TAG, "unsupported pixel width");
        break;
    }

    st7789->io = io;
    st7789->data_endian = panel_dev_config->data_endian;
    st7789->reset_gpio_num = panel_dev_config->reset_gpio_num;
    st7789->reset_level = panel_dev_config->flags.reset_active_high;
    st7789->base.del = panel_st7789_del;
    st7789->base.reset = panel_st7789_reset;
    st7789->base.init = panel_st7789_init;
    st7789->base.draw_bitmap = panel_st7789_draw_bitmap;
    st7789->base.invert_color = panel_st7789_invert_color;
    st7789->base.set_gap = panel_st7789_set_gap;
    st7789->base.mirror = panel_st7789_mirror;
    st7789->base.swap_xy = panel_st7789_swap_xy;
    st7789->base.disp_on_off = panel_st7789_disp_on_off;
    st7789->base.disp_sleep = panel_st7789_disp_sleep;
    *ret_panel = &(st7789->base);
    ESP_LOGD(TAG, "new st7789 panel @%p", st7789);

    return ESP_OK;

err:
    if (st7789) {
        if (panel_dev_config->reset_gpio_num >= 0) {
            gpio_reset_pin(panel_dev_config->reset_gpio_num);
        }
        free(st7789);
    }
    return ret;
}

static esp_err_t panel_st7789_del(esp_lcd_panel_t *panel)
{
    st7789_panel_t *st7789 = __containerof(panel, st7789_panel_t, base);
    if (st7789->reset_gpio_num >= 0) {
        gpio_reset_pin(st7789->reset_gpio_num);
    }
    ESP_LOGD(TAG, "del st7789 panel @%p", st7789);
    free(st7789);
    return ESP_OK;
}

static esp_err_t panel_st7789_reset(esp_lcd_panel_t *panel)
{
    st7789_panel_t *st7789 = __containerof(panel, st7789_panel_t, base);
    // 硬件复位，时序同 TFT.c：低电平 100ms 后拉高 100ms
    if (st7789->reset_gpio_num >= 0) {
        gpio_set_level(st7789->reset_gpio_num, st7789->reset_level);
        vTaskDelay(pdMS_TO_TICKS(100));
        gpio_set_level(st7789->reset_gpio_num, !st7789->reset_level);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return ESP_OK;
}

static esp_err_t panel_st7789_init(esp_lcd_panel_t *panel)
{
    st7789_panel_t *st7789 = __containerof(panel, st7789_panel_t, base);
    esp_lcd_panel_io_handle_t io = st7789->io;

    // 复位后、sleep out 前的延时（TFT.c 同款）
    vTaskDelay(pdMS_TO_TICKS(ST7789_PRE_INIT_DELAY_MS));

    for (size_t i = 0; i < ST7789_INIT_SEQ_COUNT; i++) {
        const st7789_init_seq_t *c = &s_init_seq[i];
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, c->cmd, c->params, c->len), TAG, "io tx param failed");
        if (c->cmd == LCD_CMD_SLPOUT) {
            vTaskDelay(pdMS_TO_TICKS(ST7789_SLEEPOUT_DELAY_MS));
        }
    }
    return ESP_OK;
}

static esp_err_t panel_st7789_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start,
                                          int x_end, int y_end, const void *color_data)
{
    st7789_panel_t *st7789 = __containerof(panel, st7789_panel_t, base);
    esp_lcd_panel_io_handle_t io = st7789->io;

    x_start += st7789->x_gap;
    x_end += st7789->x_gap;
    y_start += st7789->y_gap;
    y_end += st7789->y_gap;

    // 设置窗口地址（列 0x2A / 行 0x2B）
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_CASET, (uint8_t[]) {
        (x_start >> 8) & 0xFF, x_start & 0xFF,
        ((x_end - 1) >> 8) & 0xFF, (x_end - 1) & 0xFF,
    }, 4), TAG, "io tx param failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_RASET, (uint8_t[]) {
        (y_start >> 8) & 0xFF, y_start & 0xFF,
        ((y_end - 1) >> 8) & 0xFF, (y_end - 1) & 0xFF,
    }, 4), TAG, "io tx param failed");

    size_t len = (size_t)(x_end - x_start) * (y_end - y_start) * st7789->fb_bits_per_pixel / 8;


    // ST7789 需要每个 RGB565 像素的高字节先发（big-endian）。
    // 字节交换由 esp_lvgl_port 的 lvgl_port_display_cfg_t.flags.swap_bytes 统一处理，
    // 面板驱动直接透传字节即可（避免重复交换）。
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_color(io, LCD_CMD_RAMWR, color_data, len), TAG, "io tx color failed");

    return ESP_OK;
}

static esp_err_t panel_st7789_invert_color(esp_lcd_panel_t *panel, bool invert_color_data)
{
    st7789_panel_t *st7789 = __containerof(panel, st7789_panel_t, base);
    esp_lcd_panel_io_handle_t io = st7789->io;
    int command = invert_color_data ? LCD_CMD_INVON : LCD_CMD_INVOFF;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, command, NULL, 0), TAG, "io tx param failed");
    return ESP_OK;
}

static esp_err_t panel_st7789_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y)
{
    st7789_panel_t *st7789 = __containerof(panel, st7789_panel_t, base);
    esp_lcd_panel_io_handle_t io = st7789->io;
    if (mirror_x) {
        st7789->madctl_val |= LCD_CMD_MX_BIT;
    } else {
        st7789->madctl_val &= ~LCD_CMD_MX_BIT;
    }
    if (mirror_y) {
        st7789->madctl_val |= LCD_CMD_MY_BIT;
    } else {
        st7789->madctl_val &= ~LCD_CMD_MY_BIT;
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_MADCTL, (uint8_t[]) {
        st7789->madctl_val
    }, 1), TAG, "io tx param failed");
    return ESP_OK;
}

static esp_err_t panel_st7789_swap_xy(esp_lcd_panel_t *panel, bool swap_axes)
{
    st7789_panel_t *st7789 = __containerof(panel, st7789_panel_t, base);
    esp_lcd_panel_io_handle_t io = st7789->io;
    if (swap_axes) {
        st7789->madctl_val |= LCD_CMD_MV_BIT;
    } else {
        st7789->madctl_val &= ~LCD_CMD_MV_BIT;
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_MADCTL, (uint8_t[]) {
        st7789->madctl_val
    }, 1), TAG, "io tx param failed");
    return ESP_OK;
}

static esp_err_t panel_st7789_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap)
{
    st7789_panel_t *st7789 = __containerof(panel, st7789_panel_t, base);
    st7789->x_gap = x_gap;
    st7789->y_gap = y_gap;
    return ESP_OK;
}

static esp_err_t panel_st7789_disp_on_off(esp_lcd_panel_t *panel, bool on_off)
{
    st7789_panel_t *st7789 = __containerof(panel, st7789_panel_t, base);
    esp_lcd_panel_io_handle_t io = st7789->io;
    int command = on_off ? LCD_CMD_DISPON : LCD_CMD_DISPOFF;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, command, NULL, 0), TAG, "io tx param failed");
    return ESP_OK;
}

static esp_err_t panel_st7789_disp_sleep(esp_lcd_panel_t *panel, bool sleep)
{
    st7789_panel_t *st7789 = __containerof(panel, st7789_panel_t, base);
    esp_lcd_panel_io_handle_t io = st7789->io;
    int command = sleep ? LCD_CMD_SLPIN : LCD_CMD_SLPOUT;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, command, NULL, 0), TAG, "io tx param failed");
    vTaskDelay(pdMS_TO_TICKS(100));
    return ESP_OK;
}

/*---------------------------------------------------------------
 * 板级初始化：SPI 总线 + 面板 IO + 面板 + 背光
 *---------------------------------------------------------------*/
#define ST7789_SPI_HOST      SPI2_HOST
#define ST7789_SPI_CLK_HZ    (40 * 1000 * 1000)   /* 换屏先保守 40MHz，点亮稳定后可尝试 80MHz */

static esp_lcd_panel_io_handle_t s_io = NULL;

esp_lcd_panel_io_handle_t st7789_get_io(void)
{
    return s_io;
}

esp_lcd_panel_handle_t st7789_init(void)
{
    // 1. SPI 总线
    spi_bus_config_t buscfg = {
        .sclk_io_num = PIN_LCD_SCK,
        .mosi_io_num = PIN_LCD_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = ST7789_H_RES * ST7789_V_RES * sizeof(uint16_t),  /* 全屏单帧 */
    };
    ESP_ERROR_CHECK(spi_bus_initialize(ST7789_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO));

    // 2. 面板 IO（SPI，8bit 命令/参数）
    esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = PIN_LCD_CS,
        .dc_gpio_num = PIN_LCD_DC,
        .spi_mode = 0,
        .pclk_hz = ST7789_SPI_CLK_HZ,
        .trans_queue_depth = 16,
        .on_color_trans_done = NULL, // esp_lvgl_port 之后会注册自己的回调
        .user_ctx = NULL,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        /* LVGL 全屏画布在 PSRAM（disp_cfg buff_spiram=1）。
         * 开启后 GPSPI 经 EDMA 直读 PSRAM；否则 SPI 驱动每次刷屏都要在
         * 内部 RAM 分配整帧 DMA 中转缓冲（完整应用下内部堆耗尽 → tx_color
         * 失败 → flush_ready 不触发 → LVGL 任务死锁喂狗超时，2026-08-29 实测）。 */
        .flags = { .lsb_first = 0, .psram_dma_direct = 1 },
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)ST7789_SPI_HOST, &io_config, &s_io));

    // 3. 面板（自定义驱动）
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_LCD_RST,
        .bits_per_pixel = 16,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,      // 厂商 MADCTL=0x00 → RGB 序
        .data_endian = LCD_RGB_DATA_ENDIAN_BIG,          // 高位先发
        .vendor_config = NULL,
        .flags = { .reset_active_high = 0 },
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_ERROR_CHECK(epass_lcd_new_panel_st7789(s_io, &panel_config, &panel));

    // 4. 复位 + 初始化序列 + 点亮（240x320 无偏移，gap=0）
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(panel, ST7789_COLUMN_OFFSET, ST7789_LINE_OFFSET));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

    // 5. 背光 LEDC PWM（高电平开启）
    ledc_timer_config_t ledc_timer = {
        .speed_mode      = BL_LEDC_MODE,
        .duty_resolution = BL_LEDC_DUTY_RES,
        .timer_num       = BL_LEDC_TIMER,
        .freq_hz         = BL_LEDC_FREQ,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&ledc_timer));

    ledc_channel_config_t ledc_ch = {
        .gpio_num   = PIN_LCD_BL,
        .speed_mode = BL_LEDC_MODE,
        .channel    = BL_LEDC_CHANNEL,
        .intr_type  = LEDC_INTR_DISABLE,
        .timer_sel  = BL_LEDC_TIMER,
        .duty       = BL_LEDC_MAX_DUTY,   /* 100% brightness initially */
        .hpoint     = 0,
        .flags      = { .output_invert = 0 },
    };
    ESP_ERROR_CHECK(ledc_channel_config(&ledc_ch));

    ESP_LOGI(TAG, "ST7789 initialized (%dx%d, SPI %d MHz, BL PWM %dHz)",
             ST7789_H_RES, ST7789_V_RES, ST7789_SPI_CLK_HZ / 1000000, BL_LEDC_FREQ);
    return panel;
}

void st7789_set_brightness(uint8_t percent)
{
    if (percent > 100) percent = 100;
    s_brightness_pct = percent;

    uint32_t duty = (uint32_t)BL_LEDC_MAX_DUTY * percent / 100;
    ESP_ERROR_CHECK(ledc_set_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL, duty));
    ESP_ERROR_CHECK(ledc_update_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL));
}

uint8_t st7789_get_brightness(void)
{
    return s_brightness_pct;
}
