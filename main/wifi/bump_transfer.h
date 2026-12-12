/*
 * bump_transfer.h - 碰一碰交友：WiFi 文件交换
 *
 * 单向推送：发起方 STA 连入对端 AP，通过 TCP 推送自己的
 * friend.raw + meta.json（/user 优先，/sd 回退）；接收方（须在碰一碰页面）
 * 监听 TCP 接收并写入 /user/download/<对端名>/（/user 不可用回退 SD）。
 * 互换需对向再发起一次。
 *
 * 线程：所有网络/存储操作在独立 worker 任务内执行；UI 只能查询状态。
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 碰一碰传输状态（UI 轮询显示） */
typedef enum {
    BUMP_STATE_IDLE = 0,     /* 空闲 */
    BUMP_STATE_SENDING,      /* 发送中（发起方） */
    BUMP_STATE_RECEIVING,    /* 接收中（接收方） */
    BUMP_STATE_DONE_OK,      /* 成功 */
    BUMP_STATE_DONE_ERR,     /* 失败（msg 含原因） */
} bump_state_t;

typedef struct {
    bump_state_t state;
    bool         is_receiver;   /* 最近一次操作是接收（true）还是发送（false） */
    char         peer_name[32]; /* 对端设备名 */
    char         msg[64];       /* 状态说明（中文，供 UI 显示） */
} bump_status_t;

/** 初始化（app_main 调用一次）。注册 STA 事件、创建 worker 任务。 */
esp_err_t bump_transfer_init(void);

/** 开启接收监听（进入碰一碰页面时调用）。worker 在 AP netif 上监听 TCP。 */
void bump_transfer_start_listen(void);

/** 停止接收监听（离开碰一碰页面时调用）。传输中则中断。 */
void bump_transfer_stop_listen(void);

/** 发起一次单向发送（UI 选中设备后调用）。busy 时返回 ESP_ERR_INVALID_STATE。 */
esp_err_t bump_transfer_start_send(const char *peer_name);

/** 是否有传输进行中（worker 忙） */
bool bump_transfer_busy(void);

/** 获取当前状态（线程安全，返回拷贝） */
bump_status_t bump_transfer_get_status(void);

#ifdef __cplusplus
}
#endif
