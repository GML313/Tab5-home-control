/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "storage/sdcard_probe.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>

#include "bsp/esp-bsp.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"

static const char *TAG = "sdcard_probe";
static bool s_mounted_by_module;

esp_err_t storage_sdcard_probe_mount(void)
{
    if (s_mounted_by_module) {
        ESP_LOGI(TAG, "SD card is already mounted at %s", BSP_SD_MOUNT_POINT);
        return ESP_OK;
    }

    if (bsp_sdcard_get_handle() != NULL) {
        ESP_LOGW(TAG, "SD card is already mounted by another owner");
        return ESP_ERR_INVALID_STATE;
    }

    /* Keep this explicit so this probe cannot format a card on mount failure. */
    const esp_vfs_fat_sdmmc_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024,
        .disk_status_check_enable = false,
        .use_one_fat = false,
    };
    bsp_sdcard_cfg_t cfg = {
        .mount = &mount_config,
    };

    ESP_LOGI(TAG, "Probing Tab5 SDMMC card and FAT filesystem at %s (format disabled)",
             BSP_SD_MOUNT_POINT);
    const esp_err_t err = bsp_sdcard_sdmmc_mount(&cfg);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SD card absent or FAT mount failed: %s (0x%x)",
                 esp_err_to_name(err), (unsigned)err);

        /*
         * The pinned BSP creates an SD power-control handle before the mount
         * attempt. Its unmount API releases that handle even when no VFS card
         * was registered; IDF returns ESP_ERR_INVALID_ARG for that no-card
         * unmount case, which is expected here.
         */
        (void)bsp_sdcard_unmount();
        return err;
    }

    sdmmc_card_t *card = bsp_sdcard_get_handle();
    if (card == NULL) {
        ESP_LOGE(TAG, "BSP mount succeeded without returning an SD card handle");
        (void)bsp_sdcard_unmount();
        return ESP_FAIL;
    }

    s_mounted_by_module = true;
    ESP_LOGI(TAG, "SD card geometry: %d sectors x %d bytes/sector",
             card->csd.capacity, card->csd.sector_size);
    sdmmc_card_print_info(stdout, card);

    uint64_t total_bytes = 0;
    uint64_t free_bytes = 0;
    const esp_err_t info_err = esp_vfs_fat_info(BSP_SD_MOUNT_POINT,
                                                &total_bytes,
                                                &free_bytes);
    if (info_err == ESP_OK) {
        ESP_LOGI(TAG, "FAT filesystem at %s: total=%" PRIu64 " bytes, free=%" PRIu64 " bytes",
                 BSP_SD_MOUNT_POINT, total_bytes, free_bytes);
    } else {
        ESP_LOGW(TAG, "Mounted FAT filesystem, but volume statistics failed: %s (0x%x)",
                 esp_err_to_name(info_err), (unsigned)info_err);
    }

    ESP_LOGI(TAG, "SD card mount succeeded at %s", BSP_SD_MOUNT_POINT);
    return ESP_OK;
}

esp_err_t storage_sdcard_unmount(void)
{
    if (!s_mounted_by_module) {
        return ESP_OK;
    }

    const esp_err_t err = bsp_sdcard_unmount();
    s_mounted_by_module = false;
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "SD card unmounted from %s", BSP_SD_MOUNT_POINT);
    } else {
        ESP_LOGE(TAG, "SD card unmount failed: %s (0x%x)",
                 esp_err_to_name(err), (unsigned)err);
    }
    return err;
}

const char *storage_sdcard_mount_path(void)
{
    return BSP_SD_MOUNT_POINT;
}
