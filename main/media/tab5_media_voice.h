/*
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TAB5_MEDIA_VOICE_H
#define TAB5_MEDIA_VOICE_H

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TAB5_MEDIA_VOICE_TITLE_MAX 128
/* Keep the MCP listing/response bounded independently of the UI catalog. */
#define TAB5_MEDIA_VOICE_MAX_TRACKS 32U

/**
 * Local music catalog helpers used by the Xiaozhi MCP tools.
 *
 * The application refreshes the catalog while the Xiaozhi page opens, before
 * it connects the chat session. These calls are intended for the app's own
 * tasks; they do not start playback.
 */
size_t tab5_media_voice_music_count(void);
esp_err_t tab5_media_voice_music_label(size_t index, char *out,
                                       size_t out_size);

/**
 * Resolve and queue a local track. Playback starts only after the current
 * Xiaozhi spoken response has finished and the audio path has been released.
 * index is a 1-based track number; query is a case-insensitive substring of
 * the file name. index takes precedence when both are supplied.
 */
esp_err_t tab5_media_voice_schedule_play(int index, const char *query,
                                         char *title, size_t title_size,
                                         size_t *resolved_index);

/** Queue stopping the current Xiaozhi-controlled track after the reply. */
esp_err_t tab5_media_voice_schedule_stop(void);

/** True while a Xiaozhi track is pending, playing, or paused for a turn. */
bool tab5_media_voice_is_active(void);

/**
 * Pause a playing track before Xiaozhi opens the microphone. Returns ESP_OK
 * with *paused false when no track is playing, and only returns after the
 * media player has released the shared audio path while paused.
 */
esp_err_t tab5_media_voice_pause_for_listening(bool *paused);

/**
 * Apply a queued track/stop, or resume the track paused by
 * tab5_media_voice_pause_for_listening(). Called by the Xiaozhi worker after
 * TTS has stopped and its audio path has been released.
 */
void tab5_media_voice_apply_after_turn(void);

/** Discard queued actions and stop any Xiaozhi-controlled track immediately. */
void tab5_media_voice_stop_all(void);

#ifdef __cplusplus
}
#endif

#endif /* TAB5_MEDIA_VOICE_H */
