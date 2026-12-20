/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "media_service.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <dirent.h>
#include <strings.h>

#include "bsp/m5stack_tab5.h"
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "esp_audio_dec_default.h"
#include "esp_audio_simple_dec.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "storage/usb_storage.h"

#define WAV_SAMPLE_RATE_HZ       48000U
#define WAV_CHANNELS             1U
#define WAV_BITS_PER_SAMPLE      16U
#define WAV_BYTES_PER_FRAME      2U
/* 2,400 mono frames at 48 kHz: 50 ms per bounded storage read/write. */
#define WAV_STREAM_BLOCK_BYTES   (2400U * WAV_BYTES_PER_FRAME)
#define AUDIO_INPUT_CHUNK_BYTES    4096U
#define AUDIO_OUTPUT_INITIAL_BYTES 8192U
/* FLAC frames can use large block sizes and 24/32-bit samples; grow lazily from
 * PSRAM only when the decoder asks for a bigger output frame. */
#define AUDIO_OUTPUT_MAX_BYTES    (1024U * 1024U)

static const char *TAG = "media_service";

static int16_t s_wav_block[WAV_STREAM_BLOCK_BYTES / sizeof(int16_t)]
    __attribute__((aligned(16)));
static portMUX_TYPE s_player_state_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_player_active;
static bool s_player_stop_requested;
static bool s_player_pause_requested;
static bool s_player_paused;
static int s_player_volume = MEDIA_WAV_DEFAULT_VOLUME;

typedef struct {
    uint32_t data_size;
    long data_offset;
} wav_data_info_t;

static bool path_is_under_mount(const char *path, const char *mount)
{
    if (path == NULL || mount == NULL || path[0] != '/' ||
        strchr(path, '\\') != NULL) {
        return false;
    }

    size_t mount_length = strlen(mount);
    while (mount_length > 1 && mount[mount_length - 1] == '/') {
        --mount_length;
    }

    if (strncmp(path, mount, mount_length) != 0 ||
        (path[mount_length] != '\0' && path[mount_length] != '/')) {
        return false;
    }

    /* Do not allow an input path to escape the mount via dot components. */
    const char *component = path + mount_length;
    while (*component != '\0') {
        while (*component == '/') {
            ++component;
        }
        const char *component_end = component;
        while (*component_end != '\0' && *component_end != '/') {
            ++component_end;
        }
        const size_t component_length = (size_t)(component_end - component);
        if ((component_length == 1 && component[0] == '.') ||
            (component_length == 2 && component[0] == '.' &&
             component[1] == '.')) {
            return false;
        }
        component = component_end;
    }

    return true;
}

static bool storage_mount_is_ready_for_path(const char *path)
{
    if (path_is_under_mount(path, BSP_SD_MOUNT_POINT)) {
        return bsp_sdcard_get_handle() != NULL;
    }
    if (path_is_under_mount(path, STORAGE_USB_MOUNT_POINT)) {
        return storage_usb_msc_is_mounted();
    }
    return false;
}

static const char *basename_from_path(const char *path)
{
    if (path == NULL) {
        return NULL;
    }

    const char *basename = strrchr(path, '/');
    return basename != NULL ? basename + 1 : path;
}

const char *media_file_basename(const media_file_entry_t *entry)
{
    if (entry == NULL || entry->path[0] == '\0') {
        return NULL;
    }
    return basename_from_path(entry->path);
}

bool media_file_type_is_audio(media_file_type_t type)
{
    switch (type) {
    case MEDIA_FILE_TYPE_WAV:
    case MEDIA_FILE_TYPE_OGG:
    case MEDIA_FILE_TYPE_MP3:
    case MEDIA_FILE_TYPE_FLAC:
    case MEDIA_FILE_TYPE_M4A:
    case MEDIA_FILE_TYPE_AAC:
        return true;
    case MEDIA_FILE_TYPE_JPEG:
    default:
        return false;
    }
}

const char *media_file_type_name(media_file_type_t type)
{
    switch (type) {
    case MEDIA_FILE_TYPE_WAV:
        return "WAV";
    case MEDIA_FILE_TYPE_JPEG:
        return "JPG";
    case MEDIA_FILE_TYPE_OGG:
        return "OGG";
    case MEDIA_FILE_TYPE_MP3:
        return "MP3";
    case MEDIA_FILE_TYPE_FLAC:
        return "FLAC";
    case MEDIA_FILE_TYPE_M4A:
        return "M4A";
    case MEDIA_FILE_TYPE_AAC:
        return "AAC";
    default:
        return "?";
    }
}

void media_file_list_clear(media_file_list_t *list)
{
    if (list == NULL) {
        return;
    }
    if (list->entries != NULL) {
        heap_caps_free(list->entries);
    }
    memset(list, 0, sizeof(*list));
}

