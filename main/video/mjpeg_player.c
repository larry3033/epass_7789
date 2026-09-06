/*
 * MJPEG 播放器实现（两段式）
 *
 * 架构：解码任务（CPU1）用 esp_new_jpeg 解码 → RGB565 双缓冲 ping-pong
 *       → LVGL 全屏 lv_image（NO_COPY 直接引用缓冲）→ 现有 flush 路径显示。
 *
 * 两段式：intro 源只播 1 次（读到 ESP_ERR_NOT_FOUND 即切换）→ loop 源无限循环
 *       （loop 为 NULL 时复用 intro）。切换源时若尺寸变化会重分配缓冲。
 *
 * 三缓冲流水线：解码任务写 buf[wr]，写完原子发布 present_idx，由 LVGL 呈现定时器
 * "最新优先"取走（LVGL 落后时跳中间帧）。写槽在循环顶部与 last_presented 比对，
 * 冲突时等待 presenter 切走（防覆盖正在刷屏的缓冲）；解码快于呈现时自然丢帧（符合预期）。
 */
#include "mjpeg_player.h"

#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_jpeg_dec.h"
#include "esp_lvgl_port.h"

static const char *TAG = "mjpeg";

#define MJPEG_PLAYER_MAGIC     0x4D4A5047  /* "MJPG" — 结构体完整性校验 */
#define MJPEG_DEFAULT_FPS      24          /* 源未声明 fps 时的默认值 */
#define MJPEG_WDT_FEED_US      1000        /* 落后时的最小阻塞时长：喂 core1 IDLE 任务看门狗 */
#define MJPEG_DEC_TASK_PRIO    10
#define MJPEG_DEC_TASK_STACK   12288
#define FRAME_RING             3        /* 帧缓冲环形数：解码/呈现解耦后的流水线深度 */

/* 帧率限制器：防止掉帧时进度跳跃。
 * - 目标帧率通过 frame_period_us 控制上限
 * - 当解码落后 >1 帧周期时标记 limited，并重置时钟防止追赶爆发
 * - 维护指数平滑 FPS 估计 */
typedef struct {
    int64_t  next_frame_time;       /*!< 下一帧的理想呈现时刻（us） */
    int64_t  frame_period_us;       /*!< 目标帧间隔 */
    int64_t  frame_time_us;         /*!< 上一帧的实际生成耗时（us） */
    int64_t  last_present_time;     /*!< 上一帧呈现时刻 */
    bool     limited;               /*!< 当前是否受限于实际解码速率 */
    float    current_fps;           /*!< 指数平滑 FPS */
    float    instant_fps;           /*!< 目标帧率的固定值（省每帧软浮点除法，无 FPU） */
    uint32_t total_frames;          /*!< 累计已呈现帧数 */

    esp_timer_handle_t wake_timer;  /*!< 亚 tick 精度睡眠用一次性定时器（懒创建） */
    TaskHandle_t       wake_task;   /*!< 解码任务句柄（被定时器 ISR 唤醒） */
} fps_limiter_t;

static void fps_limiter_init(fps_limiter_t *lim, uint32_t target_fps)
{
    lim->frame_period_us = 1000000 / target_fps;
    lim->next_frame_time = 0;
    lim->frame_time_us = 0;
    lim->last_present_time = 0;
    lim->limited = false;
    lim->current_fps = (float)target_fps;
    lim->instant_fps = 1000000.0f / (float)lim->frame_period_us;
    lim->total_frames = 0;
    lim->wake_timer = NULL;
    lim->wake_task  = NULL;
}

/* 帧解码开始前调用：记录起始时间 */
static void fps_limiter_mark_start(fps_limiter_t *lim)
{
    lim->last_present_time = esp_timer_get_time();
}

/* esp_timer 一次性定时器回调：唤醒解码任务（ISR 上下文，us 精度睡眠用） */
static void fps_timer_wake_cb(void *arg)
{
    BaseType_t hpw = pdFALSE;
    TaskHandle_t task = (TaskHandle_t)arg;
    xTaskNotifyFromISR(task, 0, eIncrement, &hpw);
    portYIELD_FROM_ISR(hpw);
}

