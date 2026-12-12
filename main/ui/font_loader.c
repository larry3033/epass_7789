/*
 * font_loader.c - 字体加载器（Tiny TTF 按需渲染）
 *
 * 字体来源优先级（2026-09-07 用户分区迁移定案）：
 *   1. /user/fonts/ 下存在 .ttf → 使用内置 flash 用户分区字库（全量）
 *   2. /sd/fonts/ 下存在 .ttf → 使用 SD 卡字库
 *   3. 否则 → flash 内嵌 APHT_mini.ttf 子集字库（EMBED_FILES，XIP 直读；
 *      覆盖 UI 全部文案，用户内容无全量字库时显示豆腐块）
 *
 * 两种来源都经 LVGL Tiny TTF 渲染器（stb_truetype）按需渲染，字形位图缓存
 * 在堆上（每种尺寸 CACHE_GLYPH_CNT 个）。不再使用 lv_font_conv 生成的
 * 子集位图字库 —— 任意字符（SD 动画目录名 / 设备名 / meta 简介）都能显示。
 *
 * 外部字体在 font_loader_init 内一次性整读进 PSRAM（上限 4MB），
 * 渲染期零外部 IO（避免 Tiny TTF file 模式的 FATFS 细粒度 seek 死锁，见下）。
 * 加载在 app_init（白屏阶段）同步完成。
 */
#include "font_loader.h"

#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <dirent.h>
#include <sys/stat.h>
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "sd_card.h"
#include "user_storage.h"

static const char *TAG = "font_loader";

/* app.c 暴露的可变字体包装（本模块负责填充；须非 static） */
extern lv_font_t s_font_small;
extern lv_font_t s_font_big;

/* EMBED_FILES 嵌入的 APHT_mini.ttf 子集字库（tools/ 脚本生成；XIP：flash
 * 只读映射区零拷贝直读）。全量 APHT.ttf 经 /api/font 上传到 /user/fonts/。 */
extern const uint8_t APHT_mini_ttf_start[] asm("_binary_APHT_mini_ttf_start");
extern const uint8_t APHT_mini_ttf_end[]   asm("_binary_APHT_mini_ttf_end");

#define FONT_SMALL_PX   16      /* 小号：菜单项/动画名/提示文字 */
#define FONT_BIG_PX     24      /* 大号：标题 */
#define CACHE_GLYPH_CNT 128     /* 每种尺寸的字形缓存数（与旧 sd_font 一致） */
#define USER_FONT_DIR   "/user/fonts"
#define SD_FONT_DIR     "/sd/fonts"
/* 外部字体装入 PSRAM 的上限：8MB PSRAM 需留给视频缓冲/解码，超过回退内嵌 */
#define FONT_EXT_MAX_BYTES (4 * 1024 * 1024)

/* LVGL POSIX FS 盘符 = 'P'（见 sdkconfig CONFIG_LV_FS_POSIX_LETTER=80），
 * 设备路径 /sd/... 对应 LVGL 路径 P:/sd/... */
#define LV_FS_PREFIX    "P:"

/* 字体目录内的候选文件名（按序探测，命中即用；APHT.ttf 优先保持同名） */
static const char *s_sd_candidates[] = { "APHT.ttf", "apht.ttf", "simhei.ttf", NULL };

static char s_desc[192] = "none";

static bool file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* 在指定字体目录（/user/fonts 或 /sd/fonts）下找一个 TTF：先试固定候选名，
 * 再扫目录里任意 .ttf/.otf。找到返回 true 并把设备路径写入 out。 */
