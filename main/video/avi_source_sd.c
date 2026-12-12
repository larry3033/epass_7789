/*
 * AVI 文件数据源（FATFS 流式读取：SD 卡 SDMMC 或内置 /user 分区）
 *
 * 支持多实例：每份 init 分配独立 ctx。挂载状态由 sd_card / user_storage
 * 模块统一管理。文件路径由调用方通过 avi_source_sd_init 传入；
 * 路径前缀 /user/ → 内置用户分区，其余 → SD 卡。
 *
 * AVI 容器解析见 avi_source_flash.c 头注释。本版用 fseek/fread 流式扫描：
 * open 时定位 movi 偏移 + 读 avih 取 fps；read_frame 顺序读 '##dc' chunk。
 */
#include "mjpeg_source.h"

#if CONFIG_EPASS_MJPEG_SOURCE_SD

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "esp_log.h"
#include "ui/sd_card.h"
#include "ui/user_storage.h"

static const char *TAG = "avi_sd";

#define AVI_SD_MAX_FRAME   (64 * 1024)   /* 单帧 JPEG 上限：240×320 baseline 约 10-30KB，留余量 */

typedef struct {
    FILE *fp;
    char  path[128];
    uint32_t frame_count;
    uint32_t frame_index;
    uint32_t fps;
    long    movi_start;      /* movi 内首个 chunk 的文件偏移 */
    long    cursor;          /* 当前文件偏移 */
    uint8_t *buf;            /* 帧数据缓冲（预分配） */
    uint32_t buf_cap;
} avi_sd_ctx_t;

/* ---- RIFF 辅助（与 flash 版一致，独立复制避免跨文件符号耦合） ---- */

static inline uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline bool fourcc_eq(const uint8_t *p, const char *s)
{
    return memcmp(p, s, 4) == 0;
}

/* 源文件所在卷是否仍可用：/user/ → 内置用户分区（常驻，几乎恒真），
 * 其余（/sd）→ SD 卡（可热拔）。SD 拔出后避免对失效 FILE* 做 IO。 */
static bool fs_available(const avi_sd_ctx_t *c)
{
    if (strncmp(c->path, "/user/", 6) == 0) return user_storage_is_mounted();
    return sd_card_is_mounted();
}

/* 从 fp 当前位置读 n 字节到 buf，失败返回 false。
 * 卷被卸载（SD 拔出）时 fread 会失败，统一由本函数转 bool。 */
static bool read_at(avi_sd_ctx_t *c, long off, void *buf, size_t n)
{
    if (!fs_available(c)) return false;
    if (fseek(c->fp, off, SEEK_SET) != 0) return false;
    return fread(buf, 1, n, c->fp) == n;
}

/* 解析 hdrl 内容取 fps（payload 指向 hdrl 内容起始，不含 'LIST'/'hdrl' 头）。
 * hdrl 内容已读到内存（小，通常 < 1KB）。 */
static bool parse_hdrl_buf(const uint8_t *p, size_t size, uint32_t *fps, uint32_t *frame_count)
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
                *fps = (1000000 + us_per_frame / 2) / us_per_frame;
            }
            if (csz >= 20) {
                *frame_count = rd_u32(data + 16);
            }
            return true;
        }
        cur = next;
    }
    return false;
}

/* ---- source 接口 ---- */

static esp_err_t sd_open(mjpeg_source_t *src)
{
    avi_sd_ctx_t *c = src->ctx;

    /* 防御重复 open（boot_anim 时长校验 + 播放器启动会各 open 一次同一源）：
     * 释放旧资源，避免 FILE 指针与缓冲泄漏 */
    if (c->fp) {
        if (fs_available(c)) fclose(c->fp);
        c->fp = NULL;
    }
    if (c->buf) {
        free(c->buf);
        c->buf = NULL;
    }

    c->buf_cap = AVI_SD_MAX_FRAME;
    c->buf = malloc(c->buf_cap);
    if (!c->buf) return ESP_ERR_NO_MEM;

    if (!fs_available(c)) {
        ESP_LOGE(TAG, "volume not mounted, cannot open %s", c->path);
        free(c->buf);
        c->buf = NULL;
        return ESP_ERR_NOT_FOUND;
    }

    c->fp = fopen(c->path, "rb");
    if (!c->fp) {
        ESP_LOGE(TAG, "cannot open %s", c->path);
        free(c->buf);
        c->buf = NULL;
        return ESP_ERR_NOT_FOUND;
    }

    /* 顶层流式扫描：每次读 8 字节 chunk 头，按 size fseek 跳到下一 chunk */
    uint8_t hdr[12];
    if (!read_at(c, 0, hdr, 12) ||
        !fourcc_eq(hdr, "RIFF") || !fourcc_eq(hdr + 8, "AVI ")) {
        ESP_LOGE(TAG, "not RIFF/AVI: %s", c->path);
        fclose(c->fp);
        c->fp = NULL;
        free(c->buf);
        c->buf = NULL;
        return ESP_ERR_INVALID_ARG;
    }

    long cur = 12;
    long file_end;  /* RIFF 内容结束位置（size 字段+8） */
    {
        uint8_t szb[4];
        if (!read_at(c, 4, szb, 4)) { fclose(c->fp); c->fp = NULL; free(c->buf); c->buf = NULL; return ESP_FAIL; }
        uint32_t riff_sz = rd_u32(szb);
        file_end = (long)8 + (long)riff_sz;
        if (file_end <= 12) file_end = 1 << 30;   /* 兜底：异常时按文件实际大小扫描 */
    }

    uint32_t fps = 0;
    uint32_t fc = 0;
    long movi = -1;

    /* 限制扫描范围避免坏文件死循环（最多扫前 64KB 头部） */
    while (cur + 8 <= file_end && cur < 65536) {
        uint8_t ch[8];
        if (!read_at(c, cur, ch, 8)) break;
        uint32_t csz = rd_u32(ch + 4);
        long payload = cur + 8;
        long next = payload + csz;
        if (csz & 1) next++;

        if (fourcc_eq(ch, "LIST") && csz >= 4) {
            uint8_t type[4];
            if (!read_at(c, payload, type, 4)) break;
            if (fourcc_eq(type, "hdrl")) {
                /* hdrl 通常 < 1KB，整块读到栈缓冲解析 */
                size_t inner = csz - 4;
                if (inner > 8192) inner = 8192;   /* 防御性截断 */
                uint8_t *hbuf = malloc(inner);
                if (hbuf) {
                    if (read_at(c, payload + 4, hbuf, inner)) {
                        parse_hdrl_buf(hbuf, inner, &fps, &fc);
                    }
                    free(hbuf);
                }
            } else if (fourcc_eq(type, "movi")) {
                movi = payload + 4;
                break;   /* 找到 movi 即可，后续由 read_frame 流式扫描 */
            }
        }
        cur = next;
    }

    if (movi < 0) {
        ESP_LOGE(TAG, "no movi LIST in %s", c->path);
        fclose(c->fp);
        c->fp = NULL;
        free(c->buf);
        c->buf = NULL;
        return ESP_FAIL;
    }

    c->movi_start = movi;
    c->cursor = movi;
    c->frame_count = fc;
    c->frame_index = 0;
    c->fps = fps;
    src->fps = fps;
    src->frame_count = fc;
    ESP_LOGI(TAG, "file source: %u frames, %u fps from %s", fc, fps, c->path);
    return ESP_OK;
}

