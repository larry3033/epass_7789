/*
 * 视频数据源抽象接口
 *
 * 容器格式：AVI（RIFF/AVI，MJPEG 编码）。
 *   - flash 内嵌：sintro.avi / sloop.avi（EMBED_FILES）
 *   - SD 卡：<dir>/loop.avi + <dir>/intro.avi
 *
 * 帧数据为 baseline JPEG（4:2:0/4:4:4，尺寸固定），由 esp_new_jpeg 解码。
 * fps 从 AVI avih 头的 dwMicroSecPerFrame 读取，open 后填入 src->fps。
 */
#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct mjpeg_source mjpeg_source_t;

struct mjpeg_source {
    const char *name;                                 /*!< 源名称 */
    esp_err_t (*open)(mjpeg_source_t *src);           /*!< 打开源（之后 fps 字段有效） */
    /* 读取下一帧。返回指向帧 JPEG 数据的指针与长度。
     * 指针在下次 read_frame 前有效（flash 直接地址，或源内部缓冲）。
     * 播放结束返回 ESP_ERR_NOT_FOUND。 */
    esp_err_t (*read_frame)(mjpeg_source_t *src, const uint8_t **data, uint32_t *len);
    bool (*has_next)(mjpeg_source_t *src);            /*!< 是否还有下一帧 */
    esp_err_t (*rewind)(mjpeg_source_t *src);         /*!< 重置到开头（循环播放） */
    esp_err_t (*close)(mjpeg_source_t *src);          /*!< 释放 */
    void *ctx;                                        /*!< 源内部状态 */
    uint32_t fps;                                     /*!< 源帧率（open 后有效；0=未知，按默认 24） */
    uint32_t frame_count;                             /*!< 源总帧数（open 后有效；0=未知，用于推算时长） */
};

/* 内嵌 flash AVI 源（EMBED_FILES sintro.avi / sloop.avi） */
esp_err_t avi_source_flash_init_intro(mjpeg_source_t *src);
esp_err_t avi_source_flash_init_loop(mjpeg_source_t *src);

/* SD 卡 AVI 源（SDMMC/SDIO + FATFS），支持多实例（共享挂载，引用计数）。 */
esp_err_t avi_source_sd_init(mjpeg_source_t *src, const char *file_path);
