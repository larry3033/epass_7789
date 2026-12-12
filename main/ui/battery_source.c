/*
 * 电源状态数据源（TP4057 充电状态 + 电池真实电压）
 *
 * 2026-08-30 布局更新：
 *   - IO15 = TP4057 CHRG（充电中拉低，外部已上拉到 3.3V）
 *   - IO16 = TP4057 STB（standby/充满 拉低，外部已上拉到 3.3V）
 *   - IO4  = ADC1_CH3，2×68K 分压（Vadc = Vbat/2），读取后 ×2
 *   - IO5  = 关机触发线（弱下拉输入防悬空，功能暂不启用；⚠️ 上拉会把设备拉关机）
 *
 * 与 adc_keys 共用 ADC1 单元，通过导出句柄访问。
 */
#include "battery_source.h"
#include "input/adc_keys.h"
#include "settings_store.h"
#include "esp_log.h"
#include "esp_adc/adc_oneshot.h"
#include "driver/gpio.h"

static const char *TAG = "batt_src";

#define BATT_ADC_CHANNEL ADC_CHANNEL_3   /* IO4 = ADC1_CH3，直连电池 */

#define PIN_CHRG   GPIO_NUM_15   /* TP4057 CHRG，低有效 */
#define PIN_STB    GPIO_NUM_16   /* TP4057 STB，低有效 */
#define PIN_PWR    GPIO_NUM_5    /* 关机触发线，暂不启用 */

#define BATT_EMPTY_MV 3400   /* 电量下限（0%）固定；上限用校准基准 */

static adc_oneshot_unit_handle_t s_adc_unit = NULL;
static adc_channel_t s_adc_chan = BATT_ADC_CHANNEL;
static bool s_init = false;

/* 满电基准电压（mV）。出厂默认 4200（TP4057 4.2V 截止）；设置→开发调试→
 * 电池校准实测后经 battery_source_set_full_mv 更新并持久化。 */
static int s_full_mv = 4200;

/* 关机触发线预配置：弱下拉输入（功能暂不启用，仅防悬空。
 * ⚠️ 2026-08-30 实测：外部关机电路对 IO5 电平敏感，配弱上拉会把设备
 *   拉进关机状态且无法开机 —— 必须保持弱下拉。 */
void power_pins_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << PIN_PWR),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io_conf));
    ESP_LOGI(TAG, "power pins ready (PWR trig GPIO %d, weak pull-down, inactive)", PIN_PWR);
}

void power_trigger_shutdown(void)
{
    /* 外部关机电路：IO5 高电平触发断电。平时弱下拉输入（power_pins_init），
     * 关机时切输出驱动高。若电路存在，供电随即被切断、本函数不返回后续；
     * 若不存在（无外部电路），设备继续运行，打印日志便于发现。 */
    ESP_LOGW(TAG, "power off: driving GPIO%d HIGH to trigger shutdown", PIN_PWR);
    ESP_ERROR_CHECK(gpio_set_direction(PIN_PWR, GPIO_MODE_OUTPUT));
    ESP_ERROR_CHECK(gpio_set_level(PIN_PWR, 1));
}

esp_err_t battery_source_init(void)
{
    s_adc_unit = adc_keys_get_unit();
    if (!s_adc_unit) {
        ESP_LOGE(TAG, "ADC unit not ready (call after adc_keys_init)");
        return ESP_ERR_INVALID_STATE;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    esp_err_t ret = adc_oneshot_config_channel(s_adc_unit, s_adc_chan, &chan_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "config channel failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* TP4057 状态脚：输入，外部已上拉 3.3V，低有效 */
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << PIN_CHRG) | (1ULL << PIN_STB),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,   /* 外部上拉，无需内部上拉 */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ret = gpio_config(&io_conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "config charge pins failed: %s", esp_err_to_name(ret));
        return ret;
    }

    s_init = true;
    /* 校准过的满电基准（未校准默认 4200）；防御 NVS 脏数据 */
    s_full_mv = settings_load_bat_full_mv(4200);
    if (s_full_mv < 3800 || s_full_mv > 4400) s_full_mv = 4200;
    ESP_LOGI(TAG, "battery ADC ready (GPIO 4, chan %d, div2), charge pins GPIO15/16, full ref %dmV",
             (int)s_adc_chan, s_full_mv);
    return ESP_OK;
}

int battery_source_full_mv(void)
{
    return s_full_mv;
}

void battery_source_set_full_mv(int mv)
{
    if (mv < 3800 || mv > 4400) {
        ESP_LOGW(TAG, "full ref %dmV out of range, rejected", mv);
        return;
    }
    s_full_mv = mv;
    settings_save_bat_full_mv(mv);
    ESP_LOGI(TAG, "battery full reference calibrated: %dmV", mv);
}

/* 电压→电量百分比：3.4V（0%）到满电基准（100%）线性映射。
 * 电池校准（menu.c 开发调试）更新基准后即生效。 */
int battery_source_voltage_pct(int mv)
{
    if (s_full_mv <= BATT_EMPTY_MV) return mv >= s_full_mv ? 100 : 0;
    int pct = (mv - BATT_EMPTY_MV) * 100 / (s_full_mv - BATT_EMPTY_MV);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return pct;
}

/* 读多次取平均，滤掉纹波 */
int battery_source_get_voltage_mv(void)
{
    if (!s_init || !s_adc_unit) return 0;

    const int N = 4;
    int sum = 0;
    for (int i = 0; i < N; i++) {
        int raw = 0;
        esp_err_t err = adc_oneshot_read(s_adc_unit, s_adc_chan, &raw);
        if (err != ESP_OK) return 0;
        sum += raw;
    }

    /* 12bit ADC, 12dB atten (0~3.3V)，2×68K 分压 → Vbat = Vadc * 2 */
    int mv = (sum / N) * 3300 / 4095 * 2;
    return mv;
}

charge_state_t battery_source_get_charge_state(void)
{
    if (!s_init) return CHARGE_NONE;
    bool chrg_low = gpio_get_level(PIN_CHRG) == 0;   /* CHRG 低 = 充电中 */
    bool stb_low  = gpio_get_level(PIN_STB) == 0;    /* STB 低 = 充满/standby */
    if (chrg_low) return CHARGE_CHARGING;
    if (stb_low)  return CHARGE_FULL;
    return CHARGE_NONE;   /* 两脚都高 = 未插充电器 */
}
