/*
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TAB5_MEDIA_SERVICE_H
#define TAB5_MEDIA_SERVICE_H

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Enumeration is deliberately bounded. Keep the list in static/PSRAM storage
 * or on a task with enough stack; it is too large for a small UI task stack. */
#define MEDIA_BROWSER_MAX_ENTRIES 32
#define MEDIA_PATH_MAX_LEN        512
#define MEDIA_WAV_DEFAULT_VOLUME  50

typedef enum {
    MEDIA_FILE_TYPE_WAV = 0,
    MEDIA_FILE_TYPE_JPEG,
    MEDIA_FILE_TYPE_OGG,
} media_file_type_t;

typedef struct {
    media_file_type_t type;
    /* Absolute VFS path, ready for a player or UI display. */
    char path[MEDIA_PATH_MAX_LEN];
} media_file_entry_t;

typedef struct {
    size_t count;
    /* True when more supported regular files existed than fit in entries. */
    bool truncated;
    media_file_entry_t entries[MEDIA_BROWSER_MAX_ENTRIES];
} media_file_list_t;

/**
 * Scan direct regular-file children of directory for .wav, .ogg, .opus, .jpg,
 * and .jpeg.
 *
 * directory must be an absolute path equal to BSP_SD_MOUNT_POINT or
 * STORAGE_USB_MOUNT_POINT, or a child directory of either mount. This function
 * does not recurse, mount, unmount, or modify a volume. The selected FAT volume
 * must already be mounted.
 *
 * Caller context/locking: call from a non-LVGL task. The caller must serialize
 * this call with media_wav_player_play() and SD/USB mount/unmount operations
 * using the application's shared filesystem mutex. Do not hold the LVGL
 * display lock while scanning. On an I/O error, count may contain partial
 * results.
 */
esp_err_t media_browser_scan_directory(const char *directory,
                                       media_file_list_t *result);

/**
 * Return the basename within an entry path (or NULL for an invalid entry).
 * The returned pointer is owned by entry and remains valid with it.
 */
const char *media_file_basename(const media_file_entry_t *entry);

/**
 * Play one PCM WAV file synchronously through the Tab5 speaker.
 *
 * Accepted WAV format is RIFF/WAVE PCM format tag 1, 48 kHz, mono, signed
 * 16-bit samples. Other WAV variants return ESP_ERR_NOT_SUPPORTED. volume is
 * the codec output-volume percentage in [0, 100]. Playback streams bounded
 * blocks from SD or USB storage and never loads a whole track into RAM.
 *
 * Caller context/locking: call from a dedicated non-LVGL FreeRTOS task; this
 * call blocks until end-of-file, an error, or a stop request. The source FAT
 * volume must already be mounted. The caller must hold the same application-owned
 * filesystem mutex used for media_browser_scan_directory() and SD/USB mount /
 * unmount operations for this call's full duration. Do not hold the LVGL
 * display lock. This routine owns the BSP speaker codec for the duration.
 *
 * File and codec cleanup occurs before this function returns, including after
 * a stop request. A user stop is reported as ESP_OK.
 */
esp_err_t media_wav_player_play(const char *path, int volume);

/**
 * Decode and play an OGG or Ogg Opus file through the Tab5 speaker.
 * The selected Espressif decoder must support the stream's contained codec.
 * The source volume must already be mounted and the caller must hold the
 * application's shared filesystem mutex for the duration.
 */
esp_err_t media_ogg_player_play(const char *path, int volume);

/**
 * Request playback to stop after the current bounded audio block.
 *
 * May be called from another FreeRTOS task while a media player is running.
 * It does not take the application's SD/filesystem mutex. This is
 * not an ISR-safe API; cleanup is performed by the playback task.
 */
esp_err_t media_wav_player_request_stop(void);

#ifdef __cplusplus
}
#endif

#endif /* TAB5_MEDIA_SERVICE_H */