/* 用一次性 esp_timer 精确阻塞 us 微秒（us 精度，远优于 vTaskDelay 的 tick 分辨率）。
 *
 * 关键副作用：任务真正进入阻塞态，core1 的 IDLE 任务才有机会运行并喂任务看门狗。
 * 解码任务 prio=10 常驻 core1，纯 yield（vTaskDelay(0)）不会切到 prio=0 的 IDLE。
 *
 * us <= 0 立即返回；定时器创建/启动失败时回退 vTaskDelay（tick 向上取整）。 */
static void fps_limiter_sleep_us(fps_limiter_t *lim, int64_t us)
{
    if (us <= 0) return;

    if (!lim->wake_task) {
        lim->wake_task = xTaskGetCurrentTaskHandle();
    }
    if (!lim->wake_timer) {
        esp_timer_create_args_t args = {
            .callback = fps_timer_wake_cb,
            .arg      = lim->wake_task,
            .name     = "fps_wake",
        };
        if (esp_timer_create(&args, &lim->wake_timer) != ESP_OK) {
            lim->wake_timer = NULL;   /* 创建失败显式清零，走 vTaskDelay 兜底 */
        }
    }

    /* arm 之前清残留通知计数：走过 vTaskDelay 兜底分支后，上一轮定时器可能迟到才
     * give，留下的计数会让下面的 take 立即返回（不阻塞 → 不喂看门狗）。
     * 本任务的通知只由 fps_timer_wake_cb 使用，清空是安全的。
     * ⚠️ 必须在 start_once 之前清：arm 之后再清会吃掉本轮的真通知，
     *    随后 portMAX_DELAY 永久阻塞。 */
    if (lim->wake_timer) {
        ulTaskNotifyTake(pdTRUE, 0);
    }

    if (lim->wake_timer &&
        esp_timer_start_once(lim->wake_timer, (uint64_t)us) == ESP_OK) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    } else {
        /* 兜底：tick 向上取整睡，精度损失最多 1 tick */
        const int64_t tick_us = (int64_t)portTICK_PERIOD_MS * 1000;
        vTaskDelay((TickType_t)((us + tick_us - 1) / tick_us));
    }
}

/* 帧呈现后调用：等待直到下一帧时间，或标记限速 */
static void fps_limiter_wait(fps_limiter_t *lim)
{
    int64_t now = esp_timer_get_time();

    if (lim->next_frame_time == 0) {
        /* 首帧：从当前时间开始计时 */
        lim->next_frame_time = now + lim->frame_period_us;
        lim->total_frames = 1;
        return;
    }

    lim->next_frame_time += lim->frame_period_us;
    lim->total_frames++;

    int64_t behind = now - lim->next_frame_time;

    if (behind > lim->frame_period_us) {
        /* 落后超过 1 帧：标记限速，重置时钟防止追赶爆发，不等待立即产出追赶。
         * ⚠️ 不能 vTaskDelay(1)：HZ=100 下那是最多 10ms 白睡，越落后越慢。
         *    但也不能纯 yield：解码任务 prio=10 常驻 core1，IDLE1 永不运行会触发
         *    任务看门狗。折中——精确阻塞 1ms 喂到狗，产出损失可忽略。 */
        lim->limited = true;
        lim->next_frame_time = now + lim->frame_period_us;
        fps_limiter_sleep_us(lim, MJPEG_WDT_FEED_US);
    } else if (behind > 0) {
        /* 轻微落后（≤1 帧）：同上，最小阻塞喂看门狗后立刻继续解码。 */
        lim->limited = false;
        fps_limiter_sleep_us(lim, MJPEG_WDT_FEED_US);
    } else {
        /* 超前或准时：精确 sleep 到目标时刻。
         * ⚠️ vTaskDelay 只有 10ms 分辨率（HZ=100），24fps=41.67ms 无法表达，
         * 会把节奏量化成 40/50ms（25/20fps）。用一次性 esp_timer（us 精度）
         * 睡满剩余时间，代价仅一次 ISR 通知/帧。 */
        lim->limited = false;
        fps_limiter_sleep_us(lim, lim->next_frame_time - now);
    }

    /* 记录本帧实际耗时（从 mark_start 到真正呈现后） */
    int64_t now2 = esp_timer_get_time();
    lim->frame_time_us = now2 - lim->last_present_time;

    /* 指数平滑 FPS（α=0.1，约 10 帧收敛）；instant 已在 init 固定，省每帧软浮点除法 */
    float instant = lim->instant_fps;
    float actual  = lim->limited ? instant * 0.5f : instant;  /* 限速时加权偏低 */
    lim->current_fps = lim->current_fps * 0.9f + actual * 0.1f;
}

