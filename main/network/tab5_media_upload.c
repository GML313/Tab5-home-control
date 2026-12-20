/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "network/tab5_media_upload.h"

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bsp/m5stack_tab5.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_vfs_fat.h"
#include "freertos/task.h"
#include "media/media_service.h"
#include "storage/sdcard_probe.h"

#define UPLOAD_TOKEN_HEX_CHARS 12U
#define UPLOAD_URL_MAX         96U
#define UPLOAD_NAME_MAX_BYTES  160U
#define UPLOAD_ENCODED_MAX     512U
#define UPLOAD_PATH_MAX        512U
#define UPLOAD_MAX_FILE_BYTES  (128U * 1024U * 1024U)
#define UPLOAD_BUFFER_BYTES    (16U * 1024U)
#define UPLOAD_FREE_MARGIN     (512U * 1024U)
#define UPLOAD_MUTEX_TIMEOUT_MS 3000U
#define UPLOAD_MAX_RECV_TIMEOUTS 3U
#define UPLOAD_SERVER_STACK    (8U * 1024U)

static const char *TAG = "tab5_upload";

extern const char upload_html_start[] asm("_binary_tab5_media_upload_html_start");

typedef enum {
    UPLOAD_KIND_MUSIC = 0,
    UPLOAD_KIND_PICTURES,
} upload_kind_t;

static httpd_handle_t s_server;
static SemaphoreHandle_t s_filesystem_mutex;
static SemaphoreHandle_t s_upload_lock;
static char s_token[UPLOAD_TOKEN_HEX_CHARS + 1U];
static char s_url[UPLOAD_URL_MAX];
static bool s_started;

static esp_err_t send_error_json(httpd_req_t *req, const char *status,
                                 const char *message)
{
    char body[192];
    const int length = snprintf(body, sizeof(body),
                                "{\"ok\":false,\"error\":\"%s\"}",
                                message != NULL ? message : "upload failed");
    if (length < 0 || (size_t)length >= sizeof(body)) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "response error");
    }
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, length);
}

static esp_err_t send_ok_json(httpd_req_t *req)
{
    httpd_resp_set_status(req, HTTPD_200);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t upload_page_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, upload_html_start, HTTPD_RESP_USE_STRLEN);
}

static int hex_value(char ch)
{
    if (ch >= '0' && ch <= '9') {
        return ch - '0';
    }
    if (ch >= 'a' && ch <= 'f') {
        return ch - 'a' + 10;
    }
    if (ch >= 'A' && ch <= 'F') {
        return ch - 'A' + 10;
    }
    return -1;
}

static bool decode_percent(const char *encoded, char *decoded,
                           size_t decoded_size, size_t *decoded_length)
{
    if (encoded == NULL || decoded == NULL || decoded_size == 0) {
        return false;
    }
    size_t output = 0;
    for (const char *cursor = encoded; *cursor != '\0'; ++cursor) {
        unsigned char byte;
        if (*cursor == '%') {
            if (cursor[1] == '\0' || cursor[2] == '\0') {
                return false;
            }
            const int high = hex_value(cursor[1]);
            const int low = hex_value(cursor[2]);
            if (high < 0 || low < 0) {
                return false;
            }
            byte = (unsigned char)((high << 4) | low);
            cursor += 2;
        } else {
            byte = (unsigned char)*cursor;
        }
        if (output + 1U >= decoded_size) {
            return false;
        }
        decoded[output++] = (char)byte;
    }
    decoded[output] = '\0';
    if (decoded_length != NULL) {
        *decoded_length = output;
    }
    return true;
}

static bool upload_name_is_safe(const char *name, size_t length)
{
    if (length == 0 || length > UPLOAD_NAME_MAX_BYTES || name[0] == '.' ||
        name[length - 1U] == ' ' || name[length - 1U] == '.') {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        const unsigned char ch = (unsigned char)name[i];
        if (ch < 0x20U || ch == 0x7FU || ch == '/' || ch == '\\' ||
            ch == ':' || ch == '*' || ch == '?' || ch == '"' ||
            ch == '<' || ch == '>' || ch == '|') {
            return false;
        }
    }
    return true;
}

