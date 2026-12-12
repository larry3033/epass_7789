/*
 * boot_anim.c - 开机动画（系统加载完成后播放）
 *
 * 2026-08-29 开机流程定案（用户）：开机直接白屏，等系统全部加载完成
 * （字体 + UI 构建，见 app.c app_init），然后播放开机动画，播完进入
 * 正式循环动画。播放期间锁死按键，动画结束解锁。
 *
 * 2026-09-08 两段式改造（用户）：boot 也改成「入场 + 循环」——
 *   intro 播 1 次 → loop 无限循环驻留 → 按任意物理键进主画面。
 *   intro 播放结束后按键即生效（LVGL 层仍锁到 boot 层撤除，物理键经
 *   adc_keys_get_stable_key() 轮询读取，防止按键漏给 player catcher
 *   在 boot 层下面偷呼菜单）。
 *
 * 动画源优先级（2026-09-07 用户分区迁移 + 09-08 两段式）：
 *   1. /user/boot/intro.avi + /user/boot/loop.avi —— 两段式（USB U 盘
 *      / WiFi 可达）；loop.avi 缺省时复用 intro 循环
 *   2. /user/boot/boot.avi —— 单文件（播 1 遍后复用循环；≥3s 校验）
 *   3. /sd/boot/ 同上两种
 *   4. flash 内嵌 sintro.avi —— 默认动画（由 main1.mp4 生成，6s）
 *
 * 时长校验：单文件 boot.avi 维持历史 ≥3s 要求（不达标逐级回退）；
 * 两段式 intro/loop 只做 open + 帧数校验（短入场合法，loop 驻留已
 * 消除"一闪而过"问题）。
 */
#include "boot_anim.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "lvgl.h"
#include "esp_lvgl_port.h"
#include "input/adc_keys.h"
#include "ui/sd_card.h"
#include "ui/user_storage.h"
#include "video/mjpeg_player.h"
#include "video/mjpeg_source.h"

static const char *TAG = "boot_anim";

static mjpeg_player_t *s_player    = NULL;
static lv_obj_t       *s_container = NULL;

#define BOOT_MIN_MS     3000    /* 单文件 boot.avi 最短时长 */
#define USER_BOOT_DIR   "/user/boot"
#define SD_BOOT_DIR     "/sd/boot"

/* open 源并校验时长 ≥ BOOT_MIN_MS，输出时长（ms）。校验后 rewind 复位
 * （播放器会再次 open，flash/SD 源的 open 均已做成可重入）。 */
static bool check_duration(mjpeg_source_t *src, const char *label, uint32_t *ms_out)
{
    if (src->open(src) != ESP_OK) {
        ESP_LOGW(TAG, "%s: open failed", label);
        return false;
    }
    uint32_t fps = src->fps ? src->fps : 24;
    uint32_t ms = src->frame_count > 0
                  ? (uint32_t)((uint64_t)src->frame_count * 1000 / fps) : 0;
    bool ok = ms >= BOOT_MIN_MS;
    if (!ok) {
        ESP_LOGW(TAG, "%s: too short (%u frames @ %u fps = %u ms, need >= %d)",
                 label, src->frame_count, fps, ms, BOOT_MIN_MS);
    } else {
        ESP_LOGI(TAG, "%s: %u frames @ %u fps = %u ms", label,
                 src->frame_count, fps, ms);
    }
    src->rewind(src);
    if (ok && ms_out) *ms_out = ms;
    return ok;
}

/* 在 dir 下选 boot 源：优先两段式（intro.avi 播 1 次 + loop.avi 循环，
 * loop 缺省复用 intro），否则单文件 boot.avi（≥3s 校验）。
 * 返回 true = intro 源已就绪；use_loop=true 时 loop 源也已就绪。 */
static bool boot_pick(const char *dir, const char *label,
                      mjpeg_source_t *intro, mjpeg_source_t *loop,
                      bool *use_loop, uint32_t *intro_ms)
{
    char path[48];

    /* 两段式入场段：只校验 open + 帧数（短入场合法） */
    snprintf(path, sizeof(path), "%s/intro.avi", dir);
    avi_source_sd_init(intro, path);
    bool intro_open = intro->open(intro) == ESP_OK;
    if (intro_open && intro->frame_count > 0) {
        uint32_t fps = intro->fps ? intro->fps : 24;
        *intro_ms = (uint32_t)((uint64_t)intro->frame_count * 1000 / fps);
        intro->rewind(intro);

        /* 循环段：缺省复用 intro（use_loop=false） */
        snprintf(path, sizeof(path), "%s/loop.avi", dir);
        avi_source_sd_init(loop, path);
        if (loop->open(loop) == ESP_OK && loop->frame_count > 0) {
            loop->rewind(loop);
            *use_loop = true;
            ESP_LOGI(TAG, "%s: two-part, intro %u ms + loop (%u frames)",
                     label, *intro_ms, loop->frame_count);
        } else {
            ESP_LOGI(TAG, "%s: intro only (%u ms, loop reuse)", label, *intro_ms);
        }
        return true;
    }
    if (intro_open) intro->close(intro);   /* 0 帧：弃用（close 对 open 失败也安全） */

    /* 单文件：历史 ≥3s 校验 */
    snprintf(path, sizeof(path), "%s/boot.avi", dir);
    avi_source_sd_init(intro, path);
    *use_loop = false;
    if (check_duration(intro, label, intro_ms)) {
        return true;
    }
    intro->close(intro);
    return false;
}