static esp_err_t sd_read_frame(mjpeg_source_t *src, const uint8_t **data, uint32_t *len)
{
    avi_sd_ctx_t *c = src->ctx;
    if (!c->fp) return ESP_ERR_NOT_FOUND;
    if (!fs_available(c)) {
        ESP_LOGW(TAG, "volume removed during read");
        return ESP_ERR_NOT_FOUND;
    }

    /* 流式扫描 movi 内 chunk，找下一个视频帧 */
    while (true) {
        uint8_t ch[8];
        if (!read_at(c, c->cursor, ch, 8)) return ESP_ERR_NOT_FOUND;
        uint32_t csz = rd_u32(ch + 4);
        long payload = c->cursor + 8;
        long next = payload + csz;
        if (csz & 1) next++;

        /* 'rec ' 子 LIST：跳过 12 字节头继续扫 */
        if (fourcc_eq(ch, "LIST") && csz >= 4) {
            c->cursor = payload + 4;
            continue;
        }

        /* 视频帧 '##dc' / '##db' */
        if ((ch[2] == 'd') && (ch[3] == 'c' || ch[3] == 'b') && csz > 0) {
            if (csz > c->buf_cap) {
                ESP_LOGE(TAG, "frame too large: %u", csz);
                return ESP_ERR_INVALID_SIZE;
            }
            if (!read_at(c, payload, c->buf, csz)) return ESP_ERR_NOT_FOUND;
            c->cursor = next;
            c->frame_index++;
            *data = c->buf;
            *len = csz;
            return ESP_OK;
        }

        c->cursor = next;
    }
}

static bool sd_has_next(mjpeg_source_t *src)
{
    return true;
}

static esp_err_t sd_rewind(mjpeg_source_t *src)
{
    avi_sd_ctx_t *c = src->ctx;
    if (!fs_available(c)) {
        ESP_LOGW(TAG, "volume unmounted, cannot rewind");
        return ESP_FAIL;
    }
    c->cursor = c->movi_start;
    c->frame_index = 0;
    return ESP_OK;
}

static esp_err_t sd_close(mjpeg_source_t *src)
{
    avi_sd_ctx_t *c = src->ctx;
    if (!c) return ESP_OK;   /* 已关过：幂等，与 flash 版一致 */
    if (c->fp) {
        if (fs_available(c)) {
            fclose(c->fp);
        }
        c->fp = NULL;
    }
    if (c->buf) {
        free(c->buf);
        c->buf = NULL;
    }
    free(c);
    src->ctx = NULL;
    return ESP_OK;
}

esp_err_t avi_source_sd_init(mjpeg_source_t *src, const char *file_path)
{
    if (!file_path || !file_path[0]) return ESP_ERR_INVALID_ARG;

    avi_sd_ctx_t *c = calloc(1, sizeof(avi_sd_ctx_t));
    if (!c) return ESP_ERR_NO_MEM;

    snprintf(c->path, sizeof(c->path), "%s", file_path);
    src->name = "sd";
    src->open = sd_open;
    src->read_frame = sd_read_frame;
    src->has_next = sd_has_next;
    src->rewind = sd_rewind;
    src->close = sd_close;
    src->ctx = c;
    src->fps = 0;
    return ESP_OK;
}

#else  /* CONFIG_EPASS_MJPEG_SOURCE_SD */

/* SD 源功能被禁用（Kconfig 关闭）：提供空实现避免链接错误 */
#include "esp_log.h"

esp_err_t avi_source_sd_init(mjpeg_source_t *src, const char *file_path)
{
    (void)src;
    (void)file_path;
    ESP_LOGE("avi_sd", "SD source disabled (CONFIG_EPASS_MJPEG_SOURCE_SD=n)");
    return ESP_ERR_NOT_SUPPORTED;
}

#endif  /* CONFIG_EPASS_MJPEG_SOURCE_SD */
