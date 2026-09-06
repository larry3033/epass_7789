/*
 * sd_card.c - 共享 SD 卡挂载（引用计数）
 *
 * 一个全局挂载点，供 anim_source / sd_font / mjpeg_source_sd 共用。
 * SD 卡不在时静默失败，各模块自行处理。
 */
#include "sd_card.h"

#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"
#include "hal/gpio_types.h"
#include <stddef.h>
#include "ff.h"

static const char *TAG = "sd_card";

static sdmmc_card_t *s_card = NULL;
static int           s_ref  = 0;

esp_err_t sd_card_mount(void)
{
    if (s_ref > 0) {
        s_ref++;
        ESP_LOGI(TAG, "already mounted, ref=%d", s_ref);
        return ESP_OK;
    }

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk   = SD_PIN_CLK;
    slot.cmd   = SD_PIN_CMD;
    slot.d0    = SD_PIN_D0;
    slot.d1    = SD_PIN_D1;
    slot.d2    = SD_PIN_D2;
    slot.d3    = SD_PIN_D3;
    slot.width = 4;

    esp_vfs_fat_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files = 8,
        .allocation_unit_size = CONFIG_WL_SECTOR_SIZE,
    };

    esp_err_t ret = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot,
                                             &mount_cfg, &s_card);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "SD mount failed: %s", esp_err_to_name(ret));
        s_card = NULL;
        return ret;
    }

    s_ref = 1;
    ESP_LOGI(TAG, "SD mounted at %s", SD_MOUNT_POINT);
    return ESP_OK;
}

esp_err_t sd_card_unmount(void)
{
    if (s_ref <= 0) return ESP_OK;

    s_ref--;
    if (s_ref == 0 && s_card) {
        esp_err_t ret = esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, s_card);
        s_card = NULL;
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "SD unmounted");
        }
        return ret;
    }

    ESP_LOGI(TAG, "unmount deferred, ref=%d", s_ref);
    return ESP_OK;
}

bool sd_card_is_mounted(void)
{
    return s_ref > 0 && s_card != NULL;
}

bool sd_card_get_space(sd_card_space_t *out)
{
    if (!out) return false;
    if (s_ref <= 0 || s_card == NULL) return false;

    /* 使用 FATFS 原生 API（比 VFS statvfs 更可靠） */
    FATFS  *fs;
    DWORD   free_clust;
    FRESULT fr = f_getfree("0:", &free_clust, &fs);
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
