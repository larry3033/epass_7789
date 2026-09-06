/*
 * boot_anim.c - 开机动画（系统加载完成后播放）
 *
 * 2026-08-29 开机流程定案（用户）：开机直接白屏，等系统全部加载完成
 * （字体 + UI 构建，见 app.c app_init），然后播放开机动画，播完进入
 * 正式循环动画。播放期间锁死按键，动画结束解锁。
 *
 * 动画源优先级：
 *   1. /sd/boot/boot.avi —— 用户自定义开机动画（SD 卡直放，或经
 *      WiFi POST /api/boot.avi 上传，见 phone_sync.c）
 *   2. flash 内嵌 sintro.avi —— 默认动画（由 main1.mp4 生成，6s）
 *
 * 时长硬性要求 ≥3s（历史需求，SD 源 open 校验 frame_count/fps，
 * 不达标回退 flash 默认；flash 默认 6s 本身满足）。
 */
#include "boot_anim.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "lvgl.h"
#include "esp_lvgl_port.h"
#include "input/adc_keys.h"
#include "ui/sd_card.h"
#include "video/mjpeg_player.h"
#include "video/mjpeg_source.h"

static const char *TAG = "boot_anim";

static mjpeg_player_t *s_player    = NULL;
static lv_obj_t       *s_container = NULL;

#define BOOT_MIN_MS     3000    /* 开机动画最短时长 */
#define SD_BOOT_PATH    "/sd/boot/boot.avi"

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

void boot_anim_play(void)
{
    adc_keys_set_locked(true);
    TickType_t t0 = xTaskGetTickCount();

    lvgl_port_lock(0);

    lv_obj_t *scr = lv_screen_active();
    s_container = lv_obj_create(scr);
    lv_obj_remove_style_all(s_container);
    lv_obj_set_size(s_container, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(s_container, 0, 0);

    lv_display_t *disp = lv_display_get_default();

    /* 选源：SD 自定义动画优先（含时长校验），否则 flash 默认 */
    mjpeg_source_t src;
    bool have = false;
    uint32_t anim_ms = 0;
#if CONFIG_EPASS_MJPEG_SOURCE_SD
    if (sd_card_is_mounted()) {
        avi_source_sd_init(&src, SD_BOOT_PATH);
        if (check_duration(&src, "sd boot", &anim_ms)) {
            have = true;
        } else {
            src.close(&src);
            ESP_LOGW(TAG, "SD boot anim rejected, fallback to flash default");
        }
    }
#endif
    if (!have) {
        avi_source_flash_init_intro(&src);
        if (!check_duration(&src, "flash boot", &anim_ms)) {
            /* 内嵌默认 6s 一定达标；防御性兜底 */
            anim_ms = BOOT_MIN_MS;
        }
    }

    /* intro 播 1 次后复用同源无限循环，播放期结束后由本函数停止 */
    esp_err_t err = mjpeg_player_start(&s_player, disp, s_container, &src, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "boot anim start failed: %s", esp_err_to_name(err));
        src.close(&src);   /* 所有权仅在 ESP_OK 时转移给播放器 */
        lv_obj_delete(s_container);
        s_container = NULL;
        adc_keys_set_locked(false);
        lvgl_port_unlock();
        return;
    }

    lvgl_port_unlock();
    ESP_LOGI(TAG, "boot anim playing (%u ms, keys locked)", (unsigned)anim_ms);

    /* 锁外等待动画播完 intro 一遍（持锁 sleep 会冻结 LVGL 任务的呈现
     * 定时器）；加 300ms 余量覆盖启动延迟。 */
    vTaskDelay(pdMS_TO_TICKS(anim_ms + 300));

    /* 兜底 ≥3s（加载极快时动画也可能不足 3s） */
    uint32_t elapsed_ms = (uint32_t)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS);
    if (elapsed_ms < BOOT_MIN_MS) {
        vTaskDelay(pdMS_TO_TICKS(BOOT_MIN_MS - elapsed_ms));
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

