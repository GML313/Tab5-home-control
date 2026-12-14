#include "tab5_audio_probe.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "bsp/m5stack_tab5.h"
#include "esp_codec_dev.h"
#include "esp_log.h"

#define AUDIO_SAMPLE_RATE_HZ       48000U
#define AUDIO_CHANNELS             1U
#define AUDIO_BITS_PER_SAMPLE      16U
#define AUDIO_BLOCK_FRAMES         4800U  /* 100 ms at 48 kHz */
#define AUDIO_BLOCK_SAMPLES        (AUDIO_BLOCK_FRAMES * AUDIO_CHANNELS)
#define PROBE_TONE_HZ              440U
#define PROBE_TONE_AMPLITUDE       8192
#define PROBE_OUTPUT_VOLUME        25
#define PROBE_INPUT_GAIN_DB        12.0f

static const char *TAG = "TAB5_AUDIO_PROBE";

/* Match the Tab5 BSP's default 48 kHz mono I2S slot configuration. */
static int16_t s_audio_block[AUDIO_BLOCK_SAMPLES];
static bool s_probe_attempted;
static esp_codec_dev_handle_t s_speaker;
static esp_codec_dev_handle_t s_microphone;

static void make_probe_tone(void)
{
    uint32_t phase = 0;
    const uint32_t half_period = AUDIO_SAMPLE_RATE_HZ / 2U;

    for (uint32_t frame = 0; frame < AUDIO_BLOCK_FRAMES; ++frame) {
        const int32_t ramp = (int32_t)((4 * PROBE_TONE_AMPLITUDE * phase) /
                                       AUDIO_SAMPLE_RATE_HZ);
        const int32_t sample = phase < half_period
                                   ? -PROBE_TONE_AMPLITUDE + ramp
                                   : 3 * PROBE_TONE_AMPLITUDE - ramp;
        s_audio_block[frame] = (int16_t)sample;

        phase += PROBE_TONE_HZ;
        if (phase >= AUDIO_SAMPLE_RATE_HZ) {
            phase -= AUDIO_SAMPLE_RATE_HZ;
        }
    }
}

static void log_capture_summary(void)
{
    int16_t minimum = INT16_MAX;
    int16_t maximum = INT16_MIN;
    uint64_t absolute_sum = 0;

    for (size_t i = 0; i < AUDIO_BLOCK_SAMPLES; ++i) {
        const int32_t sample = s_audio_block[i];
        const int32_t absolute = sample < 0 ? -sample : sample;

        if (s_audio_block[i] < minimum) {
            minimum = s_audio_block[i];
        }
        if (s_audio_block[i] > maximum) {
            maximum = s_audio_block[i];
        }
        absolute_sum += (uint32_t)absolute;
    }

    const uint32_t mean_absolute = (uint32_t)(absolute_sum / AUDIO_BLOCK_SAMPLES);
    ESP_LOGI(TAG, "capture: %u frames, %u Hz, mono/16-bit, min=%d max=%d mean_abs=%" PRIu32,
             (unsigned)AUDIO_BLOCK_FRAMES, (unsigned)AUDIO_SAMPLE_RATE_HZ,
             (int)minimum, (int)maximum, mean_absolute);
    if (maximum == 0 && minimum == 0) {
        ESP_LOGW(TAG, "capture block is silent; verify microphone input and board acoustics");
    }
}

static esp_err_t close_streams(bool microphone_open, bool speaker_open)
{
    esp_err_t result = ESP_OK;

    if (microphone_open) {
        const int ret = esp_codec_dev_close(s_microphone);
        if (ret != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "microphone close returned %d", ret);
            result = ESP_FAIL;
        }
    }
    if (s_microphone != NULL) {
        esp_codec_dev_delete(s_microphone);
        s_microphone = NULL;
    }
    if (speaker_open) {
        const int ret = esp_codec_dev_close(s_speaker);
        if (ret != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "speaker close returned %d", ret);
            result = ESP_FAIL;
        }
    }
    if (s_speaker != NULL) {
        esp_codec_dev_delete(s_speaker);
        s_speaker = NULL;
    }

    const esp_err_t amp_ret = bsp_feature_enable(BSP_FEATURE_SPEAKER, false);
    if (amp_ret != ESP_OK) {
        ESP_LOGW(TAG, "speaker amplifier disable failed: %s", esp_err_to_name(amp_ret));
        result = amp_ret;
    }
    return result;
}

