/*
 * ADC 按键驱动实现
 *
 * 采样任务（CPU0，~5ms）用 adc_oneshot 读 ADC1，映射阈值 → 按键，
 * 连续 N 次相同判定去抖，边沿检测后经 LVGL KEYPAD indev 分发按键事件。
 *
 * 阈值按 68K 上拉 + 10/20/30/40K 下拉的电路推导值设定（见下），
 * 2026-08-11 实机验证：默认阈值直接可用，无需调整。
 */
#include "adc_keys.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_lvgl_port.h"

static const char *TAG = "adc_keys";

/* ----------------------------------------------------------------
 * 引脚与阈值配置
 * ---------------------------------------------------------------- */
/* 按键 ADC 引脚：必须 ADC1（GPIO1-10）。用户定案接 **IO1**（ADC1_CH0）；
 * 电池 ADC 用 IO4（ADC1_CH3），两者不冲突。改接线只需改这里。 */
#define EPASS_KEY_ADC_GPIO    GPIO_NUM_1
#define EPASS_KEY_ADC_UNIT    ADC_UNIT_1
#define EPASS_KEY_ADC_CHANNEL ADC_CHANNEL_0

#define EPASS_KEY_ADC_ATTEN   ADC_ATTEN_DB_12   /* 0~3.3V 满量程 */
#define EPASS_KEY_ADC_WIDTH   ADC_BITWIDTH_12

/* 阈值（12bit 原始值）——电路推导：68K/3.3V 上拉 + 键下拉 10/20/30/40K →
 * 各键分压 raw≈525/931/1253/1516，NONE≈4095；取相邻值中点做界。
 * 2026-08-29 实机反馈：按键顺序是反的（分压从低到高实际为
 * BACK/OK/DOWN/UP），故按倒序映射。 */
#define EPASS_KEY_LVL0_HIGH      728    /* <728        → BACK(返回) */
#define EPASS_KEY_LVL1_HIGH      1092   /* 728..1092   → OK(确认) */
#define EPASS_KEY_LVL2_HIGH      1384   /* 1092..1384  → DOWN */
#define EPASS_KEY_LVL3_HIGH      2805   /* 1384..2805  → UP；>2805 → NONE */

/* 采样与去抖。
 * ⚠️ CONFIG_FREERTOS_HZ=100（tick=10ms），pdMS_TO_TICKS(5)=0 会让 vTaskDelay(0) 空转，
 *    采样周期必须 ≥1 tick，故取 10ms。 */
#define EPASS_KEY_SAMPLE_MS    10
#define EPASS_KEY_DEBOUNCE_N   4       /* 连续 4 次相同才判定（≈40ms） */
#define EPASS_KEY_TASK_PRIO    6
#define EPASS_KEY_TASK_STACK   4096

/* 采样间隔 tick 数，保证 ≥1（HZ=100 时 10ms=1 tick） */
#define EPASS_KEY_SAMPLE_TICKS (pdMS_TO_TICKS(EPASS_KEY_SAMPLE_MS) > 0 ? pdMS_TO_TICKS(EPASS_KEY_SAMPLE_MS) : 1)

/* ---------------------------------------------------------------- */

static adc_oneshot_unit_handle_t s_adc_unit = NULL;
static adc_channel_t s_adc_chan = 0;
static TaskHandle_t s_task = NULL;
static lv_indev_t *s_kb = NULL;

static volatile epass_key_t s_key = EPASS_KEY_NONE;      /* 当前稳定键 */
static volatile bool s_key_pressed = false;              /* 边沿锁存：一次物理按键发一次事件 */
static volatile bool s_locked = false;                   /* 开机动画期间锁键（事件全吞） */

static uint32_t key_to_lvgl(epass_key_t k)
{
    switch (k) {
    case EPASS_KEY_UP:    return LV_KEY_UP;
    case EPASS_KEY_DOWN:  return LV_KEY_DOWN;
    case EPASS_KEY_ENTER: return LV_KEY_ENTER;
    case EPASS_KEY_BACK:  return LV_KEY_ESC;
    default:              return 0;
    }
}

static epass_key_t map_adc_raw(int raw)
{
    /* 分压从低到高对应 BACK → OK → DOWN → UP（倒序，2026-08-29 实机确认） */
    if (raw < EPASS_KEY_LVL0_HIGH)     return EPASS_KEY_BACK;
    if (raw < EPASS_KEY_LVL1_HIGH)     return EPASS_KEY_ENTER;
    if (raw < EPASS_KEY_LVL2_HIGH)     return EPASS_KEY_DOWN;
    if (raw < EPASS_KEY_LVL3_HIGH)     return EPASS_KEY_UP;
    return EPASS_KEY_NONE;
}