typedef enum { PHASE_INTRO, PHASE_LOOP } play_phase_t;

struct mjpeg_player {
    uint32_t magic;              /*!< MJPEG_PLAYER_MAGIC — 检测内存损坏 */
    mjpeg_source_t intro;        /*!< 入场源（副本，ctx 由本播放器接管） */
    mjpeg_source_t loop;         /*!< 循环源（副本；use_loop=false 时未用） */
    bool use_loop;
    lv_display_t *disp;
    lv_obj_t *scr;
    TaskHandle_t task;
    volatile bool running;
    SemaphoreHandle_t cleanup_done;  /*!< 任务清理完成信号量 */

    fps_limiter_t fps_lim;       /*!< 帧率限制器 */

    uint32_t frame_w;
    uint32_t frame_h;
    uint8_t *buf[FRAME_RING];  /*!< RGB565 帧缓冲环形（PSRAM，16B 对齐） */
    lv_image_dsc_t dsc[FRAME_RING]; /*!< 指向 buf[] 的 LVGL image 描述 */
    lv_obj_t *img;

    volatile int present_idx;  /*!< 解码任务最新完成的帧缓冲索引（无锁交接） */
    volatile int last_presented; /*!< LVGL 已呈现的帧缓冲索引（present 定时器写/解码任务读） */
    lv_timer_t  *present_timer;  /*!< 呈现定时器（LVGL 上下文，负责换帧） */

    /* 刷屏侧统计：实际呈现（换到 lv_image 并触发重绘）的帧数与节奏 */
    uint32_t present_count;      /*!< 累计呈现帧数 */
    int64_t  present_log_t0;     /*!< 上次呈现节奏日志的时间戳（us） */
    int64_t  last_present_t;     /*!< 上次呈现的时刻（us），算单帧间隔用 */

    int          cover_x, cover_y, cover_w, cover_h; /*!< 不透明浮层矩形（屏幕坐标，w/h<=0=无覆盖） */
};

static void player_task(void *arg);

/* 只重绘未被不透明浮层覆盖的可见条（屏幕坐标，lv_obj_invalidate_area 直接走 lv_inv_area）。
 * 无覆盖则整图 invalidate。浮层区域内容不变，重绘纯浪费 —— 尤其子页 CJK 文本渲染极贵，
 * 且整屏 121KB 刷屏是每帧最大开销；只刷可见条（约 10~17KB）可降到 ~2ms。 */
static void mjpeg_invalidate_visible(mjpeg_player_t *p)
{
    if (!(p->cover_w > 0 && p->cover_h > 0)) {
        lv_obj_invalidate(p->img);
        return;
    }

    lv_area_t img_a;
    lv_obj_get_coords(p->img, &img_a);

    lv_area_t strip[4];
    int n = 0;

    /* 上条 */
    if (p->cover_y > img_a.y1) {
        strip[n].x1 = img_a.x1; strip[n].x2 = img_a.x2;
        strip[n].y1 = img_a.y1; strip[n].y2 = p->cover_y - 1;
        n++;
    }
    /* 下条 */
    if (p->cover_y + p->cover_h <= img_a.y2) {
        strip[n].x1 = img_a.x1; strip[n].x2 = img_a.x2;
        strip[n].y1 = p->cover_y + p->cover_h; strip[n].y2 = img_a.y2;
        n++;
    }
    /* 左条 */
    if (p->cover_x > img_a.x1) {
        strip[n].x1 = img_a.x1; strip[n].x2 = p->cover_x - 1;
        strip[n].y1 = p->cover_y; strip[n].y2 = p->cover_y + p->cover_h - 1;
        n++;
    }
    /* 右条 */
    if (p->cover_x + p->cover_w <= img_a.x2) {
        strip[n].x1 = p->cover_x + p->cover_w; strip[n].x2 = img_a.x2;
        strip[n].y1 = p->cover_y; strip[n].y2 = p->cover_y + p->cover_h - 1;
        n++;
    }

    for (int i = 0; i < n; i++) {
        lv_obj_invalidate_area(p->img, &strip[i]);
    }
}

