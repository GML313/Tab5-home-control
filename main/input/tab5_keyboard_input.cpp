#include "tab5_keyboard_input.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "m5_tab5_keyboard.h"

namespace {

constexpr char kTag[] = "TAB5_KEYBOARD";
constexpr int kI2cPort = I2C_NUM_0;
constexpr int kSdaPin = GPIO_NUM_0;
constexpr int kSclPin = GPIO_NUM_1;
constexpr int kInterruptPin = GPIO_NUM_50;

m5::M5Tab5Keyboard s_keyboard;
tab5_keyboard_input_callback_t s_input_callback = nullptr;
void *s_input_user_data = nullptr;
bool s_started = false;
uint8_t s_pressed_key = 0;
uint8_t s_pressed_modifier = 0;
uint32_t s_suppressed_repeats = 0;

void on_key_event(m5_tab5_key_event_t event, void *user_data)
{
    (void)user_data;
    if (event.type != M5_TAB5_KB_MODE_HID || s_input_callback == nullptr) {
        return;
    }

    if (event.hid_key_code == 0) {
        /* The controller emits an empty HID report when the key is released. */
        if (s_pressed_key != 0) {
            ESP_LOGI(kTag, "HID_KEY_EVENT state=release");
        }
        s_pressed_key = 0;
        s_pressed_modifier = 0;
        return;
    }
    if (event.hid_key_code == 0xFF) {
        return;
    }

    if (event.hid_key_code == s_pressed_key &&
        event.hid_modifier == s_pressed_modifier) {
        /* Treat a repeated report for a held key as one physical action. */
        ++s_suppressed_repeats;
        if (s_suppressed_repeats == 1 ||
            (s_suppressed_repeats % 16U) == 0U) {
            ESP_LOGI(kTag, "HID_REPEAT_SUPPRESSED total=%lu",
                     (unsigned long)s_suppressed_repeats);
        }
        return;
    } else {
        s_pressed_key = event.hid_key_code;
        s_pressed_modifier = event.hid_modifier;
        ESP_LOGI(kTag, "HID_KEY_EVENT state=press");
    }

    // HID events are single key usages; never log the usage because it can
    // reveal a Wi-Fi passphrase character.
    s_input_callback(event.hid_key_code, event.hid_modifier,
                     s_input_user_data);
}

}  // namespace

extern "C" esp_err_t tab5_keyboard_input_start(
    tab5_keyboard_input_callback_t callback, void *user_data)
{
    if (callback == nullptr) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_started) {
        return ESP_ERR_INVALID_STATE;
    }

    // The official driver logs key events at INFO, including key usages that
    // reveal typed input. Keep its event logs suppressed to protect credentials.
    m5::M5Tab5Keyboard::setLogLevel(M5_TAB5_KB_LOG_LEVEL_WARN);
    s_input_callback = callback;
    s_input_user_data = user_data;

    const m5_tab5_kb_err_t begin_result = s_keyboard.begin(
        static_cast<i2c_port_t>(kI2cPort), M5_TAB5_KB_DEFAULT_ADDR,
        kSdaPin, kSclPin, M5_TAB5_KB_I2C_FREQ_100K, kInterruptPin,
        M5_TAB5_KB_INT_MODE_HARDWARE);
    if (begin_result != M5_TAB5_KB_OK) {
        ESP_LOGW(kTag,
                 "Keyboard I2C initialization failed (code=%d); touchscreen keyboard remains available",
                 static_cast<int>(begin_result));
        s_input_callback = nullptr;
        s_input_user_data = nullptr;
        return ESP_FAIL;
    }

    const m5_tab5_kb_err_t mode_result = s_keyboard.enableHIDMode(
        on_key_event, nullptr);
    if (mode_result != M5_TAB5_KB_OK) {
        ESP_LOGW(kTag,
                 "Could not enable keyboard HID mode (code=%d); touchscreen keyboard remains available",
                 static_cast<int>(mode_result));
        s_keyboard.end();
        s_input_callback = nullptr;
        s_input_user_data = nullptr;
        return ESP_FAIL;
    }

    s_started = true;
    ESP_LOGI(kTag,
             "Official Tab5 keyboard ready on Ext.Port1 (I2C %d, SDA=%d, SCL=%d, IRQ=%d)",
             kI2cPort, kSdaPin, kSclPin, kInterruptPin);
    return ESP_OK;
}
