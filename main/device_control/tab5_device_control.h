#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TAB5_DISPLAY_BRIGHTNESS_MIN 10
#define TAB5_DISPLAY_BRIGHTNESS_MAX 100

/** Set the Tab5 LCD backlight level and retain the current percentage. */
esp_err_t tab5_device_control_set_brightness(int percent);

/** Return the most recently applied LCD backlight percentage. */
int tab5_device_control_get_brightness(void);

#ifdef __cplusplus
}
#endif