static bool upload_extension_allowed(const char *name, upload_kind_t kind)
{
    const char *dot = strrchr(name, '.');
    if (dot == NULL || dot == name) {
        return false;
    }
    const char *extension = dot + 1;
    if (kind == UPLOAD_KIND_PICTURES) {
        return strcasecmp(extension, "jpg") == 0 ||
               strcasecmp(extension, "jpeg") == 0;
    }
    return strcasecmp(extension, "wav") == 0 ||
           strcasecmp(extension, "ogg") == 0 ||
           strcasecmp(extension, "opus") == 0 ||
           strcasecmp(extension, "mp3") == 0 ||
           strcasecmp(extension, "flac") == 0 ||
           strcasecmp(extension, "m4a") == 0 ||
           strcasecmp(extension, "aac") == 0;
}

static bool path_exists(const char *path)
{
    struct stat status;
    return path != NULL && stat(path, &status) == 0;
}

static bool build_unique_destination(const char *directory, const char *name,
                                     char *destination, size_t destination_size)
{
    if (snprintf(destination, destination_size, "%s/%s", directory, name) < 0 ||
        strlen(destination) >= UPLOAD_PATH_MAX) {
        return false;
    }
    if (!path_exists(destination)) {
        return true;
    }

    const char *dot = strrchr(name, '.');
    if (dot == NULL) {
        return false;
    }
    const size_t stem_length = (size_t)(dot - name);
    const char *extension = dot;
    for (unsigned suffix = 1; suffix < 1000U; ++suffix) {
        const int length = snprintf(destination, destination_size,
                                    "%s/%.*s (%u)%s", directory,
                                    (int)stem_length, name, suffix, extension);
        if (length < 0 || (size_t)length >= destination_size) {
            return false;
        }
        if (!path_exists(destination)) {
            return true;
        }
    }
    return false;
}

