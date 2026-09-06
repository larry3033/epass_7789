/*
 * 内嵌 flash AVI 数据源（RIFF/AVI 容器，MJPEG 编码）
 *
 * 通过 EMBED_FILES 嵌入固件：
 *   - sintro.avi → 开机动画 + 默认循环动画（boot 结束后同一内容循环，
 *     故 intro/loop 共用同一份内嵌数据，节省 flash）
 *
 * XIP 直接读取（零拷贝）。支持多实例：每次 init 分配独立 ctx。
 *
 * AVI RIFF 结构：
 *   RIFF <size> 'AVI '
 *     LIST <size> 'hdrl'
 *       'avih' <size=56> <MainAVIHeader>  (dwMicroSecPerFrame@0, dwTotalFrames@16)
 *       LIST <size> 'strl'                (流描述，可多个)
 *         'strh' <size=56> <AVIStreamHeader>
 *         'strf' <size=40> <BITMAPINFOHEADER>  (biCompression='MJPG')
 *     LIST <size> 'movi'
 *       '00dc' <size> <jpeg>              (视频帧；'##dc'=压缩 '##db'=未压缩)
 *       '01wb' <size> <audio>             (音频数据，跳过)
 *       LIST <size> 'rec ' ...            (可选：分组打包，递归处理)
 *     'idx1' <size> ...                   (可选索引，忽略)
 *
 * chunk 对齐：size 为奇数时有 1 字节 padding 到偶数地址。
 */
#include "mjpeg_source.h"

#include <stdlib.h>
#include <string.h>
#include "esp_log.h"

static const char *TAG = "avi_flash";

/* EMBED_FILES 生成的符号（intro/loop 共用 sintro.avi） */
extern const uint8_t sintro_avi_start[] asm("_binary_sintro_avi_start");
extern const uint8_t sintro_avi_end[]   asm("_binary_sintro_avi_end");

typedef struct {
    const uint8_t *base;            /*!< 容器起始 */
    uint32_t size;                  /*!< 容器总字节数 */
    uint32_t frame_count;           /*!< avih 声明的总帧数（仅日志用，循环靠 read_frame 返回 NOT_FOUND） */
    uint32_t frame_index;           /*!< 当前帧序号 */
    const uint8_t *movi_start;      /*!< movi LIST 内容起始（第一个 chunk 的 FourCC） */
    const uint8_t *cursor;          /*!< 当前读位置 */
} avi_flash_ctx_t;

/* ---- RIFF 辅助 ---- */

static inline uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline bool fourcc_eq(const uint8_t *p, const char *s)
{
    return memcmp(p, s, 4) == 0;
}

/* 解析 hdrl 内容，提取 fps 与 frame_count。
 * hdrl 内首个 'avih' chunk 即主头；后续 LIST 'strl' 是流描述，忽略。 */
static bool parse_hdrl(const uint8_t *p, size_t size, uint32_t *fps, uint32_t *frame_count)
{
    const uint8_t *cur = p;
    const uint8_t *end = p + size;
    while (cur + 8 <= end) {
        uint32_t csz = rd_u32(cur + 4);
        const uint8_t *data = cur + 8;
        const uint8_t *next = data + csz;
        if (csz & 1) next++;

        if (fourcc_eq(cur, "avih") && csz >= 4) {
            uint32_t us_per_frame = rd_u32(data);
            if (us_per_frame > 0) {
                /* 四舍五入：24fps→41666us→1000000/41666=23.99→24；30fps→33333→30.00 */
                *fps = (1000000 + us_per_frame / 2) / us_per_frame;
            }
            if (csz >= 20) {
                *frame_count = rd_u32(data + 16);   /* dwTotalFrames */
            }
            return true;
        }
        cur = next;
    }
    return false;
}

/* 在容器内定位 movi LIST 内容起始；同时顺路解析 hdrl 取 fps。
 * 顶层遍历 RIFF chunk：'RIFF' 头 12 字节后是一串 chunk。 */