static bool find_font_in_dir(const char *dir, char *out, size_t out_size)
{
    for (int i = 0; s_sd_candidates[i]; i++) {
        int n = snprintf(out, out_size, "%s/%s", dir, s_sd_candidates[i]);
        if (n > 0 && (size_t)n < out_size && file_exists(out)) return true;
    }

    DIR *d = opendir(dir);
    if (!d) return false;
    struct dirent *e;
    bool found = false;
    while ((e = readdir(d)) != NULL) {
        size_t len = strlen(e->d_name);
        if (len < 4) continue;
        const char *ext = e->d_name + len - 4;
        bool ttf = strcasecmp(ext, ".ttf") == 0;
        bool otf = strcasecmp(ext, ".otf") == 0;
        if (!ttf && !otf) continue;
        int n = snprintf(out, out_size, "%s/%s", dir, e->d_name);
        if (n > 0 && (size_t)n < out_size && file_exists(out)) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

bool font_loader_init(void)
{
    char ext_path[160];
    /* 字体目录优先级：/user/fonts（内置分区，全量字库）> /sd/fonts */
    const char *src_dir = NULL;
    if (user_storage_is_mounted() &&
        find_font_in_dir(USER_FONT_DIR, ext_path, sizeof(ext_path))) {
        src_dir = USER_FONT_DIR;
    } else if (sd_card_is_mounted() &&
               find_font_in_dir(SD_FONT_DIR, ext_path, sizeof(ext_path))) {
        src_dir = SD_FONT_DIR;
    }
    bool use_ext = src_dir != NULL;

    lv_font_t *f16 = NULL;
    lv_font_t *f24 = NULL;

    if (use_ext) {
        /* 外部字体（/user 优先）整读进 PSRAM 后用 data 模式渲染。
         * ⚠️ 不用 lv_tiny_ttf_create_file_ex（Tiny TTF file 流式模式）：
         *    stb 渲染期经 LVGL FS/VFS/FATFS 做海量细粒度 seek/read，
         *    taskLVGL 渲染字形时最终死锁在 f_lseek（2026-08-29 实测卡死，
         *    taskLVGL 持 LVGL 锁等 FATFS → main 等锁 → 全系统冻结）。
         *    改为 boot 阶段一次性读入，渲染期零外部 IO。 */
        size_t fsz = 0;
        struct stat st;
        if (stat(ext_path, &st) == 0) fsz = (size_t)st.st_size;
        uint8_t *ttf_data = NULL;
        if (fsz > 0 && fsz <= FONT_EXT_MAX_BYTES) {
            ttf_data = heap_caps_malloc(fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
        if (ttf_data) {
            FILE *fp = fopen(ext_path, "rb");
            if (fp) {
                size_t got = fread(ttf_data, 1, fsz, fp);
                fclose(fp);
                if (got == fsz) {
                    ESP_LOGI(TAG, "ext font loaded: %s (%u bytes, PSRAM)",
                             ext_path, (unsigned)fsz);
                    f16 = lv_tiny_ttf_create_data_ex(ttf_data, fsz, FONT_SMALL_PX,
                                                     LV_FONT_KERNING_NORMAL, CACHE_GLYPH_CNT);
                    f24 = lv_tiny_ttf_create_data_ex(ttf_data, fsz, FONT_BIG_PX,
                                                     LV_FONT_KERNING_NORMAL, CACHE_GLYPH_CNT);
                    if (f16 && f24) {
                        /* ⚠️ 必须复制到 app.c 的可变包装再返回（与内嵌路径一致）：
                         * 否则 s_font_small/big 的回调为 NULL，首个字形渲染即
                         * InstrFetchProhibited panic（2026-09-07 /user 字体
                         * 首次真加载成功时暴露；此前 SD simhei 9.7MB 超限
                         * 回退，该分支从未成功执行过）。 */
                        s_font_small = *f16;
                        s_font_big   = *f24;
                        snprintf(s_desc, sizeof(s_desc), "%s", ext_path);
                        ESP_LOGI(TAG, "fonts ready: 16px (line_height=%d) + 24px (line_height=%d), src=%s",
                                 f16->line_height, f24->line_height, s_desc);
                        return true;
                    }
                    /* 创建失败（坏字体）：释放回退内嵌 */
                    ESP_LOGW(TAG, "ext font create failed, fallback to embedded");
                    if (f16) lv_tiny_ttf_destroy(f16);
                    if (f24) lv_tiny_ttf_destroy(f24);
                    f16 = f24 = NULL;
                }
            }
            /* 走到这里 = 读取/创建失败：释放缓冲回退内嵌（成功路径已 return） */
            heap_caps_free(ttf_data);
        } else {
            ESP_LOGW(TAG, "ext font %s: %u bytes (limit %u, PSRAM) — fallback to embedded",
                     ext_path, (unsigned)fsz, (unsigned)FONT_EXT_MAX_BYTES);
        }
        /* 外部读取失败/超大/坏字体：继续走内嵌子集 */
    }

    if (!use_ext) {
        ESP_LOGI(TAG, "using embedded APHT_mini.ttf subset (%u bytes)",
                 (unsigned)(APHT_mini_ttf_end - APHT_mini_ttf_start));
    }
    size_t sz = (size_t)(APHT_mini_ttf_end - APHT_mini_ttf_start);
    f16 = lv_tiny_ttf_create_data_ex(APHT_mini_ttf_start, sz, FONT_SMALL_PX,
                                     LV_FONT_KERNING_NORMAL, CACHE_GLYPH_CNT);
    f24 = lv_tiny_ttf_create_data_ex(APHT_mini_ttf_start, sz, FONT_BIG_PX,
                                     LV_FONT_KERNING_NORMAL, CACHE_GLYPH_CNT);

    if (!f16 || !f24) {
        ESP_LOGE(TAG, "TTF create failed (16px=%d, 24px=%d)", f16 != NULL, f24 != NULL);
        if (f16) lv_tiny_ttf_destroy(f16);
        if (f24) lv_tiny_ttf_destroy(f24);
        /* 兜底：LVGL 内置默认字体（MontSerrat 14），避免半初始化字体被 UI 引用 */
        s_font_small = *lv_font_get_default();
        s_font_big   = *lv_font_get_default();
        snprintf(s_desc, sizeof(s_desc), "lvgl-default");
        return false;
    }

    /* 复制字体结构体到可变包装（menu/player 经 app_font_* 取用）。
     * Tiny TTF 的内部状态挂在结构体字段（user_data/dsc）上，复制后两份
     * 结构体共享同一份状态 —— 只要原指针不再 destroy 即安全（本模块从不销毁）。 */
    s_font_small = *f16;
    s_font_big   = *f24;

    snprintf(s_desc, sizeof(s_desc), "flash:APHT_mini.ttf");
    ESP_LOGI(TAG, "fonts ready: 16px (line_height=%d) + 24px (line_height=%d), src=%s",
             s_font_small.line_height, s_font_big.line_height, s_desc);
    return true;
}

const char *font_loader_source(void)
{
    return s_desc;
}