static esp_err_t upload_post(httpd_req_t *req)
{
    esp_err_t result = ESP_FAIL;
    const char *response_status = HTTPD_500;
    const char *response_message = "upload failed";
    bool upload_lock_held = false;
    bool filesystem_lock_held = false;
    bool temp_exists = false;
    FILE *file = NULL;
    uint8_t *buffer = NULL;
    char query[128];
    char kind_text[16];
    char token[UPLOAD_TOKEN_HEX_CHARS + 1U];
    char encoded_name[UPLOAD_ENCODED_MAX];
    char name[UPLOAD_NAME_MAX_BYTES + 1U];
    char directory[64];
    char temp_path[UPLOAD_PATH_MAX];
    char destination[UPLOAD_PATH_MAX];
    size_t name_length = 0;
    upload_kind_t kind;
    const size_t content_length = req != NULL ? req->content_len : 0U;
    temp_path[0] = '\0';

    if (req == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        response_status = HTTPD_400;
        response_message = "missing query";
        goto done;
    }
    if (httpd_query_key_value(query, "t", token, sizeof(token)) != ESP_OK ||
        strcmp(token, s_token) != 0) {
        response_status = "403 Forbidden";
        response_message = "invalid token";
        goto done;
    }
    if (httpd_query_key_value(query, "kind", kind_text, sizeof(kind_text)) !=
        ESP_OK) {
        response_status = HTTPD_400;
        response_message = "missing kind";
        goto done;
    }
    if (strcmp(kind_text, "music") == 0) {
        kind = UPLOAD_KIND_MUSIC;
    } else if (strcmp(kind_text, "pictures") == 0) {
        kind = UPLOAD_KIND_PICTURES;
    } else {
        response_status = HTTPD_400;
        response_message = "invalid kind";
        goto done;
    }

    const size_t header_length =
        httpd_req_get_hdr_value_len(req, "X-File-Name");
    if (header_length == 0 || header_length >= sizeof(encoded_name) ||
        httpd_req_get_hdr_value_str(req, "X-File-Name", encoded_name,
                                    sizeof(encoded_name)) != ESP_OK) {
        response_status = HTTPD_400;
        response_message = "missing file name";
        goto done;
    }
    if (!decode_percent(encoded_name, name, sizeof(name), &name_length) ||
        !upload_name_is_safe(name, name_length) ||
        !upload_extension_allowed(name, kind)) {
        response_status = HTTPD_400;
        response_message = "invalid file name or type";
        goto done;
    }
    if (content_length == 0 || content_length > UPLOAD_MAX_FILE_BYTES) {
        response_status = content_length == 0 ? HTTPD_400
                                              : "413 Payload Too Large";
        response_message = content_length == 0 ? "empty file"
                                               : "file too large";
        goto done;
    }

    if (s_upload_lock == NULL ||
        xSemaphoreTake(s_upload_lock, 0) != pdTRUE) {
        response_status = "429 Too Many Requests";
        response_message = "upload busy";
        goto done;
    }
    upload_lock_held = true;

    if (s_filesystem_mutex == NULL) {
        response_status = "503 Service Unavailable";
        response_message = "storage unavailable";
        goto done;
    }

    /* Serialize with the local players; a paused Xiaozhi track must finish
     * unwinding before the shared filesystem mutex is taken. */
    if (media_player_is_active()) {
        (void)media_wav_player_request_stop();
        for (int i = 0; i < 300 && media_player_is_active(); ++i) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        if (media_player_is_active()) {
            response_status = "503 Service Unavailable";
            response_message = "media is stopping";
            goto done;
        }
    }

    if (xSemaphoreTake(s_filesystem_mutex,
                       pdMS_TO_TICKS(UPLOAD_MUTEX_TIMEOUT_MS)) != pdTRUE) {
        response_status = "503 Service Unavailable";
        response_message = "storage busy";
        goto done;
    }
    filesystem_lock_held = true;

    if (storage_sdcard_probe_mount() != ESP_OK) {
        response_status = "503 Service Unavailable";
        response_message = "sd card unavailable";
        goto done;
    }
    const char *mount_path = storage_sdcard_mount_path();
    if (mount_path == NULL ||
        snprintf(directory, sizeof(directory), "%s/%s", mount_path,
                 kind == UPLOAD_KIND_MUSIC ? "Music" : "Pictures") < 0 ||
        strlen(directory) >= sizeof(directory) ||
        strlen(directory) >= UPLOAD_PATH_MAX) {
        response_status = HTTPD_500;
        response_message = "invalid destination";
        goto done;
    }
    if (mkdir(directory, 0755) != 0 && errno != EEXIST) {
        response_status = HTTPD_500;
        response_message = "could not create directory";
        goto done;
    }

    uint64_t total_bytes = 0;
    uint64_t free_bytes = 0;
    if (esp_vfs_fat_info(mount_path, &total_bytes, &free_bytes) == ESP_OK &&
        free_bytes < (uint64_t)content_length + UPLOAD_FREE_MARGIN) {
        response_status = "413 Payload Too Large";
        response_message = "not enough free space";
        goto done;
    }

    if (!build_unique_destination(directory, name, destination,
                                  sizeof(destination))) {
        response_status = "409 Conflict";
        response_message = "too many files with that name";
        goto done;
    }
    const int temp_length = snprintf(temp_path, sizeof(temp_path),
                                    "%s/.upload.part", directory);
    if (temp_length < 0 || (size_t)temp_length >= sizeof(temp_path)) {
        response_status = HTTPD_500;
        response_message = "temporary path too long";
        goto done;
    }
    file = fopen(temp_path, "wb");
    if (file == NULL) {
        response_status = HTTPD_500;
        response_message = "could not create file";
        goto done;
    }
    temp_exists = true;

    buffer = heap_caps_malloc(UPLOAD_BUFFER_BYTES,
                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buffer == NULL) {
        response_status = HTTPD_500;
        response_message = "out of memory";
        goto done;
    }

    size_t received = 0;
    unsigned timeouts = 0;
    while (received < content_length) {
        const size_t remaining = content_length - received;
        const size_t request_size =
            remaining < UPLOAD_BUFFER_BYTES ? remaining : UPLOAD_BUFFER_BYTES;
        const int got = httpd_req_recv(req, (char *)buffer, request_size);
        if (got == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts >= UPLOAD_MAX_RECV_TIMEOUTS) {
                response_status = HTTPD_408;
                response_message = "receive timeout";
                goto done;
            }
            continue;
        }
        if (got <= 0) {
            response_status = HTTPD_400;
            response_message = "incomplete upload";
            goto done;
        }
        timeouts = 0;
        if (fwrite(buffer, 1, (size_t)got, file) != (size_t)got) {
            response_status = HTTPD_500;
            response_message = "write failed";
            goto done;
        }
        received += (size_t)got;
    }

    if (received != content_length || fflush(file) != 0) {
        response_status = HTTPD_500;
        response_message = "flush failed";
        goto done;
    }
    if (fclose(file) != 0) {
        file = NULL;
        response_status = HTTPD_500;
        response_message = "close failed";
        goto done;
    }
    file = NULL;

    if (rename(temp_path, destination) != 0) {
        response_status = HTTPD_500;
        response_message = "rename failed";
        goto done;
    }
    temp_exists = false;
    result = ESP_OK;
    ESP_LOGI(TAG, "UPLOAD_SAVED kind=%s bytes=%u name=%s",
             kind == UPLOAD_KIND_MUSIC ? "music" : "pictures",
             (unsigned)content_length, name);

