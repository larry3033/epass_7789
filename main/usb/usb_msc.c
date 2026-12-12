/*
 * usb_msc.c - USB 模式（设置内「USB模式」开关）
 *
 * 双盘：内置用户分区（LUN 0 → /user）+ SD 卡（LUN 1 → /sd，无卡时
 * LUN 1 缺席，PC 只见一个盘）。流程：
 *   开启：停主播放器（FAT 卸载后播放源 FILE* 悬空）→ 安装 TinyUSB
 *         驱动 → /user 与 /sd 的本机 FAT 卸载让给 PC → PC 出现两个
 *         U 盘（boot.avi / friend.raw / fonts / meta.json / anims 直接拖放）。
 *   关闭：tinyusb_driver_uninstall() → 两盘重挂本机 → 恢复播放。
 *         PHY 释放后 USB 口回到 USB-Serial-JTAG（日志/烧录）。
 *
 * 组件自动处理：PC 弹出某磁盘 → 仅该 LUN 自动挂回本机；拔线/重置
 * （tud_umount_cb）→ 所有已让渡 LUN 挂回。
 *
 * ⚠️ 与 USB-Serial-JTAG 互斥（S3 单 PHY，见头注释）。⚠️ 开启状态下
 *   直接拔线/强制关机有 FAT 脏数据风险（等同直接拔 U 盘），正常
 *   「PC 弹出磁盘」或「关闭 USB 模式」都安全。
 */
#include "usb_msc.h"

#include "tinyusb.h"
#include "tusb_msc_storage.h"
#include "user_storage.h"
#include "ui/sd_card.h"
#include "ui/player.h"
#include "esp_log.h"
#include "hal/usb_serial_jtag_ll.h"

static const char *TAG = "usb_msc";

static bool s_active = false;

bool usb_msc_is_active(void)
{
    return s_active;
}

/* S3 单 PHY：OTG（TinyUSB MSC）释放后 USB-Serial-JTAG 不会自动重新接管
 * ——tinyusb_driver_uninstall 的 usb_del_phy 只清上拉/禁 pad，不拨回
 * RTCCNTL.usb_conf.sw_usb_phy_sel，PHY 仍归 USB Wrap，PC 端 COM 口永久
 * 消失（2026-09-09 实测）。此处手动把内部 FSLS PHY 拨回 Serial-JTAG
 * 并使能 pad，恢复 USB-Serial-JTAG（日志/烧录/JTAG）。 */
static void usb_phy_restore_serial_jtag(void)
{
    usb_serial_jtag_ll_phy_enable_external(false);  /* 内部 PHY 路由回 USJ */
    usb_serial_jtag_ll_phy_enable_pad(true);        /* D+/D- pad 使能 */
}

esp_err_t usb_msc_start(void)
{
    if (s_active) return ESP_OK;

    /* 停主播放器：菜单 cover / 播放中的 /sd 动画的 FILE* 在 FAT 卸载后
     * 悬空（/user boot 源同理，boot 阶段不可能开 USB，实际风险在菜单）。
     * 必须持 LVGL 锁调用（设置项回调上下文满足）。 */
    bool was_playing = player_suspend_playback();

    /* 描述符全默认（Kconfig：VID 303A、product "epass"、MSC string），
     * 配置描述符由组件按已开的 class 自动生成 MSC interface（双 LUN） */
    tinyusb_config_t tusb_cfg = {
        .device_descriptor = NULL,
        .string_descriptor = NULL,
        .external_phy = false,
        .configuration_descriptor = NULL,
    };
    esp_err_t ret = tinyusb_driver_install(&tusb_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "tinyusb install failed: %s", esp_err_to_name(ret));
        if (was_playing) player_resume_playback();
        return ret;
    }

    /* 本机 FAT 卸载，磁盘让给 USB 主机。SD 不在时跳过（LUN 1 缺席，
     * PC 见单盘）。PC 端弹出磁盘后组件会自动挂回对应 LUN。 */
    tinyusb_msc_storage_unmount();                  /* /user (LUN 0) */
    if (sd_card_is_mounted()) {
        esp_err_t sd_ret = sd_card_expose_to_usb(); /* /sd (LUN 1) */
        if (sd_ret != ESP_OK) {
            ESP_LOGW(TAG, "SD expose failed: %s", esp_err_to_name(sd_ret));
        }
    } else {
        ESP_LOGI(TAG, "SD absent, exposing /user only");
    }

    s_active = true;
    ESP_LOGI(TAG, "USB MSC active: /user + /sd exposed as USB disks");
    return ESP_OK;
}

esp_err_t usb_msc_stop(void)
{
    if (!s_active) return ESP_OK;

    tinyusb_driver_uninstall();
    usb_phy_restore_serial_jtag();   /* PHY 拨回 USB-Serial-JTAG，恢复 COM 口 */

    /* 恢复本机挂载。若 PC 已弹出磁盘，组件回调已挂回，这里再挂一次
     * 幂等（is_fat_mounted 检查直接返回 OK）。 */
    esp_err_t ret = tinyusb_msc_storage_mount(USER_MOUNT_POINT);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "remount /user failed: %s", esp_err_to_name(ret));
    }
    esp_err_t sd_ret = sd_card_reclaim_from_usb();   /* 无卡时 INVALID_STATE，无害 */
    if (sd_ret != ESP_OK && sd_ret != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "remount /sd failed: %s", esp_err_to_name(sd_ret));
    }

    s_active = false;
    ESP_LOGI(TAG, "USB MSC stopped, /user:%s /sd:%s",
             esp_err_to_name(ret), esp_err_to_name(sd_ret));
    player_resume_playback();
    return ret;
}

