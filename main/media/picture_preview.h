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

/** Decode a JPEG into a full-image RGB565 thumbnail that fits the given box. */
esp_err_t tab5_picture_preview_decode(const char *absolute_path,
                                     uint16_t max_width,
                                     uint16_t max_height,
                                     tab5_picture_preview_t *preview);

/** Release the thumbnail buffer and reset its descriptor. */
void tab5_picture_preview_release(tab5_picture_preview_t *preview);

#endif /* TAB5_PICTURE_PREVIEW_H */
