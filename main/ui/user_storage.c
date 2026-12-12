/*
 * user_storage.c - 内置 flash 用户分区挂载（FATFS wear-levelling）
 *
 * 挂载 partitions.csv 的 "storage" 分区（~9.9MB data/fat）到 /user：
 *   /user/boot/boot.avi   用户开机动画（WiFi 上传，优先生效）
 *   /user/friend.raw      用户扩列图
 *   /user/meta.json       设备名/个人名字/简介
 *   /user/fonts/ 下的 ttf  用户全量字库（无则回退内嵌子集 APHT_mini.ttf）
 *
 * WL（wear-levelling）掉电一致性比裸分区好；上传频率低，9.9MB 寿命无压力。
 *
 * 2026-09-08 USB 模式改造：WL 句柄交给 esp_tinyusb MSC 组件托管
 * （tinyusb_msc_storage_init_spiflash）。本机挂载 = tinyusb_msc_storage_mount
 * （内部就是原来的 diskio+f_mount+VFS 注册）；「USB模式」开启时 unmount 让给
 * PC 主机，PC 弹出磁盘后组件经 tud_umount_cb 自动挂回本机。
 * user_storage_is_mounted() 在 USB 模式期间返回 false（FAT 已让给主机），
 * 各读取方照常走 /sd 回退；关闭 USB 模式后恢复。
 */
#include "user_storage.h"

#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "wear_levelling.h"
#include "esp_partition.h"
#include "tusb_msc_storage.h"

static const char *TAG = "user_storage";

static wl_handle_t s_wl      = WL_INVALID_HANDLE;
static bool        s_mounted = false;

esp_err_t user_storage_init(void)
{
    if (s_mounted) return ESP_OK;

    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_FAT, "storage");
    if (!part) {
        ESP_LOGE(TAG, "storage partition not found");
        return ESP_ERR_NOT_FOUND;
    }

    /* 只挂 WL（裸块层），FAT 挂载交给 MSC 组件：这样才能在不销毁 WL 的
     * 情况下把磁盘在「本机 /user」和「USB 主机」之间来回切换 */
    wl_handle_t wl = WL_INVALID_HANDLE;
    esp_err_t ret = wl_mount(part, &wl);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "wl_mount failed: %s", esp_err_to_name(ret));
        return ret;
    }

    tinyusb_msc_spiflash_config_t cfg = {
        .wl_handle = wl,
        .callback_mount_changed = NULL,
        .callback_premount_changed = NULL,
        .mount_config = {
            .format_if_mount_failed = true,   /* 首次启动空分区自动格式化 */
            .max_files = 4,
            .allocation_unit_size = CONFIG_WL_SECTOR_SIZE,
        },
    };
    ret = tinyusb_msc_storage_init_spiflash(&cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "msc storage init failed: %s", esp_err_to_name(ret));
        wl_unmount(wl);
        return ret;
    }

    /* 本机侧挂载（等价于原 esp_vfs_fat_spiflash_mount_rw_wl 的效果） */
    ret = tinyusb_msc_storage_mount(USER_MOUNT_POINT);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "user storage mount failed: %s", esp_err_to_name(ret));
        /* 只回收本分区 LUN 0：全局 deinit 会连带释放 SD 卡 LUN（本地
         * patch 多 LUN 后不再单例） */
        tinyusb_msc_storage_deinit_lun(0);
        wl_unmount(wl);
        return ret;
    }

    s_wl = wl;
    s_mounted = true;
    ESP_LOGI(TAG, "user storage mounted at %s", USER_MOUNT_POINT);
    return ESP_OK;
}

bool user_storage_is_mounted(void)
{
    /* USB 模式期间 FAT 已让给 PC 主机（in_use_by_usb_host=true），
     * 对本机来说等同未挂载：读取方回退 /sd，写入方回退 /sd */
    return s_mounted && !tinyusb_msc_storage_in_use_by_usb_host();
}

bool user_storage_get_space(uint64_t *total_bytes, uint64_t *free_bytes)
{
    if (!s_mounted) return false;
    return esp_vfs_fat_info(USER_MOUNT_POINT, total_bytes, free_bytes) == ESP_OK;
}