static esp_err_t avi_parse(avi_flash_ctx_t *c, uint32_t *fps_out)
{
    const uint8_t *p = c->base;
    size_t size = c->size;
    if (size < 12 || !fourcc_eq(p, "RIFF") || !fourcc_eq(p + 8, "AVI ")) {
        ESP_LOGE(TAG, "not RIFF/AVI");
        return ESP_ERR_INVALID_ARG;
    }

    const uint8_t *cur = p + 12;
    const uint8_t *end = p + size;
    uint32_t fps = 0;
    uint32_t fc = 0;
    const uint8_t *movi = NULL;

    while (cur + 8 <= end) {
        uint32_t csz = rd_u32(cur + 4);
        const uint8_t *data = cur + 8;
        const uint8_t *next = data + csz;
        if (csz & 1) next++;

        if (fourcc_eq(cur, "LIST") && csz >= 4) {
            if (fourcc_eq(data, "hdrl")) {
                parse_hdrl(data + 4, csz - 4, &fps, &fc);
            } else if (fourcc_eq(data, "movi")) {
                movi = data + 4;
            }
        }
        cur = next;
    }

    if (!movi) {
        ESP_LOGE(TAG, "no movi LIST");
        return ESP_FAIL;
    }
    c->movi_start = movi;
    c->cursor = movi;
    c->frame_count = fc;
    c->frame_index = 0;
    *fps_out = fps;
    return ESP_OK;
}

/* ---- source 接口 ---- */

static esp_err_t flash_open(mjpeg_source_t *src)
{
    avi_flash_ctx_t *c = src->ctx;
    uint32_t fps = 0;
    esp_err_t err = avi_parse(c, &fps);
    if (err != ESP_OK) return err;
    if (fps == 0) fps = 24;
    src->fps = fps;
    src->frame_count = c->frame_count;
    ESP_LOGI(TAG, "flash source: %u frames, %u fps, %u bytes",
             c->frame_count, fps, c->size);
    return ESP_OK;
}

/* 在 movi 内从 cursor 扫描下一个视频帧。
 * 视频帧 FourCC：'##dc'（压缩）或 '##db'（未压缩）。
 * 跳过音频 '##wb' / 索引 'idx1' / 未知 chunk；递归进入 'rec ' 子 LIST。 */
static esp_err_t flash_read_frame(mjpeg_source_t *src, const uint8_t **data, uint32_t *len)
{
    avi_flash_ctx_t *c = src->ctx;
    const uint8_t *cur = c->cursor;
    const uint8_t *end = c->base + c->size;

    while (cur + 8 <= end) {
        uint32_t csz = rd_u32(cur + 4);
        const uint8_t *payload = cur + 8;
        const uint8_t *next = payload + csz;
        if (csz & 1) next++;

        /* 'rec ' 是 movi 内的子 LIST（把音视频帧打包成一组），跳过其 12 字节头继续扫 */
        if (fourcc_eq(cur, "LIST") && csz >= 4 && fourcc_eq(payload, "rec ")) {
            cur = payload + 4;
            continue;
        }

        /* 视频帧：第 3/4 字节为 'dc' 或 'db'（'##dc'/'##db'） */
        if ((cur[2] == 'd') && (cur[3] == 'c' || cur[3] == 'b') && csz > 0) {
            c->cursor = next;
            c->frame_index++;
            *data = payload;
            *len = csz;
            return ESP_OK;
        }

        cur = next;
    }
    return ESP_ERR_NOT_FOUND;
}

static bool flash_has_next(mjpeg_source_t *src)
{
    /* 简化：永远返回 true，靠 read_frame 返回 NOT_FOUND 触发循环 */
    return true;
}

static esp_err_t flash_rewind(mjpeg_source_t *src)
{
    avi_flash_ctx_t *c = src->ctx;
    c->cursor = c->movi_start;
    c->frame_index = 0;
    return ESP_OK;
}

static esp_err_t flash_close(mjpeg_source_t *src)
{
    avi_flash_ctx_t *c = src->ctx;
    if (c) {
        free(c);
        src->ctx = NULL;
    }
    return ESP_OK;
}

static esp_err_t flash_init_common(mjpeg_source_t *src, const char *name,
                                   const uint8_t *start, const uint8_t *end)
{
    avi_flash_ctx_t *c = calloc(1, sizeof(avi_flash_ctx_t));
    if (!c) return ESP_ERR_NO_MEM;
    c->base = start;
    c->size = (uint32_t)(end - start);
    src->name = name;
    src->open = flash_open;
    src->read_frame = flash_read_frame;
    src->has_next = flash_has_next;
    src->rewind = flash_rewind;
    src->close = flash_close;
    src->ctx = c;
    src->fps = 0;
    return ESP_OK;
}

esp_err_t avi_source_flash_init_intro(mjpeg_source_t *src)
{
    return flash_init_common(src, "flash_intro", sintro_avi_start, sintro_avi_end);
}

esp_err_t avi_source_flash_init_loop(mjpeg_source_t *src)
{
    /* 默认循环动画与开机动画同源（boot 结束后同一内容无限循环） */
    return flash_init_common(src, "flash_loop", sintro_avi_start, sintro_avi_end);
}
