/*
 * NV3007 142x428 SPI LCD panel driver
 *
 * 自定义 esp_lcd 面板驱动（接口风格同 esp_lcd_panel_st7789）。
 * 初始化序列来源：上级目录 NV3007.txt 中的 TFT_Init()（Arduino 参考实现）。
 */
#include "display/nv3007.h"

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

static const char *TAG = "nv3007";

/* 背光 LEDC PWM */
#define BL_LEDC_TIMER      LEDC_TIMER_0
#define BL_LEDC_MODE       LEDC_LOW_SPEED_MODE
#define BL_LEDC_CHANNEL    LEDC_CHANNEL_0
#define BL_LEDC_DUTY_RES   LEDC_TIMER_13_BIT
#define BL_LEDC_FREQ       5000
#define BL_LEDC_MAX_DUTY   ((1 << 13) - 1)  /* 8191 */

static uint8_t s_brightness_pct = 100;

/*---------------------------------------------------------------
 * NV3007 初始化序列（转录自 NV3007.txt TFT_Init()，字节流保持一致）
 *---------------------------------------------------------------*/
typedef struct {
    uint8_t cmd;
    const uint8_t *params;
    uint8_t len;
} nv3007_init_seq_t;

#define NV3007_INIT_CMD(_cmd, ...) \
    { .cmd = (_cmd), .params = (const uint8_t[]){ __VA_ARGS__ }, .len = (uint8_t)sizeof((const uint8_t[]){ __VA_ARGS__ }) }

