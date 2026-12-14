#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Run the one-shot Tab5 microphone and speaker hardware diagnostic.
 *
 * Initializes the BSP ES7210 microphone and ES8388 speaker paths, captures
 * one short PCM block, then plays one short 440 Hz tone. The probe closes the
 * codec streams and disables the speaker amplifier when it finishes.
 *
 * @return ESP_OK when both capture and playback complete successfully.
 */
esp_err_t tab5_audio_probe_run_once(void);

#ifdef __cplusplus
}
#endif
