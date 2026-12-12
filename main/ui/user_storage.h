/*
 * user_storage.h - 内置 flash 用户分区挂载（FATFS wear-levelling）
 *
 * 2026-09-07 用户分区迁移：开机动画/扩列图/简介/全量字库存内部 flash，
 * 无 SD 卡也能最低程度使用（SD 降级为可选扩展位）。
 * 开机挂载一次常驻（内部 flash 无热插拔，无需 SD 的引用计数/挂起模式）。
 */
#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define USER_MOUNT_POINT  "/user"

/**
 * 挂载内置用户分区（partitions.csv 的 "storage"，data/fat）。
 * 首次挂载失败（空分区）自动格式化为 FATFS WL 卷。
 * 返回 ESP_OK 表示挂载成功或已挂载；失败后设备仍可运行（各读取方回退）。
 */
esp_err_t user_storage_init(void);

/** 用户分区是否已挂载 */
bool user_storage_is_mounted(void);

/**
 * 查询用户分区空间（单位：字节）。
 * 返回 true 表示成功，false 表示未挂载或查询失败。
 */
bool user_storage_get_space(uint64_t *total_bytes, uint64_t *free_bytes);

#ifdef __cplusplus
}
#endif
