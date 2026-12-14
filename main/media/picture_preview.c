#include "picture_preview.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "libs/tjpgd/tjpgd.h"

#include <stdio.h>
#include <string.h>

#define PICTURE_PREVIEW_PATH_MAX 512
#define TJPGD_WORK_BUFFER_SIZE 4096

static const char *TAG = "TAB5_PICTURE";

typedef struct {
    tab5_picture_preview_t *preview;
    uint16_t source_width;
    uint16_t source_height;
    uint32_t written_pixels;
    lv_fs_file_t file;
} picture_decode_context_t;

static size_t jpeg_input(JDEC *decoder, uint8_t *buffer, size_t size)
{
    picture_decode_context_t *context = decoder->device;
    if (context == NULL) {
        return 0;
    }

    if (buffer != NULL) {
        uint32_t bytes_read = 0;
        if (lv_fs_read(&context->file, buffer, (uint32_t)size,
                       &bytes_read) != LV_FS_RES_OK) {
            return 0;
        }
        return bytes_read;
    }

    uint32_t position = 0;
    if (lv_fs_tell(&context->file, &position) != LV_FS_RES_OK ||
        lv_fs_seek(&context->file, position + (uint32_t)size,
                   LV_FS_SEEK_SET) != LV_FS_RES_OK) {
        return 0;
    }
    return size;
}

static int jpeg_output(JDEC *decoder, void *bitmap, JRECT *rect)
{
    picture_decode_context_t *context = decoder->device;
    if (context == NULL || context->preview == NULL ||
        context->preview->pixels == NULL || rect == NULL) {
        return 0;
    }

    const uint32_t tile_width = (uint32_t)rect->right - rect->left + 1U;
    const uint32_t preview_width = context->preview->width;
    const uint32_t preview_height = context->preview->height;
    const uint32_t source_width = context->source_width;
    const uint32_t source_height = context->source_height;
    const uint32_t first_x = (uint32_t)(((uint64_t)rect->left * preview_width +
                                         source_width - 1U) / source_width);
    const uint32_t end_x = (uint32_t)(((uint64_t)(rect->right + 1U) *
                                       preview_width + source_width - 1U) /
                                      source_width);
    const uint32_t first_y = (uint32_t)(((uint64_t)rect->top * preview_height +
                                         source_height - 1U) / source_height);
    const uint32_t end_y = (uint32_t)(((uint64_t)(rect->bottom + 1U) *
                                       preview_height + source_height - 1U) /
                                      source_height);
    const uint32_t clipped_end_x = end_x < preview_width ? end_x : preview_width;
    const uint32_t clipped_end_y = end_y < preview_height ? end_y : preview_height;
    const uint8_t *source_pixels = bitmap;

    for (uint32_t y = first_y; y < clipped_end_y; ++y) {
        const uint32_t source_y = (uint32_t)((uint64_t)y * source_height /
                                             preview_height);
        const uint32_t local_y = source_y - rect->top;
        for (uint32_t x = first_x; x < clipped_end_x; ++x) {
            const uint32_t source_x = (uint32_t)((uint64_t)x * source_width /
                                                 preview_width);
            const uint32_t local_x = source_x - rect->left;
            const size_t source_offset =
                ((size_t)local_y * tile_width + local_x) * 3U;
            const uint8_t blue = source_pixels[source_offset];
            const uint8_t green = source_pixels[source_offset + 1U];
            const uint8_t red = source_pixels[source_offset + 2U];
            const uint16_t rgb565 = (uint16_t)(((uint16_t)(red & 0xF8U) << 8) |
                                               ((uint16_t)(green & 0xFCU) << 3) |
                                               ((uint16_t)blue >> 3));
            const size_t destination_offset = (size_t)y *
                                              context->preview->stride +
                                              (size_t)x * sizeof(rgb565);
            memcpy(&context->preview->pixels[destination_offset], &rgb565,
                   sizeof(rgb565));
            context->written_pixels++;
        }
    }

    return 1;
}

static void calculate_preview_size(uint16_t source_width,
                                   uint16_t source_height,
                                   uint16_t max_width,
                                   uint16_t max_height,
                                   uint16_t *preview_width,
                                   uint16_t *preview_height)
{
    if (source_width <= max_width && source_height <= max_height) {
        *preview_width = source_width;
        *preview_height = source_height;
        return;
    }

    if ((uint64_t)source_width * max_height >
        (uint64_t)source_height * max_width) {
        *preview_width = max_width;
        *preview_height = (uint16_t)(((uint64_t)source_height * max_width) /
                                     source_width);
    } else {
        *preview_height = max_height;
        *preview_width = (uint16_t)(((uint64_t)source_width * max_height) /
                                    source_height);
    }

    if (*preview_width == 0) {
        *preview_width = 1;
    }
    if (*preview_height == 0) {
        *preview_height = 1;
    }
}

