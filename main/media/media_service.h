/*
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TAB5_MEDIA_SERVICE_H
#define TAB5_MEDIA_SERVICE_H

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The catalog is dynamic, but deliberately bounded so a huge card cannot
 * exhaust PSRAM. The UI only instantiates one page of rows at a time. */
#define MEDIA_BROWSER_MAX_ENTRIES 1024
#define MEDIA_PATH_MAX_LEN        512
#define MEDIA_WAV_DEFAULT_VOLUME  50

typedef enum {
    MEDIA_FILE_TYPE_WAV = 0,
    MEDIA_FILE_TYPE_JPEG,
    MEDIA_FILE_TYPE_OGG,
    MEDIA_FILE_TYPE_MP3,
    MEDIA_FILE_TYPE_FLAC,
    MEDIA_FILE_TYPE_M4A,
    MEDIA_FILE_TYPE_AAC,
} media_file_type_t;

typedef struct {
    media_file_type_t type;
    /* Absolute VFS path, ready for a player or UI display. */
    char path[MEDIA_PATH_MAX_LEN];
} media_file_entry_t;

typedef struct {
    /* Entries are allocated from PSRAM and grow on demand. */
    media_file_entry_t *entries;
    size_t count;
    size_t capacity;
    /* True when the scan could not include every media file (entry cap,
     * path-length limit, or directory-queue limit). */
    bool truncated;
} media_file_list_t;

/** Release the dynamic entry array and reset the list. */
void media_file_list_clear(media_file_list_t *list);

/**
 * Append one entry, growing the PSRAM-backed array as needed. Returns
 * ESP_ERR_INVALID_SIZE and sets list->truncated when the entry cap is reached,
 * or ESP_ERR_NO_MEM when PSRAM cannot grow.
 */
esp_err_t media_file_list_append(media_file_list_t *list,
                                 const media_file_entry_t *entry);

bool media_file_type_is_audio(media_file_type_t type);

/** Short uppercase format name for logs/status labels. */
const char *media_file_type_name(media_file_type_t type);

/**
 * Recursively scan directory and all descendant directories for .wav, .ogg,
 * .opus, .mp3, .flac, .m4a, .aac, .jpg, and .jpeg. Traversal is breadth-first;
 * hidden files/directories and Windows metadata directories are skipped.
 *
 * The scanner clears result before scanning and allocates entries dynamically
 * from PSRAM. directory must be an absolute path equal to BSP_SD_MOUNT_POINT
 * or STORAGE_USB_MOUNT_POINT, or a child directory of either mount. This
 * function does not mount, unmount, or modify a volume. The selected FAT volume
 * must already be mounted. A small directory queue is allocated from PSRAM and
 * is bounded; paths and the result list are bounded by MEDIA_PATH_MAX_LEN and
 * MEDIA_BROWSER_MAX_ENTRIES.
 *
 * Caller context/locking: call from a non-LVGL task. The caller must serialize
 * this call with the audio players and SD/USB mount/unmount operations using
 * the application's shared filesystem mutex. Do not hold the LVGL display lock
 * while scanning. On an I/O error, count may contain partial results.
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
 * 16-bit samples. Other WAV variants return ESP_ERR_NOT_SUPPORTED. Output
 * volume is the percentage last set with media_player_set_volume(); it defaults
 * to MEDIA_WAV_DEFAULT_VOLUME. Playback streams bounded blocks from SD or USB
 * storage and never loads a whole track into RAM.
 *
 * Caller context/locking: call from a dedicated non-LVGL FreeRTOS task; this
 * call blocks until end-of-file, an error, or a stop request. The source FAT
 * volume must already be mounted. filesystem_mutex is the application-owned
 * mutex also used by media_browser_scan_directory() and SD/USB mount/unmount
 * operations; the player acquires it itself and releases it while paused. Do
 * not hold the LVGL display lock. This routine owns the BSP speaker codec while
 * playing.
 *
 * File and codec cleanup occurs before this function returns, including after
 * a stop request. A user stop is reported as ESP_OK. Pause/resume is controlled
 * by media_player_request_pause() and media_player_request_resume(); while
 * paused the player keeps the source file and decoder state open but releases
 * the audio codec and filesystem mutex so another audio path can use them.
 */
esp_err_t media_wav_player_play(const char *path,
                                SemaphoreHandle_t filesystem_mutex);

/**
 * Decode and play a compressed audio file through the Tab5 speaker.
 *
 * Supported types are OGG/Opus, MP3, FLAC, AAC, and M4A. The Espressif
 * simple-decoder path reports the sample rate, channels, and bit depth; this
 * player accepts 16-bit PCM and also FLAC's 24/32-bit packed PCM, downconverting
 * the latter to 16-bit for the speaker. Only one or two channels are accepted.
 * Other input formats must use media_wav_player_play(). The source volume must
 * already be mounted.
 * filesystem_mutex is acquired and released by the player (and released
 * while paused), with the same rules as media_wav_player_play(). Output
 * volume follows media_player_set_volume().
 */
esp_err_t media_audio_player_play(const char *path, media_file_type_t type,
                                  SemaphoreHandle_t filesystem_mutex);

/**
 * Set the output volume for local audio players as a percentage in [0, 100].
 *
 * May be called from another FreeRTOS task before or during playback. A
 * running player applies the new level at its next audio block. The level is
 * retained across pause/resume and becomes the starting level for the next
 * local playback. It does not affect the Xiaozhi assistant volume.
 */
esp_err_t media_player_set_volume(int volume);

/** Return the local-player output volume currently requested, in [0, 100]. */
int media_player_get_volume(void);

/**
 * Clear a latched stop request before starting a new playback.
 *
 * Stop requests remain latched through player teardown so a stop issued
 * between repeated tracks cannot be lost. A new user-initiated playback must
 * call this once before invoking a player.
 */
void media_player_clear_stop_request(void);

/** Return whether a stop request is currently latched. */
bool media_player_is_stop_requested(void);

/**
 * Request playback to stop after the current bounded audio block.
 *
 * May be called from another FreeRTOS task while a media player is running.
 * It does not take the application's SD/filesystem mutex. The request is
 * latched even when no player is active, so a stop issued between repeated
 * tracks is not lost; clear it with media_player_clear_stop_request() before
 * a new playback. Returns ESP_ERR_INVALID_STATE when no player is active,
 * while still latching the request. This is not an ISR-safe API; cleanup is
 * performed by the playback task.
 */
esp_err_t media_wav_player_request_stop(void);

/**
 * Request a running player (WAV or OGG) to pause at the next bounded block.
 * The player closes the speaker codec and releases the filesystem mutex before
 * reporting the paused state. The source file and decoder state are retained.
 *
 * May be called from another FreeRTOS task. Returns ESP_ERR_INVALID_STATE when
 * no player is active. Calling it while already paused is harmless.
 */
esp_err_t media_player_request_pause(void);

/**
 * Resume a paused player. The player reacquires the filesystem mutex and reopens
 * the speaker codec before continuing from the same position.
 */
esp_err_t media_player_request_resume(void);

/**
 * Wait until a running player has released the audio path for pause, or until
 * no player remains active. timeout_ms bounds the wait.
 */
esp_err_t media_player_wait_paused(uint32_t timeout_ms);

bool media_player_is_active(void);
bool media_player_is_paused(void);

#ifdef __cplusplus
}
#endif

#endif /* TAB5_MEDIA_SERVICE_H */