/* LVGL 上下文定时器：把解码任务最新完成的帧交给 image。
 * LVGL 定时器由 lv_timer_handler() 在 lvgl_port 持锁状态下运行，可安全访问 LVGL 对象。
 * "最新优先"：若解码已推进多帧（LVGL 落后），直接跳到最新帧，丢中间帧（播放器预期行为）。 */
static void mjpeg_present_timer_cb(lv_timer_t *t)
{
    mjpeg_player_t *p = (mjpeg_player_t *)lv_timer_get_user_data(t);
    if (!p || !p->running || !p->img) return;
    if (p->present_idx == p->last_presented) return;
    p->last_presented = p->present_idx;

    /* lv_image_set_src 内部第一步就整图 invalidate —— 有覆盖时这会冲掉可见条优化
     * （整屏重绘浮层+整屏刷屏）。临时禁用 invalidation 换 src，再按覆盖矩形只
     * invalidate 可见条。帧尺寸恒定，refresh_self_size 对固定尺寸无副作用。
     * present 定时器在 LVGL 任务内运行，期间无并发 invalidate，开关是安全的。 */
    lv_display_enable_invalidation(p->disp, false);
    lv_image_set_src(p->img, &p->dsc[p->present_idx]);
    lv_display_enable_invalidation(p->disp, true);

    mjpeg_invalidate_visible(p);

    /* 刷屏侧实测：统计实际呈现帧率（区别于解码任务的 fps 日志）。
     * 解码 30fps 只是后台产出，屏幕刷新率受 LVGL refr 周期 + SPI flush 限制。 */
    p->present_count++;
    int64_t now = esp_timer_get_time();
    int64_t dt = now - p->last_present_t;
    p->last_present_t = now;
    if (p->present_log_t0 == 0) {
        p->present_log_t0 = now;
    } else if (now - p->present_log_t0 >= 1000000) {
        int64_t span = now - p->present_log_t0;
        float present_fps = (float)p->present_count * 1000000.0f / (float)span;
        float last_dt_ms = (float)dt / 1000.0f;
        ESP_LOGI(TAG, "PRESENT fps=%.1f count=%u last_dt=%.1fms (dec fps=%.1f)",
                 present_fps, (unsigned)p->present_count, last_dt_ms,
                 p->fps_lim.current_fps);
        p->present_count = 0;
        p->present_log_t0 = now;
    }
}

esp_err_t mjpeg_player_start(mjpeg_player_t **player, lv_display_t *disp,
                             lv_obj_t *scr, mjpeg_source_t *intro,
                             mjpeg_source_t *loop)
{
    mjpeg_player_t *p = calloc(1, sizeof(mjpeg_player_t));
    if (!p) {
        return ESP_ERR_NO_MEM;
    }
    p->magic = MJPEG_PLAYER_MAGIC;
    p->cleanup_done = xSemaphoreCreateBinary();
    if (!p->cleanup_done) {
        free(p);
        return ESP_ERR_NO_MEM;
    }
    /* 默认 fps；player_task 打开源后会用源 fps 重新初始化 limiter */
    fps_limiter_init(&p->fps_lim, MJPEG_DEFAULT_FPS);
    p->disp = disp;
    p->scr = scr;
    if (intro) {
        p->intro = *intro;   // 复制源结构（ctx 指针所有权转给播放器）
    }
    if (loop) {
        p->loop = *loop;
        p->use_loop = true;
    }
    p->running = true;

    if (xTaskCreatePinnedToCore(player_task, "mjpeg_dec", MJPEG_DEC_TASK_STACK, p,
                                MJPEG_DEC_TASK_PRIO, &p->task, 1) != pdPASS) {
        /* ⚠️ 此处不关 intro/loop 源：源的所有权只在返回 ESP_OK 时才转移给播放器，
         * 失败一律由调用方 close（见 mjpeg_player.h 注释）。曾在这里补过 close，
         * 结果与 ui/player.c 的失败分支重复调用 —— sd_close 无 NULL 守卫会崩。 */
        vSemaphoreDelete(p->cleanup_done);
        free(p);
        return ESP_ERR_NO_MEM;
    }
    *player = p;
    return ESP_OK;
}

