/*
 * sd_card.h - 共享 SD 卡挂载（引用计数）
 *
 * 整个应用共用一次挂载，Tiny TTF / 动画扫描 / MJPEG 播放
 * 都通过这个模块访问 SD 卡。
 */
#pragma once

#include "esp_err.h"
#include "hal/gpio_types.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* SDMMC 引脚（与 mjpeg_source_sd.c / anim_source.c 一致） */
#define SD_PIN_D3    GPIO_NUM_9
#define SD_PIN_CMD   GPIO_NUM_10
#define SD_PIN_CLK   GPIO_NUM_11
#define SD_PIN_D0    GPIO_NUM_12
#define SD_PIN_D1    GPIO_NUM_13
#define SD_PIN_D2    GPIO_NUM_46

#define SD_MOUNT_POINT  "/sd"

/**
 * 挂载 SD 卡（引用计数，可多次调用）。
 * 返回 ESP_OK 表示挂载成功或已挂载。
 */
esp_err_t sd_card_mount(void);

/**
 * 卸载 SD 卡（引用计数归零时才真正卸载）。
 * 应用退出前调用一次即可。
 */
esp_err_t sd_card_unmount(void);

/** SD 卡是否已挂载 */
bool sd_card_is_mounted(void);

/** SD 卡空间信息（单位：KB） */
typedef struct {
    uint64_t total_kb;
    uint64_t free_kb;
} sd_card_space_t;

/**
 * 查询 SD 卡空间信息。
 * 返回 true 表示成功，false 表示 SD 卡未挂载或查询失败。
 */
bool sd_card_get_space(sd_card_space_t *out);

#ifdef __cplusplus
}
#endif