esp_err_t tab5_picture_preview_decode(const char *absolute_path,
                                     uint16_t max_width,
                                     uint16_t max_height,
                                     tab5_picture_preview_t *preview)
{
    if (absolute_path == NULL || preview == NULL || max_width == 0 ||
        max_height == 0 || absolute_path[0] != '/') {
        return ESP_ERR_INVALID_ARG;
    }

    memset(preview, 0, sizeof(*preview));

    char lvgl_path[PICTURE_PREVIEW_PATH_MAX];
    const int path_length = snprintf(lvgl_path, sizeof(lvgl_path), "S:%s",
                                     absolute_path);
    if (path_length < 0 || (size_t)path_length >= sizeof(lvgl_path)) {
        return ESP_ERR_INVALID_SIZE;
    }

    picture_decode_context_t context = {0};
    lv_fs_res_t fs_result = lv_fs_open(&context.file, lvgl_path,
                                       LV_FS_MODE_RD);
    if (fs_result != LV_FS_RES_OK) {
        ESP_LOGW(TAG, "JPEG_OPEN_FAILED path=%s fs_result=%d",
                 absolute_path, (int)fs_result);
        return ESP_ERR_NOT_FOUND;
    }

    uint8_t *work_buffer = lv_malloc(TJPGD_WORK_BUFFER_SIZE);
    if (work_buffer == NULL) {
        lv_fs_close(&context.file);
        return ESP_ERR_NO_MEM;
    }

    JDEC decoder;
    JRESULT jpeg_result = jd_prepare(&decoder, jpeg_input, work_buffer,
                                    TJPGD_WORK_BUFFER_SIZE, &context);
    if (jpeg_result != JDR_OK || decoder.width == 0 || decoder.height == 0) {
        ESP_LOGW(TAG, "JPEG_PREPARE_FAILED path=%s result=%d",
                 absolute_path, (int)jpeg_result);
        lv_free(work_buffer);
        lv_fs_close(&context.file);
        return jpeg_result == JDR_MEM1 ? ESP_ERR_NO_MEM
                                       : ESP_ERR_INVALID_RESPONSE;
    }

    context.source_width = decoder.width;
    context.source_height = decoder.height;
    calculate_preview_size(decoder.width, decoder.height, max_width,
                           max_height, &preview->width, &preview->height);
    preview->stride = (uint32_t)preview->width * sizeof(uint16_t);
    preview->data_size = preview->stride * preview->height;
    preview->pixels = heap_caps_calloc(1, preview->data_size,
                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (preview->pixels == NULL) {
        lv_free(work_buffer);
        lv_fs_close(&context.file);
        memset(preview, 0, sizeof(*preview));
        return ESP_ERR_NO_MEM;
    }
    context.preview = preview;

    jpeg_result = jd_decomp(&decoder, jpeg_output, 0);
    lv_free(work_buffer);
    lv_fs_close(&context.file);

    const uint32_t expected_pixels =
        (uint32_t)preview->width * (uint32_t)preview->height;
    if (jpeg_result != JDR_OK || context.written_pixels != expected_pixels) {
        ESP_LOGW(TAG,
                 "JPEG_DECODE_FAILED path=%s result=%d written=%lu expected=%lu",
                 absolute_path, (int)jpeg_result,
                 (unsigned long)context.written_pixels,
                 (unsigned long)expected_pixels);
        tab5_picture_preview_release(preview);
        return ESP_ERR_INVALID_RESPONSE;
    }

    ESP_LOGI(TAG, "JPEG_PREVIEW_DECODED path=%s source=%ux%u preview=%ux%u",
             absolute_path, (unsigned)context.source_width,
             (unsigned)context.source_height, (unsigned)preview->width,
             (unsigned)preview->height);
    return ESP_OK;
}

void tab5_picture_preview_release(tab5_picture_preview_t *preview)
{
    if (preview == NULL) {
        return;
    }
    heap_caps_free(preview->pixels);
    memset(preview, 0, sizeof(*preview));
}