esp_err_t media_file_list_append(media_file_list_t *list,
                                 const media_file_entry_t *entry)
{
    if (list == NULL || entry == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (list->count >= MEDIA_BROWSER_MAX_ENTRIES) {
        list->truncated = true;
        return ESP_ERR_INVALID_SIZE;
    }
    if (list->count == list->capacity) {
        size_t next_capacity =
            list->capacity == 0 ? 32U : list->capacity * 2U;
        if (next_capacity > MEDIA_BROWSER_MAX_ENTRIES) {
            next_capacity = MEDIA_BROWSER_MAX_ENTRIES;
        }
        media_file_entry_t *grown = heap_caps_realloc(
            list->entries, next_capacity * sizeof(*grown),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (grown == NULL) {
            list->truncated = true;
            return ESP_ERR_NO_MEM;
        }
        list->entries = grown;
        list->capacity = next_capacity;
    }
    list->entries[list->count++] = *entry;
    return ESP_OK;
}

static media_file_type_t supported_file_type(const char *name, bool *supported)
{
    const char *basename = basename_from_path(name);
    const char *extension = strrchr(basename, '.');
    *supported = false;
    if (extension == NULL) {
        return MEDIA_FILE_TYPE_WAV;
    }

    ++extension;
    static const struct {
        const char *extension;
        media_file_type_t type;
    } formats[] = {
        {"wav", MEDIA_FILE_TYPE_WAV},
        {"jpg", MEDIA_FILE_TYPE_JPEG},
        {"jpeg", MEDIA_FILE_TYPE_JPEG},
        {"ogg", MEDIA_FILE_TYPE_OGG},
        {"opus", MEDIA_FILE_TYPE_OGG},
        {"mp3", MEDIA_FILE_TYPE_MP3},
        {"flac", MEDIA_FILE_TYPE_FLAC},
        {"m4a", MEDIA_FILE_TYPE_M4A},
        {"aac", MEDIA_FILE_TYPE_AAC},
    };

    for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
        if (strcasecmp(extension, formats[i].extension) == 0) {
            *supported = true;
            return formats[i].type;
        }
    }
    return MEDIA_FILE_TYPE_WAV;
}

static int compare_ascii_case_insensitive(const char *left, const char *right)
{
    while (*left != '\0' && *right != '\0') {
        const int left_ch = tolower((unsigned char)*left);
        const int right_ch = tolower((unsigned char)*right);
        if (left_ch != right_ch) {
            return left_ch - right_ch;
        }
        ++left;
        ++right;
    }
    return tolower((unsigned char)*left) - tolower((unsigned char)*right);
}

static int compare_media_entries(const void *left, const void *right)
{
    const media_file_entry_t *left_entry = left;
    const media_file_entry_t *right_entry = right;
    const int name_order = compare_ascii_case_insensitive(
        basename_from_path(left_entry->path),
        basename_from_path(right_entry->path));

    if (name_order != 0) {
        return name_order;
    }
    return strcmp(left_entry->path, right_entry->path);
}

static esp_err_t error_from_errno(int error_number)
{
    switch (error_number) {
    case ENOENT:
        return ESP_ERR_NOT_FOUND;
    case ENOTDIR:
    case EINVAL:
        return ESP_ERR_INVALID_ARG;
    case ENOMEM:
        return ESP_ERR_NO_MEM;
    default:
        return ESP_FAIL;
    }
}

#define MEDIA_SCAN_MAX_PENDING_DIRS 1024U

typedef struct media_scan_dir_node {
    struct media_scan_dir_node *next;
    char path[];
} media_scan_dir_node_t;

static bool media_scan_name_is_skipped(const char *name)
{
    if (name == NULL || name[0] == '.' || name[0] == '$') {
        return true;
    }
    return strcasecmp(name, "System Volume Information") == 0;
}

static esp_err_t media_scan_queue_push(media_scan_dir_node_t **head,
                                       media_scan_dir_node_t **tail,
                                       size_t *pending,
                                       const char *path)
{
    if (head == NULL || tail == NULL || pending == NULL || path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (*pending >= MEDIA_SCAN_MAX_PENDING_DIRS) {
        return ESP_ERR_NO_MEM;
    }
    const size_t path_size = strlen(path) + 1U;
    if (path_size > MEDIA_PATH_MAX_LEN) {
        return ESP_ERR_INVALID_SIZE;
    }
    media_scan_dir_node_t *node = heap_caps_malloc(
        sizeof(*node) + path_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (node == NULL) {
        node = malloc(sizeof(*node) + path_size);
    }
    if (node == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(node->path, path, path_size);
    node->next = NULL;
    if (*tail != NULL) {
        (*tail)->next = node;
    } else {
        *head = node;
    }
    *tail = node;
    ++*pending;
    return ESP_OK;
}

esp_err_t media_browser_scan_directory(const char *directory,
                                       media_file_list_t *result)
{
    if (result == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    media_file_list_clear(result);

    if (directory == NULL ||
        (!path_is_under_mount(directory, BSP_SD_MOUNT_POINT) &&
         !path_is_under_mount(directory, STORAGE_USB_MOUNT_POINT)) ||
        strlen(directory) >= MEDIA_PATH_MAX_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!storage_mount_is_ready_for_path(directory)) {
        return ESP_ERR_INVALID_STATE;
    }

    media_scan_dir_node_t *head = NULL;
    media_scan_dir_node_t *tail = NULL;
    size_t pending = 0;
    esp_err_t status =
        media_scan_queue_push(&head, &tail, &pending, directory);
    if (status != ESP_OK) {
        return status;
    }

    bool stop = false;
    bool first_directory = true;
    while (head != NULL && !stop) {
        media_scan_dir_node_t *node = head;
        const bool is_root = first_directory;
        first_directory = false;
        const char *current_directory = node->path;

        DIR *dir = opendir(current_directory);
        if (dir == NULL) {
            const esp_err_t open_err = error_from_errno(errno);
            if (is_root) {
                status = open_err;
                stop = true;
                ESP_LOGW(TAG, "Media root open failed: %s",
                         esp_err_to_name(open_err));
            } else {
                ESP_LOGD(TAG, "Skipping unreadable media directory %s: %s",
                         current_directory, esp_err_to_name(open_err));
            }
        } else {
            for (;;) {
                errno = 0;
                struct dirent *item = readdir(dir);
                if (item == NULL) {
                    if (errno != 0) {
                        const esp_err_t read_err = error_from_errno(errno);
                        if (is_root) {
                            status = read_err;
                            stop = true;
                        } else {
                            ESP_LOGD(TAG,
                                     "Skipping partially readable media directory %s: %s",
                                     current_directory,
                                     esp_err_to_name(read_err));
                        }
                    }
                    break;
                }

                if (media_scan_name_is_skipped(item->d_name)) {
                    continue;
                }

                char full_path[MEDIA_PATH_MAX_LEN];
                const int path_length = snprintf(
                    full_path, sizeof(full_path), "%s%s%s", current_directory,
                    current_directory[strlen(current_directory) - 1] == '/'
                        ? ""
                        : "/",
                    item->d_name);
                if (path_length < 0 ||
                    (size_t)path_length >= sizeof(full_path)) {
                    result->truncated = true;
                    continue;
                }

                struct stat file_status;
                if (stat(full_path, &file_status) != 0) {
                    continue;
                }

                if (S_ISDIR(file_status.st_mode)) {
                    if (media_scan_queue_push(&head, &tail, &pending,
                                              full_path) != ESP_OK) {
                        result->truncated = true;
                    }
                    continue;
                }

                if (!S_ISREG(file_status.st_mode)) {
                    continue;
                }

                bool supported = false;
                const media_file_type_t file_type =
                    supported_file_type(item->d_name, &supported);
                if (!supported) {
                    continue;
                }

                media_file_entry_t entry = {
                    .type = file_type,
                };
                memcpy(entry.path, full_path, (size_t)path_length + 1U);
                const esp_err_t append_err =
                    media_file_list_append(result, &entry);
                if (append_err != ESP_OK) {
                    result->truncated = true;
                    if (append_err == ESP_ERR_NO_MEM) {
                        status = append_err;
                    }
                    stop = true;
                    break;
                }
            }

            if (closedir(dir) != 0 && is_root && status == ESP_OK) {
                status = error_from_errno(errno);
                stop = true;
            }
        }

        media_scan_dir_node_t *next = node->next;
        head = next;
        if (head == NULL) {
            tail = NULL;
        }
        free(node);
        --pending;
    }

    while (head != NULL) {
        media_scan_dir_node_t *next = head->next;
        free(head);
        head = next;
    }

    if (result->count > 1) {
        qsort(result->entries, result->count, sizeof(result->entries[0]),
              compare_media_entries);
    }
    return status;
}

static uint16_t read_le_u16(const uint8_t *bytes)
{
    return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

static uint32_t read_le_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] |
           ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

static bool read_exact(FILE *file, void *buffer, size_t length)
{
    return fread(buffer, 1, length, file) == length;
}

static esp_err_t seek_to(FILE *file, uint64_t offset)
{
    if (offset > (uint64_t)LONG_MAX) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return fseek(file, (long)offset, SEEK_SET) == 0
               ? ESP_OK
               : ESP_FAIL;
}

static esp_err_t find_pcm_wav_data(FILE *file, wav_data_info_t *data_info)
{
    uint8_t riff_header[12];
    if (!read_exact(file, riff_header, sizeof(riff_header))) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (memcmp(riff_header, "RIFF", 4) != 0 ||
        memcmp(riff_header + 8, "WAVE", 4) != 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }

    const uint64_t riff_end = (uint64_t)read_le_u32(riff_header + 4) + 8U;
    if (riff_end < sizeof(riff_header) || riff_end > (uint64_t)LONG_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }

    const long header_end = ftell(file);
    if (header_end < 0 || fseek(file, 0, SEEK_END) != 0) {
        return ESP_FAIL;
    }
    const long file_size = ftell(file);
    if (file_size < 0 || fseek(file, header_end, SEEK_SET) != 0) {
        return ESP_FAIL;
    }
    if (riff_end > (uint64_t)file_size) {
        return ESP_ERR_INVALID_SIZE;
    }

    bool have_format = false;
    bool have_data = false;
    uint8_t chunk_header[8];

    for (;;) {
        const long chunk_header_offset = ftell(file);
        if (chunk_header_offset < 0) {
            return ESP_FAIL;
        }
        if ((uint64_t)chunk_header_offset > riff_end ||
            riff_end - (uint64_t)chunk_header_offset < sizeof(chunk_header)) {
            break;
        }
        if (!read_exact(file, chunk_header, sizeof(chunk_header))) {
            return ESP_ERR_INVALID_SIZE;
        }

        const uint32_t chunk_size = read_le_u32(chunk_header + 4);
        const long chunk_data_offset = ftell(file);
        if (chunk_data_offset < 0) {
            return ESP_FAIL;
        }

        const uint64_t chunk_end = (uint64_t)chunk_data_offset + chunk_size;
        const uint64_t padded_end = chunk_end + (chunk_size & 1U);
        if (padded_end < chunk_end || padded_end > riff_end ||
            padded_end > (uint64_t)LONG_MAX) {
            return ESP_ERR_INVALID_SIZE;
        }

        if (memcmp(chunk_header, "fmt ", 4) == 0) {
            uint8_t format[16];
            if (chunk_size < sizeof(format) ||
                !read_exact(file, format, sizeof(format))) {
                return ESP_ERR_INVALID_SIZE;
            }

            const uint16_t format_tag = read_le_u16(format);
            const uint16_t channels = read_le_u16(format + 2);
            const uint32_t sample_rate = read_le_u32(format + 4);
            const uint32_t byte_rate = read_le_u32(format + 8);
            const uint16_t block_align = read_le_u16(format + 12);
            const uint16_t bits_per_sample = read_le_u16(format + 14);

            if (format_tag != 1 || channels != WAV_CHANNELS ||
                sample_rate != WAV_SAMPLE_RATE_HZ ||
                bits_per_sample != WAV_BITS_PER_SAMPLE) {
                return ESP_ERR_NOT_SUPPORTED;
            }
            if (block_align != WAV_BYTES_PER_FRAME ||
                byte_rate != WAV_SAMPLE_RATE_HZ * WAV_BYTES_PER_FRAME) {
                return ESP_ERR_INVALID_SIZE;
            }
            have_format = true;
        } else if (memcmp(chunk_header, "data", 4) == 0 && !have_data) {
            data_info->data_offset = chunk_data_offset;
            data_info->data_size = chunk_size;
            have_data = true;
        }

        const esp_err_t seek_status = seek_to(file, padded_end);
        if (seek_status != ESP_OK) {
            return seek_status;
        }
    }

    if (!have_format || !have_data) {
        return ESP_ERR_INVALID_SIZE;
    }
    if ((data_info->data_size % WAV_BYTES_PER_FRAME) != 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    return seek_to(file, (uint64_t)data_info->data_offset);
}

static bool claim_player(void)
{
    bool claimed = false;
    portENTER_CRITICAL(&s_player_state_mux);
    if (!s_player_active) {
        s_player_active = true;
        s_player_pause_requested = false;
        s_player_paused = false;
        claimed = true;
    }
    portEXIT_CRITICAL(&s_player_state_mux);
    return claimed;
}

static void release_player(void)
{
    portENTER_CRITICAL(&s_player_state_mux);
    s_player_active = false;
    s_player_pause_requested = false;
    s_player_paused = false;
    portEXIT_CRITICAL(&s_player_state_mux);
}

static bool player_stop_requested(void)
{
    bool stop_requested;
    portENTER_CRITICAL(&s_player_state_mux);
    stop_requested = s_player_stop_requested;
    portEXIT_CRITICAL(&s_player_state_mux);
    return stop_requested;
}

static bool player_pause_requested(void)
{
    bool pause_requested;
    portENTER_CRITICAL(&s_player_state_mux);
    pause_requested = s_player_pause_requested;
    portEXIT_CRITICAL(&s_player_state_mux);
    return pause_requested;
}

static void player_set_paused(bool paused)
{
    portENTER_CRITICAL(&s_player_state_mux);
    s_player_paused = paused;
    portEXIT_CRITICAL(&s_player_state_mux);
}

bool media_player_is_active(void)
{
    bool active;
    portENTER_CRITICAL(&s_player_state_mux);
    active = s_player_active;
    portEXIT_CRITICAL(&s_player_state_mux);
    return active;
}

bool media_player_is_paused(void)
{
    bool paused;
    portENTER_CRITICAL(&s_player_state_mux);
    paused = s_player_paused;
    portEXIT_CRITICAL(&s_player_state_mux);
    return paused;
}

esp_err_t media_wav_player_request_stop(void)
{
    esp_err_t result = ESP_OK;
    portENTER_CRITICAL(&s_player_state_mux);
    s_player_stop_requested = true;
    if (!s_player_active) {
        result = ESP_ERR_INVALID_STATE;
    }
    portEXIT_CRITICAL(&s_player_state_mux);
    return result;
}

static int player_volume_requested(void)
{
    int volume;
    portENTER_CRITICAL(&s_player_state_mux);
    volume = s_player_volume;
    portEXIT_CRITICAL(&s_player_state_mux);
    return volume;
}

esp_err_t media_player_set_volume(int volume)
{
    if (volume < 0 || volume > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&s_player_state_mux);
    s_player_volume = volume;
    portEXIT_CRITICAL(&s_player_state_mux);
    return ESP_OK;
}

int media_player_get_volume(void)
{
    return player_volume_requested();
}

void media_player_clear_stop_request(void)
{
    portENTER_CRITICAL(&s_player_state_mux);
    s_player_stop_requested = false;
    portEXIT_CRITICAL(&s_player_state_mux);
}

bool media_player_is_stop_requested(void)
{
    return player_stop_requested();
}

esp_err_t media_player_request_pause(void)
{
    esp_err_t result = ESP_OK;
    portENTER_CRITICAL(&s_player_state_mux);
    if (!s_player_active) {
        result = ESP_ERR_INVALID_STATE;
    } else {
        s_player_pause_requested = true;
    }
    portEXIT_CRITICAL(&s_player_state_mux);
    return result;
}

esp_err_t media_player_request_resume(void)
{
    esp_err_t result = ESP_OK;
    portENTER_CRITICAL(&s_player_state_mux);
    if (!s_player_active || !s_player_pause_requested) {
        result = ESP_ERR_INVALID_STATE;
    } else {
        s_player_pause_requested = false;
    }
    portEXIT_CRITICAL(&s_player_state_mux);
    return result;
}

esp_err_t media_player_wait_paused(uint32_t timeout_ms)
{
    const TickType_t start = xTaskGetTickCount();
    const TickType_t timeout = pdMS_TO_TICKS(timeout_ms);
    for (;;) {
        bool paused;
        bool active;
        portENTER_CRITICAL(&s_player_state_mux);
        paused = s_player_paused;
        active = s_player_active;
        portEXIT_CRITICAL(&s_player_state_mux);
        if (paused) {
            return ESP_OK;
        }
        if (!active) {
            return ESP_ERR_INVALID_STATE;
        }
        if ((xTaskGetTickCount() - start) >= timeout) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

typedef struct {
    SemaphoreHandle_t filesystem_mutex;
    bool mutex_held;
    esp_codec_dev_handle_t speaker;
    bool speaker_open;
    bool speaker_init_attempted;
    bool audio_ready;
    esp_codec_dev_sample_info_t sample_info;
    int volume;
} media_output_t;

static bool player_lock_acquire(media_output_t *out)
{
    if (out->mutex_held) {
        return true;
    }
    if (out->filesystem_mutex == NULL) {
        return false;
    }
    while (!player_stop_requested()) {
        if (xSemaphoreTake(out->filesystem_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            out->mutex_held = true;
            return true;
        }
    }
    return false;
}

static void player_lock_release(media_output_t *out)
{
    if (out->mutex_held) {
        out->mutex_held = false;
        xSemaphoreGive(out->filesystem_mutex);
    }
}

static esp_err_t player_speaker_close(media_output_t *out)
{
    esp_err_t result = ESP_OK;
    if (out->speaker_open) {
        if (esp_codec_dev_close(out->speaker) != ESP_CODEC_DEV_OK) {
            result = ESP_FAIL;
        }
        out->speaker_open = false;
    }
    if (out->speaker != NULL) {
        esp_codec_dev_delete(out->speaker);
        out->speaker = NULL;
    }
    if (out->speaker_init_attempted) {
        const esp_err_t amp_result =
            bsp_feature_enable(BSP_FEATURE_SPEAKER, false);
        if (amp_result != ESP_OK && result == ESP_OK) {
            result = amp_result;
        }
        out->speaker_init_attempted = false;
    }
    return result;
}

static esp_err_t player_speaker_open(
    media_output_t *out, const esp_codec_dev_sample_info_t *sample_info)
{
    if (out->speaker_open) {
        return ESP_OK;
    }
    if (sample_info != NULL) {
        out->sample_info = *sample_info;
    }
    out->volume = player_volume_requested();
    out->speaker_init_attempted = true;
    out->speaker = bsp_audio_codec_speaker_init();
    if (out->speaker == NULL) {
        return ESP_FAIL;
    }
    if (esp_codec_dev_open(out->speaker, &out->sample_info) !=
        ESP_CODEC_DEV_OK) {
        esp_codec_dev_delete(out->speaker);
        out->speaker = NULL;
        return ESP_FAIL;
    }
    out->speaker_open = true;
    if (esp_codec_dev_set_out_vol(out->speaker, out->volume) !=
        ESP_CODEC_DEV_OK) {
        return ESP_FAIL;
    }
    out->audio_ready = true;
    return ESP_OK;
}

static esp_err_t player_apply_requested_volume(media_output_t *out)
{
    if (!out->speaker_open || out->speaker == NULL) {
        return ESP_OK;
    }
    const int requested = player_volume_requested();
    if (requested == out->volume) {
        return ESP_OK;
    }
    if (esp_codec_dev_set_out_vol(out->speaker, requested) !=
        ESP_CODEC_DEV_OK) {
        return ESP_FAIL;
    }
    out->volume = requested;
    ESP_LOGI(TAG, "PLAYER_VOLUME percent=%d", requested);
    return ESP_OK;
}

/* Close the speaker and hand the shared filesystem/audio mutex to another
 * owner while paused, then restore both before playback continues. */
static bool player_handle_pause(media_output_t *out, esp_err_t *result)
{
    if (player_stop_requested()) {
        return false;
    }
    if (!player_pause_requested()) {
        return true;
    }

    const bool reopen_speaker = out->audio_ready;
    const esp_err_t close_result = player_speaker_close(out);
    if (close_result != ESP_OK) {
        *result = close_result;
        return false;
    }
    player_lock_release(out);
    player_set_paused(true);
    ESP_LOGI(TAG, "PLAYER_PAUSED");
    while (player_pause_requested() && !player_stop_requested()) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    player_set_paused(false);
    if (player_stop_requested()) {
        return false;
    }
    if (!player_lock_acquire(out)) {
        return false;
    }
    if (reopen_speaker) {
        const esp_err_t open_result = player_speaker_open(out, NULL);
        if (open_result != ESP_OK) {
            *result = open_result;
            return false;
        }
    }
    ESP_LOGI(TAG, "PLAYER_RESUMED");
    return true;
}

esp_err_t media_wav_player_play(const char *path,
                                SemaphoreHandle_t filesystem_mutex)
{
    if (path == NULL || filesystem_mutex == NULL ||
        (!path_is_under_mount(path, BSP_SD_MOUNT_POINT) &&
         !path_is_under_mount(path, STORAGE_USB_MOUNT_POINT)) ||
        strlen(path) >= MEDIA_PATH_MAX_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!claim_player()) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t result = ESP_FAIL;
    FILE *file = NULL;
    media_output_t output = {
        .filesystem_mutex = filesystem_mutex,
    };

    if (!player_lock_acquire(&output)) {
        result = player_stop_requested() ? ESP_OK : ESP_ERR_INVALID_STATE;
        goto cleanup;
    }
    if (!storage_mount_is_ready_for_path(path)) {
        result = ESP_ERR_INVALID_STATE;
        goto cleanup;
    }

    file = fopen(path, "rb");
    if (file == NULL) {
        result = error_from_errno(errno);
        goto cleanup;
    }

    wav_data_info_t data_info = {0};
    result = find_pcm_wav_data(file, &data_info);
    if (result != ESP_OK) {
        goto cleanup;
    }

    if (player_stop_requested()) {
        result = ESP_OK;
        goto cleanup;
    }

    esp_codec_dev_sample_info_t sample_info = {
        .sample_rate = WAV_SAMPLE_RATE_HZ,
        .channel = WAV_CHANNELS,
        .bits_per_sample = WAV_BITS_PER_SAMPLE,
        .channel_mask = 0,
        .mclk_multiple = 0,
    };
    if (player_speaker_open(&output, &sample_info) != ESP_OK) {
        result = ESP_FAIL;
        goto cleanup;
    }

    result = ESP_OK;
    uint32_t remaining = data_info.data_size;
    while (remaining > 0) {
        if (!player_handle_pause(&output, &result)) {
            break;
        }

        const size_t block_size =
            remaining < sizeof(s_wav_block) ? remaining : sizeof(s_wav_block);
        if (!read_exact(file, s_wav_block, block_size)) {
            result = ESP_FAIL;
            break;
        }

        /* Avoid starting another block when stop/pause was requested during
         * the filesystem read. An in-progress codec write is bounded to 50ms. */
        if (!player_handle_pause(&output, &result)) {
            break;
        }
        if (player_apply_requested_volume(&output) != ESP_OK ||
            esp_codec_dev_write(output.speaker, s_wav_block,
                                (int)block_size) != ESP_CODEC_DEV_OK) {
            result = ESP_FAIL;
            break;
        }
        remaining -= (uint32_t)block_size;
    }

cleanup:
    if (player_speaker_close(&output) != ESP_OK && result == ESP_OK) {
        result = ESP_FAIL;
    }
    player_lock_release(&output);
    if (file != NULL && fclose(file) != 0 && result == ESP_OK) {
        result = ESP_FAIL;
    }

    release_player();
    return result;
}

static bool simple_decoder_type_for(media_file_type_t file_type,
                                    esp_audio_simple_dec_type_t *decoder_type)
{
    if (decoder_type == NULL) {
        return false;
    }
    switch (file_type) {
    case MEDIA_FILE_TYPE_OGG:
        *decoder_type = ESP_AUDIO_SIMPLE_DEC_TYPE_OGG;
        return true;
    case MEDIA_FILE_TYPE_MP3:
        *decoder_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
        return true;
    case MEDIA_FILE_TYPE_FLAC:
        *decoder_type = ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC;
        return true;
    case MEDIA_FILE_TYPE_M4A:
        *decoder_type = ESP_AUDIO_SIMPLE_DEC_TYPE_M4A;
        return true;
    case MEDIA_FILE_TYPE_AAC:
        *decoder_type = ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
        return true;
    default:
        return false;
    }
}

/* The speaker path is verified at 16-bit PCM. FLAC can decode 24/32-bit
 * samples; convert the packed little-endian PCM in place so ES8388/I2S does
 * not need the 24-bit clock recipe that the BSP's format reconfiguration
 * rejected before it could update the MCLK. */
static uint32_t player_pcm_to_s16(uint8_t *pcm, uint32_t bytes, uint8_t bits)
{
    const uint32_t bytes_per_sample = bits / 8U;
    if (pcm == NULL || bytes_per_sample < 3U) {
        return bytes;
    }
    const uint32_t sample_count = bytes / bytes_per_sample;
    uint8_t *out = pcm;
    for (uint32_t i = 0; i < sample_count; ++i) {
        const uint8_t *in = pcm + (size_t)i * bytes_per_sample;
        int32_t sample;
        if (bytes_per_sample == 3U) {
            sample = (int32_t)((uint32_t)in[0] |
                               ((uint32_t)in[1] << 8) |
                               ((uint32_t)in[2] << 16));
            if (sample & 0x00800000) {
                sample |= (int32_t)0xFF000000;
            }
            sample >>= 8;
        } else {
            sample = (int32_t)((uint32_t)in[0] |
                               ((uint32_t)in[1] << 8) |
                               ((uint32_t)in[2] << 16) |
                               ((uint32_t)in[3] << 24));
            sample >>= 16;
        }
        out[2U * i] = (uint8_t)(sample & 0xFF);
        out[2U * i + 1U] = (uint8_t)((sample >> 8) & 0xFF);
    }
    return sample_count * 2U;
}

esp_err_t media_audio_player_play(const char *path, media_file_type_t type,
                                  SemaphoreHandle_t filesystem_mutex)
{
    if (path == NULL || filesystem_mutex == NULL ||
        (!path_is_under_mount(path, BSP_SD_MOUNT_POINT) &&
         !path_is_under_mount(path, STORAGE_USB_MOUNT_POINT)) ||
        strlen(path) >= MEDIA_PATH_MAX_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_audio_simple_dec_type_t decoder_type;
    if (!simple_decoder_type_for(type, &decoder_type)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!claim_player()) {
        return ESP_ERR_INVALID_STATE;
    }

    const char *format_name = media_file_type_name(type);
    esp_err_t result = ESP_FAIL;
    FILE *file = NULL;
    uint8_t *input_buffer = NULL;
    uint8_t *output_buffer = NULL;
    uint32_t output_capacity = AUDIO_OUTPUT_INITIAL_BYTES;
    esp_audio_simple_dec_handle_t decoder = NULL;
    bool audio_dec_registration_attempted = false;
    bool simple_dec_registration_attempted = false;
    bool decoded_audio = false;
    uint8_t decoded_bits = 16;
    media_output_t output = {
        .filesystem_mutex = filesystem_mutex,
    };

    if (!player_lock_acquire(&output)) {
        result = player_stop_requested() ? ESP_OK : ESP_ERR_INVALID_STATE;
        goto cleanup;
    }
    if (!storage_mount_is_ready_for_path(path)) {
        result = ESP_ERR_INVALID_STATE;
        goto cleanup;
    }

    file = fopen(path, "rb");
    if (file == NULL) {
        result = error_from_errno(errno);
        goto cleanup;
    }

    audio_dec_registration_attempted = true;
    if (esp_audio_dec_register_default() != ESP_AUDIO_ERR_OK) {
        ESP_LOGW(TAG, "Could not register audio decoders for %s playback",
                 format_name);
        result = ESP_ERR_NOT_SUPPORTED;
        goto cleanup;
    }
    simple_dec_registration_attempted = true;
    if (esp_audio_simple_dec_register_default() != ESP_AUDIO_ERR_OK) {
        ESP_LOGW(TAG, "Could not register simple decoders for %s",
                 format_name);
        result = ESP_ERR_NOT_SUPPORTED;
        goto cleanup;
    }

    esp_audio_simple_dec_cfg_t decoder_config = {
        .dec_type = decoder_type,
        .dec_cfg = NULL,
        .cfg_size = 0,
        .use_frame_dec = false,
    };
    if (esp_audio_simple_dec_open(&decoder_config, &decoder) !=
        ESP_AUDIO_ERR_OK) {
        ESP_LOGW(TAG, "Could not open %s decoder for %s", format_name, path);
        result = ESP_ERR_NOT_SUPPORTED;
        goto cleanup;
    }

    input_buffer = malloc(AUDIO_INPUT_CHUNK_BYTES);
    output_buffer = malloc(output_capacity);
    if (input_buffer == NULL || output_buffer == NULL) {
        result = ESP_ERR_NO_MEM;
        goto cleanup;
    }

    result = ESP_OK;
    for (;;) {
        if (!player_handle_pause(&output, &result)) {
            break;
        }

        const size_t input_size = fread(input_buffer, 1,
                                        AUDIO_INPUT_CHUNK_BYTES, file);
        if (input_size == 0) {
            if (ferror(file)) {
                result = ESP_FAIL;
            }
            break;
        }

        esp_audio_simple_dec_raw_t raw = {
            .buffer = input_buffer,
            .len = (uint32_t)input_size,
            .eos = feof(file) != 0,
        };
        while (raw.len > 0) {
            if (!player_handle_pause(&output, &result)) {
                break;
            }

            esp_audio_simple_dec_out_t frame = {
                .buffer = output_buffer,
                .len = output_capacity,
            };
            const esp_audio_err_t decode_result =
                esp_audio_simple_dec_process(decoder, &raw, &frame);
            if (decode_result == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
                if (frame.needed_size <= output_capacity ||
                    frame.needed_size > AUDIO_OUTPUT_MAX_BYTES) {
                    result = ESP_ERR_INVALID_SIZE;
                    goto cleanup;
                }
                uint8_t *larger_buffer = realloc(output_buffer,
                                                 frame.needed_size);
                if (larger_buffer == NULL) {
                    result = ESP_ERR_NO_MEM;
                    goto cleanup;
                }
                output_buffer = larger_buffer;
                output_capacity = frame.needed_size;
                continue;
            }
            if (decode_result != ESP_AUDIO_ERR_OK || raw.consumed > raw.len) {
                ESP_LOGW(TAG, "%s decode failed for %s: %d", format_name, path,
                         (int)decode_result);
                result = ESP_ERR_NOT_SUPPORTED;
                goto cleanup;
            }

            if (frame.decoded_size > 0) {
                if (!decoded_audio) {
                    esp_audio_simple_dec_info_t audio_info = {0};
                    const esp_audio_err_t info_result =
                        esp_audio_simple_dec_get_info(decoder, &audio_info);
                    const uint8_t bits = audio_info.bits_per_sample;
                    const bool supported_bits =
                        bits == 16 || bits == 24 || bits == 32;
                    if (info_result != ESP_AUDIO_ERR_OK ||
                        audio_info.sample_rate == 0 ||
                        audio_info.channel == 0 || audio_info.channel > 2 ||
                        !supported_bits) {
                        ESP_LOGW(TAG,
                                 "Unsupported %s PCM format: rate=%lu channels=%u bits=%u",
                                 format_name,
                                 (unsigned long)audio_info.sample_rate,
                                 (unsigned)audio_info.channel,
                                 (unsigned)audio_info.bits_per_sample);
                        result = ESP_ERR_NOT_SUPPORTED;
                        goto cleanup;
                    }

                    decoded_bits = audio_info.bits_per_sample;
                    esp_codec_dev_sample_info_t sample_info = {
                        .sample_rate = audio_info.sample_rate,
                        .channel = audio_info.channel,
                        .bits_per_sample = 16,
                        .channel_mask = 0,
                        .mclk_multiple = 0,
                    };
                    if (player_speaker_open(&output, &sample_info) != ESP_OK) {
                        result = ESP_FAIL;
                        goto cleanup;
                    }
                    decoded_audio = true;
                    ESP_LOGI(TAG,
                             "%s playback started rate=%lu channels=%u source_bits=%u output_bits=16",
                             format_name,
                             (unsigned long)audio_info.sample_rate,
                             (unsigned)audio_info.channel,
                             (unsigned)decoded_bits);
                }

                uint32_t write_size = frame.decoded_size;
                if (decoded_bits > 16) {
                    write_size = player_pcm_to_s16(frame.buffer,
                                                   frame.decoded_size,
                                                   decoded_bits);
                }
                if (player_apply_requested_volume(&output) != ESP_OK ||
                    frame.decoded_size > output_capacity ||
                    esp_codec_dev_write(output.speaker, frame.buffer,
                                        (int)write_size) !=
                        ESP_CODEC_DEV_OK) {
                    result = ESP_FAIL;
                    goto cleanup;
                }
            }

            if (raw.consumed == 0 && frame.decoded_size == 0 && raw.len > 0) {
                ESP_LOGW(TAG, "%s decoder made no progress for %s", format_name,
                         path);
                result = ESP_FAIL;
                goto cleanup;
            }
            raw.buffer += raw.consumed;
            raw.len -= raw.consumed;
        }
    }

    if (result == ESP_OK && !decoded_audio && !player_stop_requested()) {
        result = ESP_ERR_INVALID_SIZE;
    }

cleanup:
    if (player_speaker_close(&output) != ESP_OK && result == ESP_OK) {
        result = ESP_FAIL;
    }
    player_lock_release(&output);
    if (decoder != NULL) {
        esp_audio_simple_dec_close(decoder);
    }
    if (simple_dec_registration_attempted) {
        esp_audio_simple_dec_unregister_default();
    }
    if (audio_dec_registration_attempted) {
        esp_audio_dec_unregister_default();
    }
    free(output_buffer);
    free(input_buffer);
    if (file != NULL && fclose(file) != 0 && result == ESP_OK) {
        result = ESP_FAIL;
    }

    release_player();
    return result;
}
