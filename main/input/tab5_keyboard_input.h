#pragma once

#include "esp_err.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*tab5_keyboard_input_callback_t)(uint8_t key_code,
                                                uint8_t modifier,
                                                void *user_data);

/** Initialize the official M5Stack Tab5 Keyboard on Ext.Port1. */
esp_err_t tab5_keyboard_input_start(tab5_keyboard_input_callback_t callback,
                                    void *user_data);

#ifdef __cplusplus
}
#endif