static const nv3007_init_seq_t s_init_seq[] = {
    NV3007_INIT_CMD(0xFF, 0xA5),
    NV3007_INIT_CMD(0x9A, 0x08),
    NV3007_INIT_CMD(0x9B, 0x08),
    NV3007_INIT_CMD(0x9C, 0xB0),
    NV3007_INIT_CMD(0x9D, 0x16),
    NV3007_INIT_CMD(0x9E, 0xC4),
    NV3007_INIT_CMD(0x8F, 0x55, 0x04),
    NV3007_INIT_CMD(0x84, 0x90),
    NV3007_INIT_CMD(0x83, 0x7B),
    NV3007_INIT_CMD(0x85, 0x33),
    NV3007_INIT_CMD(0x60, 0x00),
    NV3007_INIT_CMD(0x70, 0x00),
    NV3007_INIT_CMD(0x61, 0x02),
    NV3007_INIT_CMD(0x71, 0x02),
    NV3007_INIT_CMD(0x62, 0x04),
    NV3007_INIT_CMD(0x72, 0x04),
    NV3007_INIT_CMD(0x6C, 0x29),
    NV3007_INIT_CMD(0x7C, 0x29),
    NV3007_INIT_CMD(0x6D, 0x31),
    NV3007_INIT_CMD(0x7D, 0x31),
    NV3007_INIT_CMD(0x6E, 0x0F),
    NV3007_INIT_CMD(0x7E, 0x0F),
    NV3007_INIT_CMD(0x66, 0x21),
    NV3007_INIT_CMD(0x76, 0x21),
    NV3007_INIT_CMD(0x68, 0x3A),
    NV3007_INIT_CMD(0x78, 0x3A),
    NV3007_INIT_CMD(0x63, 0x07),
    NV3007_INIT_CMD(0x73, 0x07),
    NV3007_INIT_CMD(0x64, 0x05),
    NV3007_INIT_CMD(0x74, 0x05),
    NV3007_INIT_CMD(0x65, 0x02),
    NV3007_INIT_CMD(0x75, 0x02),
    NV3007_INIT_CMD(0x67, 0x23),
    NV3007_INIT_CMD(0x77, 0x23),
    NV3007_INIT_CMD(0x69, 0x08),
    NV3007_INIT_CMD(0x79, 0x08),
    NV3007_INIT_CMD(0x6A, 0x13),
    NV3007_INIT_CMD(0x7A, 0x13),
    NV3007_INIT_CMD(0x6B, 0x13),
    NV3007_INIT_CMD(0x7B, 0x13),
    NV3007_INIT_CMD(0x6F, 0x00),
    NV3007_INIT_CMD(0x7F, 0x00),
    NV3007_INIT_CMD(0x50, 0x00),
    NV3007_INIT_CMD(0x52, 0xD6),
    NV3007_INIT_CMD(0x53, 0x08),
    NV3007_INIT_CMD(0x54, 0x08),
    NV3007_INIT_CMD(0x55, 0x1E),
    NV3007_INIT_CMD(0x56, 0x1C),
    /* goa map_sel */
    NV3007_INIT_CMD(0xA0, 0x2B, 0x24, 0x00),
    NV3007_INIT_CMD(0xA1, 0x87),
    NV3007_INIT_CMD(0xA2, 0x86),
    NV3007_INIT_CMD(0xA5, 0x00),
    NV3007_INIT_CMD(0xA6, 0x00),
    NV3007_INIT_CMD(0xA7, 0x00),
    NV3007_INIT_CMD(0xA8, 0x36),
    NV3007_INIT_CMD(0xA9, 0x7E),
    NV3007_INIT_CMD(0xAA, 0x7E),
    NV3007_INIT_CMD(0xB9, 0x85),
    NV3007_INIT_CMD(0xBA, 0x84),
    NV3007_INIT_CMD(0xBB, 0x83),
    NV3007_INIT_CMD(0xBC, 0x82),
    NV3007_INIT_CMD(0xBD, 0x81),
    NV3007_INIT_CMD(0xBE, 0x80),
    NV3007_INIT_CMD(0xBF, 0x01),
    NV3007_INIT_CMD(0xC0, 0x02),
    NV3007_INIT_CMD(0xC1, 0x00),
    NV3007_INIT_CMD(0xC2, 0x00),
    NV3007_INIT_CMD(0xC3, 0x00),
    NV3007_INIT_CMD(0xC4, 0x33),
    NV3007_INIT_CMD(0xC5, 0x7E),
    NV3007_INIT_CMD(0xC6, 0x7E),
    NV3007_INIT_CMD(0xC8, 0x33, 0x33),
    NV3007_INIT_CMD(0xC9, 0x68),
    NV3007_INIT_CMD(0xCA, 0x69),
    NV3007_INIT_CMD(0xCB, 0x6A),
    NV3007_INIT_CMD(0xCC, 0x6B),
    NV3007_INIT_CMD(0xCD, 0x33, 0x33),
    NV3007_INIT_CMD(0xCE, 0x6C),
    NV3007_INIT_CMD(0xCF, 0x6D),
    NV3007_INIT_CMD(0xD0, 0x6E),
    NV3007_INIT_CMD(0xD1, 0x6F),
    NV3007_INIT_CMD(0xAB, 0x03, 0x67),
    NV3007_INIT_CMD(0xAC, 0x03, 0x6B),
    NV3007_INIT_CMD(0xAD, 0x03, 0x68),
    NV3007_INIT_CMD(0xAE, 0x03, 0x6C),
    NV3007_INIT_CMD(0xB3, 0x00),
    NV3007_INIT_CMD(0xB4, 0x00),
    NV3007_INIT_CMD(0xB5, 0x00),
    NV3007_INIT_CMD(0xB6, 0x32),
    NV3007_INIT_CMD(0xB7, 0x7E),
    NV3007_INIT_CMD(0xB8, 0x7E),
    /* gamma */
    NV3007_INIT_CMD(0xE0, 0x00),
    NV3007_INIT_CMD(0xE1, 0x03, 0x0F),
    NV3007_INIT_CMD(0xE2, 0x04),
    NV3007_INIT_CMD(0xE3, 0x01),
    NV3007_INIT_CMD(0xE4, 0x0E),
    NV3007_INIT_CMD(0xE5, 0x01),
    NV3007_INIT_CMD(0xE6, 0x19),
    NV3007_INIT_CMD(0xE7, 0x10),
    NV3007_INIT_CMD(0xE8, 0x10),
    NV3007_INIT_CMD(0xEA, 0x12),
    NV3007_INIT_CMD(0xEB, 0xD0),
    NV3007_INIT_CMD(0xEC, 0x04),
    NV3007_INIT_CMD(0xED, 0x07),
    NV3007_INIT_CMD(0xEE, 0x07),
    NV3007_INIT_CMD(0xEF, 0x09),
    NV3007_INIT_CMD(0xF0, 0xD0),
    /* Arduino 源码中 0xF1{0x0E} 后跟了一个遗留的 DATA(0x17)，按 0xF1{0x0E,0x17} 原样复刻 */
    NV3007_INIT_CMD(0xF1, 0x0E, 0x17),
    NV3007_INIT_CMD(0xF2, 0x2C, 0x1B, 0x0B, 0x20),
    NV3007_INIT_CMD(0xE9, 0x29),
    NV3007_INIT_CMD(0xEC, 0x04),
    /* TE */
    NV3007_INIT_CMD(0x35, 0x00),
    NV3007_INIT_CMD(0x44, 0x00, 0x10),
    NV3007_INIT_CMD(0x46, 0x10),
    NV3007_INIT_CMD(0xFF, 0x00),
    /* 16bit RGB565 */
    NV3007_INIT_CMD(0x3A, 0x05),
    /* MADCTL 0x00：自然方向，不含 BGR 位。
       注意：旋转/翻转由 esp_lvgl_port 通过 panel 驱动 ops（swap_xy/mirror）统一控制，
       此处保持自然方向 0x00，不要在这里写翻转值（会被 ops 覆盖）。 */
    NV3007_INIT_CMD(0x36, 0x00),
    /* sleep out（之后延时 220ms） */
    NV3007_INIT_CMD(0x11),
    /* display on */
    NV3007_INIT_CMD(0x29),
};

