/*
 * 电源状态数据源（TP4057 充电状态 + 电池真实电压）
 *
 * 硬件（2026-08-30 布局更新）：
 *   - IO15 = TP4057 CHRG（充电中拉低，外部已上拉到 3.3V）
 *   - IO16 = TP4057 STB（充满/standby 拉低，外部已上拉到 3.3V）
 *   - IO4  = ADC1_CH3，2×68K 分压（Vadc = Vbat/2），读取后 ×2
 *   - IO5  = 关机触发线（弱下拉，功能暂不启用；⚠️ 上拉会把设备拉关机）
 */
#pragma once

#include "esp_err.h"

typedef enum {
    CHARGE_NONE = 0,     /* 未充电（CHRG/STB 均高） */
    CHARGE_CHARGING,     /* 充电中（CHRG 低） */
    CHARGE_FULL,         /* 已充满（STB 低） */
} charge_state_t;

/**
 * @brief 关机触发线（IO5）预配置：弱下拉输入，功能暂不启用
 */
void power_pins_init(void);

/**
 * @brief 初始化电池 ADC 通道与充电状态脚（需在 adc_keys_init 之后调用）
 */
esp_err_t battery_source_init(void);

/**
 * @brief 获取当前电池真实电压（毫伏，直连无分压）。未初始化时返回 0。
 */
int battery_source_get_voltage_mv(void);

/**
 * @brief 读 TP4057 充电状态（CHRG/STB 引脚电平）
 */
charge_state_t battery_source_get_charge_state(void);