done:
    if (file != NULL) {
        (void)fclose(file);
        file = NULL;
    }
    if (temp_exists && temp_path[0] != '\0') {
        (void)unlink(temp_path);
    }
    if (buffer != NULL) {
        heap_caps_free(buffer);
    }
    if (filesystem_lock_held) {
        xSemaphoreGive(s_filesystem_mutex);
    }
    if (upload_lock_held) {
        xSemaphoreGive(s_upload_lock);
    }

    if (result == ESP_OK) {
        return send_ok_json(req);
    }
    return send_error_json(req, response_status, response_message);
}

esp_err_t tab5_media_upload_service_start(
    const char *ipv4, SemaphoreHandle_t filesystem_mutex)
{
    if (ipv4 == NULL || ipv4[0] == '\0' || strlen(ipv4) > 15 ||
        filesystem_mutex == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!s_started) {
        s_filesystem_mutex = filesystem_mutex;
        s_upload_lock = xSemaphoreCreateMutex();
        if (s_upload_lock == NULL) {
            s_filesystem_mutex = NULL;
            return ESP_ERR_NO_MEM;
        }

        (void)snprintf(s_token, sizeof(s_token), "%08x%04x",
                       (unsigned)esp_random(), (unsigned)esp_random());

        httpd_config_t config = HTTPD_DEFAULT_CONFIG();
        config.server_port = 80;
        config.stack_size = UPLOAD_SERVER_STACK;
        config.lru_purge_enable = true;
        config.recv_wait_timeout = 10;
        config.send_wait_timeout = 10;

        esp_err_t err = httpd_start(&s_server, &config);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Unable to start HTTP upload server: %s",
                     esp_err_to_name(err));
            s_server = NULL;
            vSemaphoreDelete(s_upload_lock);
            s_upload_lock = NULL;
            s_filesystem_mutex = NULL;
            return err;
        }

        static const httpd_uri_t page_uri = {
            .uri = "/",
            .method = HTTP_GET,
            .handler = upload_page_get,
            .user_ctx = NULL,
        };
        static const httpd_uri_t upload_uri = {
            .uri = "/api/upload",
            .method = HTTP_POST,
            .handler = upload_post,
            .user_ctx = NULL,
        };
        err = httpd_register_uri_handler(s_server, &page_uri);
        if (err == ESP_OK) {
            err = httpd_register_uri_handler(s_server, &upload_uri);
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Unable to register upload routes: %s",
                     esp_err_to_name(err));
            (void)httpd_stop(s_server);
            s_server = NULL;
            vSemaphoreDelete(s_upload_lock);
            s_upload_lock = NULL;
            s_filesystem_mutex = NULL;
            return err;
        }
        s_started = true;
        ESP_LOGI(TAG, "UPLOAD_SERVICE_READY port=80 token=enabled");
    }

    const int url_length =
        snprintf(s_url, sizeof(s_url), "http://%s/?t=%s", ipv4, s_token);
    if (url_length < 0 || (size_t)url_length >= sizeof(s_url)) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

const char *tab5_media_upload_service_url(void)
{
    return s_started ? s_url : NULL;
}