#define NV3007_INIT_SEQ_COUNT       (sizeof(s_init_seq) / sizeof(s_init_seq[0]))
#define NV3007_SLEEPOUT_DELAY_MS    220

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
} nv3007_panel_t;

static esp_err_t panel_nv3007_del(esp_lcd_panel_t *panel);
static esp_err_t panel_nv3007_reset(esp_lcd_panel_t *panel);
static esp_err_t panel_nv3007_init(esp_lcd_panel_t *panel);
static esp_err_t panel_nv3007_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start,
                                          int x_end, int y_end, const void *color_data);
static esp_err_t panel_nv3007_invert_color(esp_lcd_panel_t *panel, bool invert_color_data);
static esp_err_t panel_nv3007_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y);
static esp_err_t panel_nv3007_swap_xy(esp_lcd_panel_t *panel, bool swap_axes);
static esp_err_t panel_nv3007_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap);
static esp_err_t panel_nv3007_disp_on_off(esp_lcd_panel_t *panel, bool on_off);
static esp_err_t panel_nv3007_disp_sleep(esp_lcd_panel_t *panel, bool sleep);

esp_err_t esp_lcd_new_panel_nv3007(esp_lcd_panel_io_handle_t io,
                                   const esp_lcd_panel_dev_config_t *panel_dev_config,
                                   esp_lcd_panel_handle_t *ret_panel)
{
    esp_err_t ret = ESP_OK;
    nv3007_panel_t *nv3007 = NULL;
    ESP_GOTO_ON_FALSE(io && panel_dev_config && ret_panel, ESP_ERR_INVALID_ARG, err, TAG, "invalid argument");
    nv3007 = calloc(1, sizeof(nv3007_panel_t));
    ESP_GOTO_ON_FALSE(nv3007, ESP_ERR_NO_MEM, err, TAG, "no mem for nv3007 panel");

    if (panel_dev_config->reset_gpio_num >= 0) {
        gpio_config_t io_conf = {
            .mode = GPIO_MODE_OUTPUT,
            .pin_bit_mask = 1ULL << panel_dev_config->reset_gpio_num,
        };
        ESP_GOTO_ON_ERROR(gpio_config(&io_conf), err, TAG, "configure GPIO for RST line failed");
    }

    /* NV3007 硬件基线 MADCTL=0x00（不含 BGR 位，由 rgb_ele_order 单独控制） */
    nv3007->madctl_val = 0x00;   // 自然方向基线（旋转/翻转由 ops 修改）
    if (panel_dev_config->rgb_ele_order == LCD_RGB_ELEMENT_ORDER_BGR) {
        nv3007->madctl_val |= LCD_CMD_BGR_BIT;
    }
    switch (panel_dev_config->bits_per_pixel) {
    case 16: // RGB565
        nv3007->fb_bits_per_pixel = 16;
        break;
    default:
        ESP_GOTO_ON_FALSE(false, ESP_ERR_NOT_SUPPORTED, err, TAG, "unsupported pixel width");
        break;
    }

    nv3007->io = io;
    nv3007->data_endian = panel_dev_config->data_endian;
    nv3007->reset_gpio_num = panel_dev_config->reset_gpio_num;
    nv3007->reset_level = panel_dev_config->flags.reset_active_high;
    nv3007->base.del = panel_nv3007_del;
    nv3007->base.reset = panel_nv3007_reset;
    nv3007->base.init = panel_nv3007_init;
    nv3007->base.draw_bitmap = panel_nv3007_draw_bitmap;
    nv3007->base.invert_color = panel_nv3007_invert_color;
    nv3007->base.set_gap = panel_nv3007_set_gap;
    nv3007->base.mirror = panel_nv3007_mirror;
    nv3007->base.swap_xy = panel_nv3007_swap_xy;
    nv3007->base.disp_on_off = panel_nv3007_disp_on_off;
    nv3007->base.disp_sleep = panel_nv3007_disp_sleep;
    *ret_panel = &(nv3007->base);
    ESP_LOGD(TAG, "new nv3007 panel @%p", nv3007);

    return ESP_OK;

err:
    if (nv3007) {
        if (panel_dev_config->reset_gpio_num >= 0) {
            gpio_reset_pin(panel_dev_config->reset_gpio_num);
        }
        free(nv3007);
    }
    return ret;
}