static void adc_key_read_cb(lv_indev_t *drv, lv_indev_data_t *data)
{
    LV_UNUSED(drv);
    if (s_locked) {
        /* 开机动画期间：吞掉一切按键（含已锁存的边沿事件） */
        s_key_pressed = false;
        data->state = LV_INDEV_STATE_RELEASED;
        data->key = 0;
        return;
    }
    if (s_key_pressed) {
        data->state = LV_INDEV_STATE_PRESSED;
        s_key_pressed = false;   /* 只发一次按键事件 */
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
    data->key = key_to_lvgl(s_key);
}

static void adc_key_task(void *arg)
{
    LV_UNUSED(arg);
    epass_key_t debounce_key = EPASS_KEY_NONE;
    int debounce_count = 0;
    epass_key_t stable = EPASS_KEY_NONE;

    int log_div = 0;
    while (1) {
        int raw = 0;
        esp_err_t err = adc_oneshot_read(s_adc_unit, s_adc_chan, &raw);
        epass_key_t k = (err == ESP_OK) ? map_adc_raw(raw) : stable;

        /* 每秒打一次原始读数（DEBUG），诊断用；无键≈4095（已实测，阈值无需调整）。
         * ⚠️ 勿用 INFO：持续刷屏会淹没 wifi/mjpeg 关键日志。 */
        if (err == ESP_OK && ++log_div % (1000 / EPASS_KEY_SAMPLE_MS) == 0) {
            ESP_LOGD(TAG, "raw=%d", raw);
        }

        /* 去抖：连续 N 次相同才更新稳定值 */
        if (k == debounce_key) {
            debounce_count++;
        } else {
            debounce_key = k;
            debounce_count = 1;
        }
        if (debounce_count >= EPASS_KEY_DEBOUNCE_N) {
            if (stable != k) {
                stable = k;
                if (k != EPASS_KEY_NONE) {
                    s_key = k;
                    s_key_pressed = true;   /* 按下边沿 → 锁存一次按键事件 */
                } else {
                    s_key = EPASS_KEY_NONE;  /* 释放 */
                }
            }
        }

        /* 至少睡 1 tick：HZ=100 时 vTaskDelay(0) 会空转饿死 IDLE */
        vTaskDelay(EPASS_KEY_SAMPLE_TICKS);
    }
}

lv_indev_t *adc_keys_get_indev(void)
{
    return s_kb;
}

void adc_keys_set_locked(bool lock)
{
    s_locked = lock;
    if (lock) s_key_pressed = false;   /* 丢弃锁定时已锁存的事件 */
}

bool adc_keys_is_locked(void)
{
    return s_locked;
}

epass_key_t adc_keys_get_stable_key(void)
{
    return s_key;
}

adc_oneshot_unit_handle_t adc_keys_get_unit(void)
{
    return s_adc_unit;
}

esp_err_t adc_keys_init(void)
{
    /* 1. 配置 ADC1 单通道（IO1 = ADC1_CH0） */
    adc_oneshot_unit_init_cfg_t init_cfg = {
        .unit_id = EPASS_KEY_ADC_UNIT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    esp_err_t ret = adc_oneshot_new_unit(&init_cfg, &s_adc_unit);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "adc unit init failed: %s", esp_err_to_name(ret));
        return ret;
    }

    s_adc_chan = EPASS_KEY_ADC_CHANNEL;
    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = EPASS_KEY_ADC_ATTEN,
        .bitwidth = EPASS_KEY_ADC_WIDTH,
    };
    ret = adc_oneshot_config_channel(s_adc_unit, s_adc_chan, &chan_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "adc channel config failed: %s", esp_err_to_name(ret));
        return ret;
    }

    /* 2. 启动采样任务 */
    if (xTaskCreatePinnedToCore(adc_key_task, "adc_keys", EPASS_KEY_TASK_STACK, NULL,
                                EPASS_KEY_TASK_PRIO, &s_task, 0) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        return ESP_ERR_NO_MEM;
    }

    /* 3. 注册 LVGL KEYPAD indev（LVGL 锁内；LVGL 9.5：create() 无参 + setter） */
    lvgl_port_lock(0);
    s_kb = lv_indev_create();
    if (s_kb) {
        lv_indev_set_type(s_kb, LV_INDEV_TYPE_KEYPAD);
        lv_indev_set_read_cb(s_kb, adc_key_read_cb);
    }
    lvgl_port_unlock();
    if (!s_kb) {
        ESP_LOGE(TAG, "lv_indev_create failed");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "ADC keys ready (GPIO %d, chan %d)", EPASS_KEY_ADC_GPIO, (int)s_adc_chan);
    return ESP_OK;
}
