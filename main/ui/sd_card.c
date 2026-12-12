/*
 * sd_card.c - 共享 SD 卡挂载（引用计数）
 *
 * 一个全局挂载点，供 anim_source / sd_font / mjpeg_source_sd 共用。
 * SD 卡不在时静默失败，各模块自行处理。
 *
 * 2026-09-09 USB 模式双盘改造：SD 卡也交给 esp_tinyusb MSC 组件托管
 * （USB LUN 1，与内置用户分区 LUN 0 并列，开「USB模式」后 PC 同时
 * 看到两个盘）。挂载链路：
 *   1. esp_vfs_fat_sdmmc_sdcard_init：只做 host init + 探卡（不含 FAT）
 *   2. tinyusb_msc_storage_init_sdmmc：向组件注册 LUN（读写/容量回调）
 *   3. tinyusb_msc_storage_mount_lun("/sd")：组件挂本机 FAT
 *
 * 「USB模式」开启 = sd_card_expose_to_usb()（FAT 卸载让给 PC，host 与
 * 卡保持初始化）；关闭/PC 弹出 = sd_card_reclaim_from_usb()（组件按
 * 记录的 base_path 重挂，幂等）。sd_card_is_mounted() 在让渡期间返回
 * false，各读取方照常回退（/user → 内嵌）。
 *
 * ⚠️ SD 卡绝不自动格式化（mount_config.format_if_mount_failed=false，
 * 本地 patch 的组件才会尊重该标志）。esp_vfs_fat_sdcard_unmount 不可用
 * （会 deinit host + free card，破坏 MSC 读写路径）。
 */
#include "sd_card.h"

#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"
#include "hal/gpio_types.h"
#include <stddef.h>
#include <stdlib.h>
#include "ff.h"
#include "diskio_sdmmc.h"
#include "tusb_msc_storage.h"
/* esp_vfs_fat_sdmmc_sdcard_init 在 fatfs 组件私有头声明（host init + 探卡，
 * 不挂 FAT；目录已在组件 include 路径中） */
#include "vfs_fat_internal.h"

static const char *TAG = "sd_card";

static sdmmc_card_t *s_card = NULL;
static int           s_ref  = 0;
static int           s_lun  = -1;   /* MSC 组件分配的 LUN（通常 1） */

esp_err_t sd_card_mount(void)
{
    if (s_ref > 0) {
        s_ref++;
        ESP_LOGI(TAG, "already mounted, ref=%d", s_ref);
        return ESP_OK;
    }

    /* 1. host init + 探卡（esp_vfs_fat_sdmmc_sdcard_init 失败时内部已
     *    deinit host；成功后 host 常驻，让渡/收回只切 FAT 层） */
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk   = SD_PIN_CLK;
    slot.cmd   = SD_PIN_CMD;
    slot.d0    = SD_PIN_D0;
    slot.d1    = SD_PIN_D1;
    slot.d2    = SD_PIN_D2;
    slot.d3    = SD_PIN_D3;
    slot.width = 4;

    sdmmc_card_t *card = (sdmmc_card_t *)malloc(sizeof(sdmmc_card_t));
    if (!card) {
        ESP_LOGE(TAG, "card alloc failed");
        return ESP_ERR_NO_MEM;
    }
    bool host_inited = false;
    esp_err_t ret = esp_vfs_fat_sdmmc_sdcard_init(&host, &slot, card, &host_inited);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "SD card init failed: %s", esp_err_to_name(ret));
        free(card);
        return ret;
    }

    /* 2. 注册为 MSC LUN（组件本地 patch 支持多 LUN；SD 绝不自动格式化） */
    tinyusb_msc_sdmmc_config_t cfg = {
        .card = card,
        .callback_mount_changed = NULL,
        .callback_premount_changed = NULL,
        .mount_config = {
            .format_if_mount_failed = false,   /* 用户卡不可被格式化 */
            .max_files = 8,
            .allocation_unit_size = 0,         /* 按卡自身参数 */
        },
    };
    ret = tinyusb_msc_storage_init_sdmmc(&cfg, &s_lun);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "msc storage init failed: %s", esp_err_to_name(ret));
        sdmmc_host_deinit();
        free(card);
        s_lun = -1;
        return ret;
    }

    /* 3. 本机侧挂载 FAT（组件挂，便于之后在「本机 /sd」与「USB 主机」间切换） */
    ret = tinyusb_msc_storage_mount_lun(s_lun, SD_MOUNT_POINT);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SD mount failed: %s", esp_err_to_name(ret));
        tinyusb_msc_storage_deinit_lun(s_lun);
        sdmmc_host_deinit();
        free(card);
        s_lun = -1;
        return ret;
    }

    s_card = card;
    s_ref = 1;
    ESP_LOGI(TAG, "SD mounted at %s (msc lun %d)", SD_MOUNT_POINT, s_lun);
    return ESP_OK;
}

esp_err_t sd_card_unmount(void)
{
    if (s_ref <= 0) return ESP_OK;

    s_ref--;
    if (s_ref == 0 && s_card) {
        tinyusb_msc_storage_unmount_lun(s_lun);
        tinyusb_msc_storage_deinit_lun(s_lun);
        sdmmc_host_deinit();
        free(s_card);
        s_card = NULL;
        s_lun = -1;
        ESP_LOGI(TAG, "SD unmounted");
    } else {
        ESP_LOGI(TAG, "unmount deferred, ref=%d", s_ref);
    }
    return ESP_OK;
}

bool sd_card_is_mounted(void)
{
    /* FAT 让渡给 PC 期间（USB 模式）对本机等同未挂载 */
    return s_card != NULL && s_lun >= 0 &&
           tinyusb_msc_storage_fat_mounted_lun(s_lun);
}

esp_err_t sd_card_expose_to_usb(void)
{
    if (!s_card || s_lun < 0) return ESP_ERR_INVALID_STATE;
    return tinyusb_msc_storage_unmount_lun(s_lun);
}

esp_err_t sd_card_reclaim_from_usb(void)
{
    if (!s_card || s_lun < 0) return ESP_ERR_INVALID_STATE;
    /* 幂等：已挂时直接返回 OK */
    return tinyusb_msc_storage_mount_lun(s_lun, SD_MOUNT_POINT);
}

bool sd_card_get_space(sd_card_space_t *out)
{
    if (!out) return false;
    if (!sd_card_is_mounted()) return false;

    /* 使用 FATFS 原生 API（比 VFS statvfs 更可靠）。
     * 2026-09-09 修复：原 f_getfree("0:") 硬编码卷 0——/user 与 /sd 同时
     * 挂载后 0: 未必是 SD，按本卡注册的 pdrv 取卷号。 */
    BYTE pdrv = ff_diskio_get_pdrv_card(s_card);
    if (pdrv == 0xff) {
        ESP_LOGW(TAG, "SD pdrv not registered");
        return false;
    }
    char drv[3] = {(char)('0' + pdrv), ':', 0};

    FATFS  *fs;
    DWORD   free_clust;
    FRESULT fr = f_getfree(drv, &free_clust, &fs);
    if (fr != FR_OK) {
        ESP_LOGW(TAG, "f_getfree failed: %d", (int)fr);
        return false;
    }

    DWORD total_sectors = (DWORD)((fs->n_fatent - 2) * fs->csize);
    DWORD free_sectors  = (DWORD)(free_clust * fs->csize);

    /* FATFS 扇区大小通常是 512 字节 */
    out->total_kb = (uint64_t)total_sectors * 512 / 1024;
    out->free_kb  = (uint64_t)free_sectors * 512 / 1024;
    return true;
}