static esp_err_t panel_nv3007_del(esp_lcd_panel_t *panel)
{
    nv3007_panel_t *nv3007 = __containerof(panel, nv3007_panel_t, base);
    if (nv3007->reset_gpio_num >= 0) {
        gpio_reset_pin(nv3007->reset_gpio_num);
    }
    ESP_LOGD(TAG, "del nv3007 panel @%p", nv3007);
    free(nv3007);
    return ESP_OK;
}

static esp_err_t panel_nv3007_reset(esp_lcd_panel_t *panel)
{
    nv3007_panel_t *nv3007 = __containerof(panel, nv3007_panel_t, base);
    // 硬件复位，时序同 NV3007.txt：低电平 100ms 后拉高 120ms
    if (nv3007->reset_gpio_num >= 0) {
        gpio_set_level(nv3007->reset_gpio_num, nv3007->reset_level);
        vTaskDelay(pdMS_TO_TICKS(100));
        gpio_set_level(nv3007->reset_gpio_num, !nv3007->reset_level);
        vTaskDelay(pdMS_TO_TICKS(120));
    }
    return ESP_OK;
}

static esp_err_t panel_nv3007_init(esp_lcd_panel_t *panel)
{
    nv3007_panel_t *nv3007 = __containerof(panel, nv3007_panel_t, base);
    esp_lcd_panel_io_handle_t io = nv3007->io;

    for (size_t i = 0; i < NV3007_INIT_SEQ_COUNT; i++) {
        const nv3007_init_seq_t *c = &s_init_seq[i];
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, c->cmd, c->params, c->len), TAG, "io tx param failed");
        if (c->cmd == LCD_CMD_SLPOUT) {
            vTaskDelay(pdMS_TO_TICKS(NV3007_SLEEPOUT_DELAY_MS));
        }
    }
    return ESP_OK;
}

