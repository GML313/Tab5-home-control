#pragma once

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TAB5_XIAOZHI_STATE_IDLE = 0,
    TAB5_XIAOZHI_STATE_WAITING_WIFI,
    TAB5_XIAOZHI_STATE_BOOTSTRAPPING,
    TAB5_XIAOZHI_STATE_ACTIVATING,
    TAB5_XIAOZHI_STATE_ACTIVATION_PENDING,
    TAB5_XIAOZHI_STATE_CONNECTING,
    TAB5_XIAOZHI_STATE_CONNECTED,
    TAB5_XIAOZHI_STATE_AUDIO_CHANNEL_OPENING,
    TAB5_XIAOZHI_STATE_AUDIO_READY,
    TAB5_XIAOZHI_STATE_LISTENING,
    TAB5_XIAOZHI_STATE_WAITING_FOR_REPLY,
    TAB5_XIAOZHI_STATE_SPEAKING,
    TAB5_XIAOZHI_STATE_DISCONNECTED,
    TAB5_XIAOZHI_STATE_FAILED,
} tab5_xiaozhi_state_t;

/** Callbacks run on the Xiaozhi worker task and must return promptly. */
typedef void (*tab5_xiaozhi_state_callback_t)(tab5_xiaozhi_state_t state,
                                               const char *detail,
                                               void *user_data);
typedef void (*tab5_xiaozhi_brightness_callback_t)(int percent,
                                                    void *user_data);
typedef void (*tab5_xiaozhi_volume_callback_t)(int percent, void *user_data);

/** Start the asynchronous Xiaozhi/MCP worker. Repeated calls are idempotent. */
esp_err_t tab5_xiaozhi_service_start(
    tab5_xiaozhi_state_callback_t state_callback,
    tab5_xiaozhi_brightness_callback_t brightness_callback,
    tab5_xiaozhi_volume_callback_t volume_callback,
    void *user_data,
    SemaphoreHandle_t hardware_path_mutex);

/** Queue bootstrap and transport startup; enables auto conversation mode. */
esp_err_t tab5_xiaozhi_service_connect(void);

/** Disable auto conversation, stop chat/audio work, and release the audio lock. */
esp_err_t tab5_xiaozhi_service_disconnect(void);

/** Queue an automatic speech-detection session. Requires an open audio channel. */
esp_err_t tab5_xiaozhi_service_start_listening(void);

/** Stop capture and tell Xiaozhi to process the utterance. */
esp_err_t tab5_xiaozhi_service_stop_listening(void);

tab5_xiaozhi_state_t tab5_xiaozhi_service_get_state(void);

#ifdef __cplusplus
}
#endif
