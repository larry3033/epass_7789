/*
 * 电源状态数据源（TP4057 充电状态 + 电池真实电压）
 *
 * 硬件（2026-08-30 布局更新）：
 *   - IO15 = TP4057 CHRG（充电中拉低，外部已上拉到 3.3V）
 *   - IO16 = TP4057 STB（充满/standby 拉低，外部已上拉到 3.3V）
 *   - IO4  = ADC1_CH3，2×68K 分压（Vadc = Vbat/2），读取后 ×2
 *   - IO5  = 关机触发线（弱下拉；高电平触发外部电路断电，关机功能经二次确认后启用）
 */
#pragma once

#include "esp_err.h"

typedef enum {
    CHARGE_NONE = 0,     /* 未充电（CHRG/STB 均高） */
    CHARGE_CHARGING,     /* 充电中（CHRG 低） */
    CHARGE_FULL,         /* 已充满（STB 低） */
} charge_state_t;

/**
 * @brief 关机触发线（IO5）预配置：弱下拉输入
 */
void power_pins_init(void);

/**
 * @brief 触发硬件关机：IO5 置输出并驱动高，外部关机电路检测到高电平断电。
 *
 * 二次确认后调用（menu 关机按钮 → 确认面板）。若外部电路未断电
 * （IO5 未接关机电路），设备会继续运行并打印日志。
 */
void power_trigger_shutdown(void);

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

/**
 * @brief 当前满电基准电压（mV）。出厂 4200；电池校准（开发调试内）后为实测值。
 */
int battery_source_full_mv(void);

/**
 * @brief 更新满电基准并持久化（电池校准成功时调用）。范围外拒绝。
 */
void battery_source_set_full_mv(int mv);

/**
 * @brief 电压→电量百分比：3.4V（0%）到满电基准（100%）线性，夹取 0..100。
 */
int battery_source_voltage_pct(int mv);