static esp_err_t panel_nv3007_draw_bitmap(esp_lcd_panel_t *panel, int x_start, int y_start,
                                          int x_end, int y_end, const void *color_data)
{
    nv3007_panel_t *nv3007 = __containerof(panel, nv3007_panel_t, base);
    esp_lcd_panel_io_handle_t io = nv3007->io;

    x_start += nv3007->x_gap;
    x_end += nv3007->x_gap;
    y_start += nv3007->y_gap;
    y_end += nv3007->y_gap;

    // 设置窗口地址（列 0x2A / 行 0x2B）
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_CASET, (uint8_t[]) {
        (x_start >> 8) & 0xFF, x_start & 0xFF,
        ((x_end - 1) >> 8) & 0xFF, (x_end - 1) & 0xFF,
    }, 4), TAG, "io tx param failed");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_RASET, (uint8_t[]) {
        (y_start >> 8) & 0xFF, y_start & 0xFF,
        ((y_end - 1) >> 8) & 0xFF, (y_end - 1) & 0xFF,
    }, 4), TAG, "io tx param failed");

    size_t len = (size_t)(x_end - x_start) * (y_end - y_start) * nv3007->fb_bits_per_pixel / 8;

    // NV3007 需要每个 RGB565 像素的高字节先发（"高位模式"，见 NV3007.txt）。
    // 字节交换由 esp_lvgl_port 的 lvgl_port_display_cfg_t.flags.swap_bytes 统一处理，
    // 面板驱动直接透传字节即可（避免重复交换）。
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_color(io, LCD_CMD_RAMWR, color_data, len), TAG, "io tx color failed");

    return ESP_OK;
}

static esp_err_t panel_nv3007_invert_color(esp_lcd_panel_t *panel, bool invert_color_data)
{
    nv3007_panel_t *nv3007 = __containerof(panel, nv3007_panel_t, base);
    esp_lcd_panel_io_handle_t io = nv3007->io;
    int command = invert_color_data ? LCD_CMD_INVON : LCD_CMD_INVOFF;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, command, NULL, 0), TAG, "io tx param failed");
    return ESP_OK;
}

static esp_err_t panel_nv3007_mirror(esp_lcd_panel_t *panel, bool mirror_x, bool mirror_y)
{
    nv3007_panel_t *nv3007 = __containerof(panel, nv3007_panel_t, base);
    esp_lcd_panel_io_handle_t io = nv3007->io;
    if (mirror_x) {
        nv3007->madctl_val |= LCD_CMD_MX_BIT;
    } else {
        nv3007->madctl_val &= ~LCD_CMD_MX_BIT;
    }
    if (mirror_y) {
        nv3007->madctl_val |= LCD_CMD_MY_BIT;
    } else {
        nv3007->madctl_val &= ~LCD_CMD_MY_BIT;
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_MADCTL, (uint8_t[]) {
        nv3007->madctl_val
    }, 1), TAG, "io tx param failed");
    return ESP_OK;
}

static esp_err_t panel_nv3007_swap_xy(esp_lcd_panel_t *panel, bool swap_axes)
{
    nv3007_panel_t *nv3007 = __containerof(panel, nv3007_panel_t, base);
    esp_lcd_panel_io_handle_t io = nv3007->io;
    if (swap_axes) {
        nv3007->madctl_val |= LCD_CMD_MV_BIT;
    } else {
        nv3007->madctl_val &= ~LCD_CMD_MV_BIT;
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, LCD_CMD_MADCTL, (uint8_t[]) {
        nv3007->madctl_val
    }, 1), TAG, "io tx param failed");
    return ESP_OK;
}

static esp_err_t panel_nv3007_set_gap(esp_lcd_panel_t *panel, int x_gap, int y_gap)
{
    nv3007_panel_t *nv3007 = __containerof(panel, nv3007_panel_t, base);
    nv3007->x_gap = x_gap;
    nv3007->y_gap = y_gap;
    return ESP_OK;
}

