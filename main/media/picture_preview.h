#ifndef TAB5_PICTURE_PREVIEW_H
#define TAB5_PICTURE_PREVIEW_H

#include <stdint.h>

#include "esp_err.h"

typedef struct {
    uint8_t *pixels;
    uint16_t width;
    uint16_t height;
    uint32_t stride;
    uint32_t data_size;
} tab5_picture_preview_t;

/**
 * Decode a baseline JPEG into a full-image RGB565 thumbnail that fits the given
 * box. The input is read with standard VFS stdio and the pixel buffer is
 * allocated from PSRAM, so this call is safe from a non-LVGL task (the caller
 * must still serialize access to the preview output buffer).
 */
esp_err_t tab5_picture_preview_decode(const char *absolute_path,
                                     uint16_t max_width,
                                     uint16_t max_height,
                                     tab5_picture_preview_t *preview);

/** Release the thumbnail buffer and reset its descriptor. */
void tab5_picture_preview_release(tab5_picture_preview_t *preview);

#endif /* TAB5_PICTURE_PREVIEW_H */