esp_err_t tab5_audio_probe_run_once(void)
{
    if (s_probe_attempted) {
        ESP_LOGW(TAG, "probe is one-shot and has already been attempted");
        return ESP_ERR_INVALID_STATE;
    }
    s_probe_attempted = true;

    ESP_LOGI(TAG, "starting Tab5 ES7210 capture and ES8388 playback probe");
    s_speaker = bsp_audio_codec_speaker_init();
    if (s_speaker == NULL) {
        ESP_LOGE(TAG, "BSP speaker codec initialization failed");
        (void)close_streams(false, false);
        return ESP_FAIL;
    }

    s_microphone = bsp_audio_codec_microphone_init();
    if (s_microphone == NULL) {
        ESP_LOGE(TAG, "BSP microphone codec initialization failed");
        (void)close_streams(false, false);
        return ESP_FAIL;
    }

    esp_codec_dev_sample_info_t sample_info = {
        .sample_rate = AUDIO_SAMPLE_RATE_HZ,
        .channel = AUDIO_CHANNELS,
        .bits_per_sample = AUDIO_BITS_PER_SAMPLE,
        .channel_mask = 0,
        .mclk_multiple = 0,
    };
    bool microphone_open = false;
    bool speaker_open = false;
    esp_err_t result = ESP_OK;

    int codec_ret = esp_codec_dev_open(s_microphone, &sample_info);
    if (codec_ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "microphone open failed: %d", codec_ret);
        result = ESP_FAIL;
        goto cleanup;
    }
    microphone_open = true;
    ESP_LOGI(TAG, "ES7210 microphone stream opened");

    codec_ret = esp_codec_dev_open(s_speaker, &sample_info);
    if (codec_ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "speaker open failed: %d", codec_ret);
        result = ESP_FAIL;
        goto cleanup;
    }
    speaker_open = true;
    ESP_LOGI(TAG, "ES8388 speaker stream opened");

    codec_ret = esp_codec_dev_set_in_gain(s_microphone, PROBE_INPUT_GAIN_DB);
    if (codec_ret != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "microphone gain setup returned %d", codec_ret);
        result = ESP_FAIL;
    }
    codec_ret = esp_codec_dev_set_out_vol(s_speaker, PROBE_OUTPUT_VOLUME);
    if (codec_ret != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "speaker volume setup returned %d", codec_ret);
        result = ESP_FAIL;
    }

    memset(s_audio_block, 0, sizeof(s_audio_block));
    codec_ret = esp_codec_dev_read(s_microphone, s_audio_block, sizeof(s_audio_block));
    if (codec_ret == ESP_CODEC_DEV_OK) {
        log_capture_summary();
    } else {
        ESP_LOGE(TAG, "100 ms microphone capture failed: %d", codec_ret);
        result = ESP_FAIL;
    }

    make_probe_tone();
    codec_ret = esp_codec_dev_write(s_speaker, s_audio_block, sizeof(s_audio_block));
    if (codec_ret == ESP_CODEC_DEV_OK) {
        ESP_LOGI(TAG, "played one 100 ms, 440 Hz tone at volume %d", PROBE_OUTPUT_VOLUME);
    } else {
        ESP_LOGE(TAG, "tone playback failed: %d", codec_ret);
        result = ESP_FAIL;
    }

cleanup:
    if (close_streams(microphone_open, speaker_open) != ESP_OK) {
        result = ESP_FAIL;
    }
    if (result == ESP_OK) {
        ESP_LOGI(TAG, "audio probe completed successfully");
    } else {
        ESP_LOGE(TAG, "audio probe completed with errors");
    }
    return result;
}
