/*
 * usb_msc.h - USB 模式：把内置 /user 分区以 MSC（U 盘）暴露给 PC
 *
 * S3 的 USB OTG 与 USB-Serial-JTAG 共用 GPIO19/20 上的同一个 PHY，
 * 硬件二选一：开启 USB 模式后，那个 USB 口变成 U 盘，其上的
 * 串口日志/烧录/JTAG 调试暂时不可用（关闭后恢复）。
 * 开关不持久化，重启自动回到关闭状态。
 */
#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 开启 USB 模式：安装 TinyUSB（MSC），把 /user 磁盘让给 USB 主机。
 *  要求 /user 已挂载（user_storage_init 成功）。已开启时幂等返回 OK。 */
esp_err_t usb_msc_start(void);

/** 关闭 USB 模式：卸载 TinyUSB，把 /user 挂回本机。已关闭时幂等返回 OK。 */
esp_err_t usb_msc_stop(void);

/** USB 模式是否开启 */
bool usb_msc_is_active(void);

#ifdef __cplusplus
}
#endif