void boot_anim_play(void (*start_main_cb)(void))
{
    adc_keys_set_locked(true);

    lvgl_port_lock(0);

    lv_obj_t *scr = lv_screen_active();
    s_container = lv_obj_create(scr);
    lv_obj_remove_style_all(s_container);
    lv_obj_set_size(s_container, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_container, 0, 0);

    lv_display_t *disp = lv_display_get_default();

    /* 选源：内置用户分区 → SD（两段式/单文件，含时长校验），否则 flash 默认 */
    mjpeg_source_t src, loop_src;
    bool have = false, use_loop = false;
    uint32_t intro_ms = 0;
#if CONFIG_EPASS_MJPEG_SOURCE_SD
    /* 内置用户分区源与 SD 源共用 avi_source_sd（FILE* 读取，路径无关） */
    if (!have && user_storage_is_mounted()) {
        have = boot_pick(USER_BOOT_DIR, "user boot", &src, &loop_src, &use_loop, &intro_ms);
    }
    if (!have && sd_card_is_mounted()) {
        have = boot_pick(SD_BOOT_DIR, "sd boot", &src, &loop_src, &use_loop, &intro_ms);
    }
#endif
    if (!have) {
        avi_source_flash_init_intro(&src);
        use_loop = false;
        if (!check_duration(&src, "flash boot", &intro_ms)) {
            /* 内嵌默认 6s 一定达标；防御性兜底 */
            intro_ms = BOOT_MIN_MS;
        }
    }

    /* intro 播 1 次 → loop 无限循环驻留（loop=NULL 时复用 intro） */
    esp_err_t err = mjpeg_player_start(&s_player, disp, s_container, &src,
                                       use_loop ? &loop_src : NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "boot anim start failed: %s", esp_err_to_name(err));
        src.close(&src);   /* 所有权仅在 ESP_OK 时转移给播放器 */
        if (use_loop) loop_src.close(&loop_src);
        lv_obj_delete(s_container);
        s_container = NULL;
        adc_keys_set_locked(false);
        lvgl_port_unlock();
        return;
    }

    lvgl_port_unlock();
    ESP_LOGI(TAG, "boot intro playing (%u ms, keys locked)", (unsigned)intro_ms);

    /* 锁外等 intro 播完（持锁 sleep 会冻结 LVGL 任务的呈现定时器）；
     * 加 300ms 余量覆盖启动延迟。 */
    vTaskDelay(pdMS_TO_TICKS(intro_ms + 300));

    /* loop 循环驻留：intro 播完即解锁（按任意物理键进主画面）。轮询读
     * 物理键（锁定状态也有效）；LVGL 层保持锁到 boot 层撤除，按键不会
     * 漏进 UI。intro 期间按住的键会立即触发（按住跳过）。 */
    ESP_LOGI(TAG, "boot loop active, any key to continue");
    while (adc_keys_get_stable_key() == EPASS_KEY_NONE) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    /* 主播放器先起播，再撤 boot 层：boot img 全屏盖在最上层，主播放器的
     * 加载/解码首帧过程用户无感；首帧呈现后才停 boot 播放器并删容器，
     * 切换瞬间露出的是已就绪的画面。若先删容器再起播，中间 60~100ms
     * 的加载间隙会被 LVGL 渲染成白底帧 —— 屏幕闪一下（2026-09-08 修复）。
     *
     * player_start 必须持锁调用（内部 stop_playback 的 unlock/lock 平衡
     * 依赖调用方持锁）；持锁起播期间 boot 画面短暂定格属预期（不闪）。
     * 等首帧的 sleep 必须放锁外（持锁 sleep 会冻结呈现定时器）。 */
    if (start_main_cb) {
        lvgl_port_lock(0);
        start_main_cb();
        lvgl_port_unlock();
        /* 首帧呈现约 60~100ms（源 open + 解码 + 首个 timer 周期），留余量 */
        vTaskDelay(pdMS_TO_TICKS(250));
    }

    /* 停止播放器：mjpeg_player_stop 内部自管 LVGL 锁（拿锁删 timer/img），
     * 此处处于锁外直接调用即可 */
    mjpeg_player_stop(s_player);
    s_player = NULL;
    lvgl_port_lock(0);

    if (s_container) {
        lv_obj_delete(s_container);
        s_container = NULL;
    }
    lvgl_port_unlock();
    adc_keys_set_locked(false);
    ESP_LOGI(TAG, "boot anim finished, keys unlocked");
}
