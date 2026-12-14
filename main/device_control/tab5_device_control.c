#include "tab5_device_control.h"

#include "bsp/display.h"
#include "freertos/FreeRTOS.h"

static portMUX_TYPE s_brightness_mux = portMUX_INITIALIZER_UNLOCKED;
static int s_brightness_percent = TAB5_DISPLAY_BRIGHTNESS_MAX;

esp_err_t tab5_device_control_set_brightness(int percent)
{
    if (percent < TAB5_DISPLAY_BRIGHTNESS_MIN ||
        percent > TAB5_DISPLAY_BRIGHTNESS_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    const esp_err_t err = bsp_display_brightness_set(percent);
    if (err != ESP_OK) {
        return err;
    }

    portENTER_CRITICAL(&s_brightness_mux);
    s_brightness_percent = percent;
    portEXIT_CRITICAL(&s_brightness_mux);
    return ESP_OK;
}

int tab5_device_control_get_brightness(void)
{
    int percent;
    portENTER_CRITICAL(&s_brightness_mux);
    percent = s_brightness_percent;
    portEXIT_CRITICAL(&s_brightness_mux);
    return percent;
}