esp_err_t mjpeg_player_get_fps(mjpeg_player_t *p, float *fps, bool *limited,
                               int64_t *frame_time_us)
{
    if (!p || p->magic != MJPEG_PLAYER_MAGIC) return ESP_ERR_INVALID_ARG;
    if (fps)           *fps           = p->fps_lim.current_fps;
    if (limited)       *limited       = p->fps_lim.limited;
    if (frame_time_us) *frame_time_us = p->fps_lim.frame_time_us;
    return ESP_OK;
}

esp_err_t mjpeg_player_set_cover(mjpeg_player_t *p, int x, int y, int w, int h)
{
    if (!p || p->magic != MJPEG_PLAYER_MAGIC) return ESP_ERR_INVALID_ARG;

    bool was_active = (p->cover_w > 0 && p->cover_h > 0);
    bool is_active  = (w > 0 && h > 0);

    p->cover_x = x;
    p->cover_y = y;
    p->cover_w = w;
    p->cover_h = h;

    /* 覆盖消失 → 被盖住的视频区重新可见，立即整屏重绘补像素（一次性 ~17ms）。
     * 进入覆盖无需处理：浮层刚被 LVGL 渲染过，之后只刷可见条即可。 */
    if (was_active && !is_active && p->img && p->running) {
        lv_obj_invalidate(p->img);
    }
    return ESP_OK;
}

esp_err_t mjpeg_player_stop(mjpeg_player_t *p)
{
    if (!p) {
        return ESP_OK;
    }
    p->running = false;

    /* 等待解码任务完成非 LVGL 清理（信号量由 player_task 在退出前 give）。
     * 30 秒超时防止死等，正常情况下 1~2 秒内完成。
     * 注意：player_task 清理时不再拿 lvgl 锁，所以这里即使从 LVGL 任务调用
     * （持有 lvgl 锁）也不会死锁。 */
    if (p->cleanup_done) {
        xSemaphoreTake(p->cleanup_done, pdMS_TO_TICKS(30000));
        vSemaphoreDelete(p->cleanup_done);
    }

    /* LVGL 对象清理：在调用方上下文执行（LLVGL 事件回调中已持有 lvgl 锁，
     * 递归 mutex 允许同任务重入；非 LVGL 任务调用则正常拿锁）。 */
    if (p->magic == MJPEG_PLAYER_MAGIC && (p->img || p->present_timer)) {
        lvgl_port_lock(0);
        if (p->present_timer) {
            lv_timer_del(p->present_timer);
            p->present_timer = NULL;
        }
        if (p->img && lv_obj_is_valid(p->img)) {
            lv_obj_delete(p->img);
        }
        lvgl_port_unlock();
    }
    free(p);
    return ESP_OK;
}