static esp_err_t panel_nv3007_disp_on_off(esp_lcd_panel_t *panel, bool on_off)
{
    nv3007_panel_t *nv3007 = __containerof(panel, nv3007_panel_t, base);
    esp_lcd_panel_io_handle_t io = nv3007->io;
    int command = on_off ? LCD_CMD_DISPON : LCD_CMD_DISPOFF;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, command, NULL, 0), TAG, "io tx param failed");
    return ESP_OK;
}

static esp_err_t panel_nv3007_disp_sleep(esp_lcd_panel_t *panel, bool sleep)
{
    nv3007_panel_t *nv3007 = __containerof(panel, nv3007_panel_t, base);
    esp_lcd_panel_io_handle_t io = nv3007->io;
    int command = sleep ? LCD_CMD_SLPIN : LCD_CMD_SLPOUT;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io, command, NULL, 0), TAG, "io tx param failed");
    vTaskDelay(pdMS_TO_TICKS(100));
    return ESP_OK;
}

/*---------------------------------------------------------------
 * 板级初始化：SPI 总线 + 面板 IO + 面板 + 背光
 *---------------------------------------------------------------*/
#define NV3007_SPI_HOST      SPI2_HOST
#define NV3007_SPI_CLK_HZ    (80 * 1000 * 1000)

static esp_lcd_panel_io_handle_t s_io = NULL;

esp_lcd_panel_io_handle_t nv3007_get_io(void)
{
    return s_io;
}

esp_lcd_panel_handle_t nv3007_init(void)
{
    // 1. SPI 总线
    spi_bus_config_t buscfg = {
        .sclk_io_num = PIN_LCD_SCK,
        .mosi_io_num = PIN_LCD_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = NV3007_H_RES * NV3007_V_RES * sizeof(uint16_t),  /* 全屏单帧 */
    };
    ESP_ERROR_CHECK(spi_bus_initialize(NV3007_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO));

    // 2. 面板 IO（SPI，8bit 命令/参数）
    esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = PIN_LCD_CS,
        .dc_gpio_num = PIN_LCD_DC,
        .spi_mode = 0,
        .pclk_hz = NV3007_SPI_CLK_HZ,
        .trans_queue_depth = 16,
        .on_color_trans_done = NULL, // esp_lvgl_port 之后会注册自己的回调
        .user_ctx = NULL,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .flags = { .lsb_first = 0 },
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)NV3007_SPI_HOST, &io_config, &s_io));

    // 3. 面板（自定义驱动）
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_LCD_RST,
        .bits_per_pixel = 16,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,      // NV3007 为 RGB 序
        .data_endian = LCD_RGB_DATA_ENDIAN_BIG,          // 高位先发（对应 NV3007.txt 的"高位模式"）
        .vendor_config = NULL,
        .flags = { .reset_active_high = 0 },
    };
    esp_lcd_panel_handle_t panel = NULL;
    ESP_ERROR_CHECK(esp_lcd_new_panel_nv3007(s_io, &panel_config, &panel));

    // 4. 复位 + 初始化序列 + 列偏移 + 点亮
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(panel, NV3007_COLUMN_OFFSET, 0));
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

    ESP_LOGI(TAG, "NV3007 initialized (%dx%d, SPI %d MHz, BL PWM %dHz)",
             NV3007_H_RES, NV3007_V_RES, NV3007_SPI_CLK_HZ / 1000000, BL_LEDC_FREQ);
    return panel;
}

void nv3007_set_brightness(uint8_t percent)
{
    if (percent > 100) percent = 100;
    s_brightness_pct = percent;

    uint32_t duty = (uint32_t)BL_LEDC_MAX_DUTY * percent / 100;
    ESP_ERROR_CHECK(ledc_set_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL, duty));
    ESP_ERROR_CHECK(ledc_update_duty(BL_LEDC_MODE, BL_LEDC_CHANNEL));
}

uint8_t nv3007_get_brightness(void)
{
    return s_brightness_pct;
}
