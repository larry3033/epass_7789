/*
 * MJPEG 播放器
 *
 * 在 CPU1 上启动解码任务，用 esp_new_jpeg 解码 JPEG 帧到 RGB565 双缓冲，
 * 通过 LVGL 全屏 lv_image 显示（走现有 flush 路径，swap_bytes 处理字节序）。
 *
 * 两段式播放：入场源（intro）只播 1 次，随后切到循环源（loop）无限循环。
 * loop 为 NULL 时复用 intro 继续循环。
 */
#pragma once

#include "esp_err.h"
#include "lvgl.h"
#include "mjpeg_source.h"

typedef struct mjpeg_player mjpeg_player_t;

/**
 * @brief 启动 MJPEG 全屏两段式循环播放
 *
 * @param[out] player 播放器句柄
 * @param[in]  disp   LVGL display 句柄
 * @param[in]  scr    目标屏幕对象（视频 image 会全屏覆盖）
 * @param[in]  intro  入场动画源，只播 1 次（可为 NULL，直接进入循环段）
 * @param[in]  loop   循环动画源，无限循环（为 NULL 则复用 intro 循环）
 *
 * @note 播放器会复制 intro/loop 源结构，并接管其 ctx 的所有权（stop 时 close 释放）。
 *       调用方传入的模板结构体（用 mjpeg_source_*_init 初始化）仅作模板，可复用。
 *
 * @note 所有权只在返回 ESP_OK 时转移。返回任何错误码时源均未被 close，
 *       调用方必须自己 close 已初始化的源，否则泄漏 ctx（SD 源含 FILE*）。
 *       切勿在本函数的失败分支里补 close —— 会与调用方重复释放。
 */
esp_err_t mjpeg_player_start(mjpeg_player_t **player, lv_display_t *disp,
                             lv_obj_t *scr, mjpeg_source_t *intro,
                             mjpeg_source_t *loop);

/**
 * @brief 停止播放并释放资源（同步等解码任务退出）
 */
esp_err_t mjpeg_player_stop(mjpeg_player_t *player);

/**
 * @brief 获取当前帧率限制器状态
 *
 * @param[in]  player  播放器句柄
 * @param[out] fps     指数平滑当前 FPS（可为 NULL）
 * @param[out] limited 是否正受限于实际解码速率（可为 NULL）
 *
 * @return ESP_OK 或 ESP_ERR_INVALID_ARG
 */
esp_err_t mjpeg_player_get_fps(mjpeg_player_t *player, float *fps, bool *limited,
                               int64_t *frame_time_us);

/**
 * @brief 通知播放器：不透明浮层盖住视频的矩形（屏幕坐标；w/h<=0 清除覆盖）
 *
 * 有覆盖时，present 定时器只重绘/刷屏浮层之外的可见条，避免 LVGL 每帧整屏
 * 重绘浮层（含 CJK 文本）+ 整屏刷屏（实测子页打开时刷新掉到 24/s、每次 42ms）。
 * 必须在 LVGL 上下文调用（与 present 定时器同任务，无需额外同步）。
 *
 * 清除覆盖（w/h<=0）时立即整屏重绘一次，补绘被盖住的视频像素（一次性 ~17ms）。
 *
 * @param[in] player 播放器句柄
 * @param[in] x,y,w,h 浮层屏幕坐标矩形；w 或 h <= 0 表示无覆盖
 * @return ESP_OK 或 ESP_ERR_INVALID_ARG
 */
esp_err_t mjpeg_player_set_cover(mjpeg_player_t *player, int x, int y, int w, int h);