/* 打开源并解析首帧头；若尺寸变化则重分配缓冲。返回 ESP_OK 后可读第一帧。 */
static esp_err_t player_load_source(mjpeg_player_t *p, jpeg_dec_handle_t dec,
                                    mjpeg_source_t *src)
{
    ESP_LOGI(TAG, "player_load_source: name=\"%s\"", src->name ? src->name : "?");
    if (src->open(src) != ESP_OK) {
        ESP_LOGE(TAG, "source open failed");
        return ESP_FAIL;
    }
    const uint8_t *fdata = NULL;
    uint32_t flen = 0;
    if (src->read_frame(src, &fdata, &flen) != ESP_OK) {
        ESP_LOGE(TAG, "source read failed");
        return ESP_FAIL;
    }
    jpeg_dec_io_t io = {
        .inbuf = (uint8_t *)fdata,
        .inbuf_len = (int)flen,
    };
    jpeg_dec_header_info_t info;
    jpeg_error_t jerr = jpeg_dec_parse_header(dec, &io, &info);
    if (jerr != JPEG_ERR_OK || info.width == 0 || info.height == 0) {
        ESP_LOGE(TAG, "parse header failed: %d (w=%u h=%u)", jerr, info.width, info.height);
        return ESP_FAIL;
    }
    /* 防止损坏/恶意文件导致超大尺寸溢出或 OOM */
    if (info.width > 640 || info.height > 480) {
        ESP_LOGE(TAG, "frame too large: %ux%u (max 640x480)", info.width, info.height);
        return ESP_FAIL;
    }

    uint32_t out_len = info.width * info.height * 2;
    if (p->frame_w != info.width || p->frame_h != info.height) {
        for (int i = 0; i < FRAME_RING; i++) {
            if (p->buf[i]) {
                heap_caps_free(p->buf[i]);
                p->buf[i] = NULL;
            }
        }
        for (int i = 0; i < FRAME_RING; i++) {
            p->buf[i] = heap_caps_aligned_alloc(16, out_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!p->buf[i]) {
                ESP_LOGE(TAG, "alloc frame buf %d (%u B) failed", i, out_len);
                return ESP_ERR_NO_MEM;
            }
        }
        for (int i = 0; i < FRAME_RING; i++) {
            p->dsc[i].header.magic = LV_IMAGE_HEADER_MAGIC;
            p->dsc[i].header.cf = LV_COLOR_FORMAT_RGB565;
            p->dsc[i].header.w = info.width;
            p->dsc[i].header.h = info.height;
            p->dsc[i].header.stride = info.width * 2;
            p->dsc[i].data = p->buf[i];
            p->dsc[i].data_size = out_len;
        }
        p->frame_w = info.width;
        p->frame_h = info.height;
        if (p->img) {
            lvgl_port_lock(0);
            lv_obj_set_size(p->img, p->frame_w, p->frame_h);
            lvgl_port_unlock();
        }
        ESP_LOGI(TAG, "video %ux%u, outbuf %u bytes", info.width, info.height, out_len);
    }

    /* 回到开头（首帧已被解析消耗） */
    src->rewind(src);
    return ESP_OK;
}

