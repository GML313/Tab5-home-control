#pragma once

#include "esp_err.h"
#include "esp_xiaozhi_chat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Prepare direct Opus codecs from the server-negotiated audio parameters. */
esp_err_t tab5_xiaozhi_audio_prepare(
    esp_xiaozhi_chat_handle_t chat_handle,
    const esp_xiaozhi_chat_audio_t *audio_params);

/** Callback for borrowed Xiaozhi audio packets; copies packets into a queue. */
void tab5_xiaozhi_audio_receive_packet(
    const esp_xiaozhi_chat_audio_t *packet, void *context);

/** Open Tab5 mic/speaker paths and begin sending captured Opus frames. */
esp_err_t tab5_xiaozhi_audio_start_listening(
    SemaphoreHandle_t hardware_path_mutex);

/** Stop capture while keeping speaker playback active for the server reply. */
esp_err_t tab5_xiaozhi_audio_stop_capture(void);

/** Drain received playback, close devices, and release the shared hardware lock. */
esp_err_t tab5_xiaozhi_audio_finish_speaking(void);

/** Drop queued playback, close devices, and release the shared hardware lock. */
esp_err_t tab5_xiaozhi_audio_abort_session(void);

/** Release prepared codecs and packet queue after the chat channel closes. */
esp_err_t tab5_xiaozhi_audio_release(void);

/**
 * Set the assistant speaker volume percentage in [0, 100]. The playback task
 * applies a new level at the next queued packet and new sessions start at it.
 */
esp_err_t tab5_xiaozhi_audio_set_volume(int percent);

/** Return the assistant speaker volume percentage currently requested. */
int tab5_xiaozhi_audio_get_volume(void);

bool tab5_xiaozhi_audio_is_active(void);
bool tab5_xiaozhi_audio_is_listening(void);

#ifdef __cplusplus
}
#endif
