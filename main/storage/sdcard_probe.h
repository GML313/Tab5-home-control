/*
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Probe and mount the Tab5 microSD card through the BSP SDMMC interface.
 *
 * Formatting is explicitly disabled. This function reads card/filesystem
 * metadata for diagnostics and performs no file writes, erases, or formatting.
 * On success, the FAT filesystem is available at storage_sdcard_mount_path().
 * A successful return means a card and mountable FAT filesystem were found.
 * The IDF VFS mount is not enforced read-only for later application callers.
 */
esp_err_t storage_sdcard_probe_mount(void);

/** Unmount the microSD card if this module mounted it. */
esp_err_t storage_sdcard_unmount(void);

/** Return the BSP-configured microSD mount path. */
const char *storage_sdcard_mount_path(void);

#ifdef __cplusplus
}
#endif