static void player_task(void *arg)
{
    mjpeg_player_t *p = arg;
    fps_limiter_t *lim = &p->fps_lim;   /* 顶部声明：out: 清理路径可能从早期 goto 到达 */
    jpeg_dec_handle_t dec = NULL;
    jpeg_error_t jerr;
    jpeg_dec_header_info_t info;
    int wr = 0;                        /* 解码写入的帧缓冲索引 */
    const uint8_t *fdata = NULL;
    uint32_t flen = 0;
    play_phase_t phase = PHASE_INTRO;
    mjpeg_source_t *cur = NULL;

    /* 打开解码器（RGB565 小端 = LVGL 原生格式） */
    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jerr = jpeg_dec_open(&cfg, &dec);
    if (jerr != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg_dec_open failed: %d", jerr);
        goto out;
    }

    /* 无 intro 源时直接进入循环段 */
    if (p->intro.open == NULL) {
        phase = PHASE_LOOP;
        cur = &p->loop;
    } else {
        cur = &p->intro;
    }
    if (player_load_source(p, dec, cur) != ESP_OK) {
        goto out;
    }

    /* 源已 open，fps 字段有效。用源 fps 重新初始化 limiter（覆盖 mjpeg_player_start
     * 里的默认 24fps），支持 24/30fps 等不同源帧率。源未声明时回退默认。 */
    {
        uint32_t src_fps = cur->fps ? cur->fps : MJPEG_DEFAULT_FPS;
        fps_limiter_init(&p->fps_lim, src_fps);
        ESP_LOGI(TAG, "player_task: source loaded \"%s\", phase=%s, fps=%u",
                 cur->name ? cur->name : "?",
                 phase == PHASE_INTRO ? "INTRO" : "LOOP", src_fps);
    }

    /* 创建全屏 image（LVGL 锁内），移到父级最底层确保 label/catcher 在上 */
    lvgl_port_lock(0);
    /* 首帧解码完成前先显示黑帧（buf[0] 刚分配未初始化，直接当 src 会闪乱码） */
    memset(p->buf[0], 0, p->frame_w * p->frame_h * 2);
    p->img = lv_image_create(p->scr);
    lv_image_set_src(p->img, &p->dsc[0]);
    lv_obj_set_size(p->img, p->frame_w, p->frame_h);
    lv_obj_set_pos(p->img, 0, 0);
    lv_obj_move_background(p->img);   /* 移到视频容器子对象最底层，让 label 可见 */

    /* 呈现侧初始化：present_idx 初始 -1 等解码任务发布首帧才呈现，避免首帧花屏。
     * present timer 周期固定 5ms（远小于任何视频帧间隔），保证解码产出新帧后尽早
     * 被 present_timer_cb 取走（set_src + invalidate），然后由 LVGL refr timer
     * （周期 lv_display_set_refr_period=20ms）和 SPI flush 完成实际刷屏。
     * 解码任务从此不再碰 LVGL。 */
    p->present_idx = -1;
    p->last_presented = -1;
    /* present timer 周期：取远小于帧间隔的值，保证解码新帧尽早被标脏。
     * ⚠️ LVGL 定时器实际触发节奏受 lv_timer_handler 轮询主导（refr 周期 ~20ms），
     * present 周期设再小也只是"尽早检查"，真正刷屏节奏由 refr + SPI flush 决定。
     * 这里设 5ms 只是让 present 尽可能及时，避免 present 周期本身引入额外延迟。 */
    uint32_t src_fps = cur->fps ? cur->fps : MJPEG_DEFAULT_FPS;
    (void)src_fps;
    p->present_timer = lv_timer_create(mjpeg_present_timer_cb, 5, p);
    if (!p->present_timer) {
        ESP_LOGE(TAG, "present timer create failed");
    }
    lvgl_port_unlock();

    ESP_LOGI(TAG, "task started, stack free min: %u",
             (unsigned)uxTaskGetStackHighWaterMark(NULL));

    /* 主循环 */
    uint32_t fps_log_count = 0;

    while (p->running) {
        /* 标记帧开始时刻 */
        fps_limiter_mark_start(lim);

        /* 流量控制（防撕裂）：写槽 wr 不得覆盖 LVGL 正在呈现的缓冲。
         * last_presented 由 present 定时器（core0）维护，volatile 跨核读。
         * 冲突说明解码跑赢呈现（burst/首帧），latest-first 下等 presenter 切走再
         * 继续——源帧不丢，只是暂停产出。vTaskDelay(1)=10ms 是 HZ=100 最小睡眠。
         * ⚠️ 原 L504 的"不覆盖"保护是死代码：present_idx=旧 wr 后 wr 再进一格，
         * FRAME_RING=3 时两者永远相邻、if 永假，burst 时照样覆盖刷屏缓冲。 */
        if (wr == p->last_presented) {
            vTaskDelay(1);
            continue;
        }

        /* 读帧 */
        esp_err_t r = cur->read_frame(cur, &fdata, &flen);
        if (r != ESP_OK) {
            if (phase == PHASE_INTRO) {
                /* 入场播完 → 切循环源 */
                ESP_LOGI(TAG, "intro done, switch to loop");
                if (p->use_loop) {
                    if (cur->close) {
                        cur->close(cur);
                    }
                    cur = &p->loop;
                    if (player_load_source(p, dec, cur) != ESP_OK) {
                        ESP_LOGE(TAG, "load loop source failed");
                        break;
                    }
                    /* 切到 loop 后用其 fps 重新初始化 limiter（intro/loop fps 可能不同） */
                    {
                        uint32_t loop_fps = cur->fps ? cur->fps : MJPEG_DEFAULT_FPS;
                        fps_limiter_init(&p->fps_lim, loop_fps);
                        ESP_LOGI(TAG, "switched to loop, fps=%u", loop_fps);
                    }
                } else {
                    /* 无独立 loop 源：复用 intro 无限循环。⚠️ 不能 close 后重新
                     * open —— close 会 free 源 ctx（如 flash 源），再 open 空指针
                     * 崩溃（2026-08-29 boot_anim 实测 Guru LoadProhibited）；
                     * rewind 才是复用的正确操作。 */
                    if (cur->rewind(cur) != ESP_OK) {
                        ESP_LOGE(TAG, "rewind intro (loop reuse) failed");
                        break;
                    }
                }
                phase = PHASE_LOOP;
                continue;
            } else {
                /* 循环段：重绕继续循环 */
                if (cur->rewind(cur) != ESP_OK) {
                    ESP_LOGE(TAG, "rewind loop source failed");
                    break;
                }
                continue;
            }
        }

        /* 解码到当前写入缓冲 */
        jpeg_dec_io_t d_io = {
            .inbuf = (uint8_t *)fdata,
            .inbuf_len = (int)flen,
            .outbuf = p->buf[wr],
            .out_size = (int)(p->frame_w * p->frame_h * 2),
        };
        jerr = jpeg_dec_parse_header(dec, &d_io, &info);
        if (jerr == JPEG_ERR_OK) {
            jerr = jpeg_dec_process(dec, &d_io);
        }
        if (jerr != JPEG_ERR_OK) {
            ESP_LOGW(TAG, "decode frame failed: %d", jerr);
            /* 跳过坏帧，不推进帧时钟（坏帧不算进度） */
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        /* 在拿 LVGL 锁之前检查退出标志，避免死锁：
         * 若调用方已设置 running=false 且持有 LVGL 锁，
         * 提前退出可避免阻塞在 lvgl_port_lock() 上。 */
        if (!p->running) break;

        /* 无锁交接新帧：只写原子索引 present_idx，由 LVGL 呈现定时器取走。
         * 解码任务不再拿锁/碰 LVGL 对象 → 解码与刷屏彻底解耦，消除了旧的
         * "非阻塞抢锁失败仍换帧"竞态。呈现定时器做"最新优先"，LVGL 落后
         * 时自动跳到最新帧（丢中间帧，符合播放器预期）。
         * 写槽安全由循环顶部的 last_presented 流量控制保证。 */
        p->present_idx = wr;
        wr = (wr + 1) % FRAME_RING;

        /* 帧率限制器：节拍 + 防止掉帧时进度跳跃 */
        fps_limiter_wait(lim);

        /* 周期性日志 + 完整性检查（约每 60 帧输出一次） */
        fps_log_count++;
        if (fps_log_count >= 60) {
            ESP_LOGI(TAG, "fps: %.1f%s stack:%u",
                     lim->current_fps,
                     lim->limited ? " (limited)" : "",
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
            if (p->magic != MJPEG_PLAYER_MAGIC) {
                ESP_LOGE(TAG, "magic corrupted! 0x%08lX", (unsigned long)p->magic);
                break;
            }
            fps_log_count = 0;
        }
    }

out:
    if (lim && lim->wake_timer) {
        esp_timer_delete(lim->wake_timer);   /* 一次性定时器均已触发完毕，可安全删除 */
        lim->wake_timer = NULL;
    }
    if (dec) {
        jpeg_dec_close(dec);
    }
    if (cur && cur->open != NULL && cur->close) {
        cur->close(cur);
    }
    if (p->use_loop && p->loop.open != NULL && p->loop.close && &p->loop != cur) {
        p->loop.close(&p->loop);
    }
    for (int i = 0; i < FRAME_RING; i++) {
        if (p->buf[i]) {
            heap_caps_free(p->buf[i]);
        }
    }
    /* ⚠️ 不在此处删除 lv_img — 由 mjpeg_player_stop 在 LVGL 任务上下文清理，
     *   避免 player 任务在清理时需要拿 lvgl 锁导致与 LVGL 任务死锁。 */
    ESP_LOGI(TAG, "player stopped");
    p->running = false;
    p->task = NULL;
    /* 通知 stopper 必须是最后一步 — give 之后 p 可能被 free，不能再访问 */
    if (p->cleanup_done) {
        xSemaphoreGive(p->cleanup_done);
    }
    vTaskDelete(NULL);
}
