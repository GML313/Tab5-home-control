#include "tab5_xiaozhi_audio.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "bsp/m5stack_tab5.h"
#include "decoder/impl/esp_opus_dec.h"
#include "encoder/impl/esp_opus_enc.h"
#include "esp_codec_dev.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define AUDIO_RX_QUEUE_LENGTH       8U
#define AUDIO_RX_PACKET_MAX         2048U
/* Board traces measured about 7.5 KiB in CELT decode and 21.6 KiB in encode. */
#define AUDIO_PLAY_TASK_STACK_SIZE  12288U
#define AUDIO_CAPTURE_TASK_STACK_SIZE 32768U
/* Both audio tasks run with PSRAM stacks so the internal DMA heap keeps
 * enough headroom for ESP-Hosted, TLS and AES descriptors. */
#define AUDIO_PLAY_TASK_STACK_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define AUDIO_CAPTURE_TASK_STACK_CAPS (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define AUDIO_CAPTURE_TASK_PRIORITY 7U
#define AUDIO_PLAY_TASK_PRIORITY    6U
#define AUDIO_VOLUME_DEFAULT_PERCENT 50
#define AUDIO_MIC_GAIN_DB           12.0f
#define AUDIO_BUFFER_MAX_DURATION_MS 120U
#define AUDIO_TASK_STOP_TIMEOUT_MS  3000U

static const char *TAG = "TAB5_XIAOZHI_AUDIO";

typedef struct {
    uint32_t timestamp;
    uint16_t size;
    uint8_t payload[AUDIO_RX_PACKET_MAX];
} received_packet_t;

static esp_xiaozhi_chat_handle_t s_chat_handle;
static SemaphoreHandle_t s_hardware_path_mutex;
static SemaphoreHandle_t s_capture_done;
static SemaphoreHandle_t s_playback_done;
static QueueHandle_t s_receive_queue;
static esp_codec_dev_handle_t s_speaker;
static esp_codec_dev_handle_t s_microphone;
static void *s_encoder;
static void *s_decoder;
static int16_t *s_capture_pcm;
static uint8_t *s_encoded_buffer;
static int16_t *s_playback_pcm;
static int s_capture_bytes;
static int s_encoded_capacity;
static size_t s_playback_capacity;
static uint32_t s_sample_rate;
static uint8_t s_channels;
static int s_frame_duration_ms;
static bool s_microphone_open;
static bool s_speaker_open;
static bool s_lock_held;
static TaskHandle_t s_capture_task;
static TaskHandle_t s_playback_task;
static bool s_prepared;
static bool s_session_active;
static bool s_listening;
static int s_volume_percent = AUDIO_VOLUME_DEFAULT_PERCENT;
static portMUX_TYPE s_state_mux = portMUX_INITIALIZER_UNLOCKED;

static bool state_get(bool *value)
{
    bool result;
    portENTER_CRITICAL(&s_state_mux);
    result = *value;
    portEXIT_CRITICAL(&s_state_mux);
    return result;
}

static void state_set(bool *value, bool next)
{
    portENTER_CRITICAL(&s_state_mux);
    *value = next;
    portEXIT_CRITICAL(&s_state_mux);
}

bool tab5_xiaozhi_audio_is_active(void)
{
    return state_get(&s_session_active);
}

bool tab5_xiaozhi_audio_is_listening(void)
{
    return state_get(&s_listening);
}

esp_err_t tab5_xiaozhi_audio_set_volume(int percent)
{
    if (percent < 0 || percent > 100) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&s_state_mux);
    s_volume_percent = percent;
    portEXIT_CRITICAL(&s_state_mux);
    return ESP_OK;
}

int tab5_xiaozhi_audio_get_volume(void)
{
    int percent;
    portENTER_CRITICAL(&s_state_mux);
    percent = s_volume_percent;
    portEXIT_CRITICAL(&s_state_mux);
    return percent;
}

static bool opus_encoder_duration(int duration_ms,
                                  esp_opus_enc_frame_duration_t *duration)
{
    if (duration == NULL) {
        return false;
    }
    switch (duration_ms) {
    case 10: *duration = ESP_OPUS_ENC_FRAME_DURATION_10_MS; return true;
    case 20: *duration = ESP_OPUS_ENC_FRAME_DURATION_20_MS; return true;
    case 40: *duration = ESP_OPUS_ENC_FRAME_DURATION_40_MS; return true;
    case 60: *duration = ESP_OPUS_ENC_FRAME_DURATION_60_MS; return true;
    case 80: *duration = ESP_OPUS_ENC_FRAME_DURATION_80_MS; return true;
    case 100: *duration = ESP_OPUS_ENC_FRAME_DURATION_100_MS; return true;
    case 120: *duration = ESP_OPUS_ENC_FRAME_DURATION_120_MS; return true;
    default: return false;
    }
}

static bool opus_decoder_duration(int duration_ms,
                                  esp_opus_dec_frame_duration_t *duration)
{
    if (duration == NULL) {
        return false;
    }
    switch (duration_ms) {
    case 10: *duration = ESP_OPUS_DEC_FRAME_DURATION_10_MS; return true;
    case 20: *duration = ESP_OPUS_DEC_FRAME_DURATION_20_MS; return true;
    case 40: *duration = ESP_OPUS_DEC_FRAME_DURATION_40_MS; return true;
    case 60: *duration = ESP_OPUS_DEC_FRAME_DURATION_60_MS; return true;
    case 80: *duration = ESP_OPUS_DEC_FRAME_DURATION_80_MS; return true;
    case 100: *duration = ESP_OPUS_DEC_FRAME_DURATION_100_MS; return true;
    case 120: *duration = ESP_OPUS_DEC_FRAME_DURATION_120_MS; return true;
    default: return false;
    }
}

static bool opus_sample_rate_supported(int sample_rate)
{
    return sample_rate == 8000 || sample_rate == 12000 ||
           sample_rate == 16000 || sample_rate == 24000 ||
           sample_rate == 48000;
}

static void close_devices(void)
{
    if (s_microphone_open) {
        const int result = esp_codec_dev_close(s_microphone);
        if (result != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "microphone close returned %d", result);
        }
        s_microphone_open = false;
    }
    if (s_microphone != NULL) {
        esp_codec_dev_delete(s_microphone);
        s_microphone = NULL;
    }
    if (s_speaker_open) {
        const int result = esp_codec_dev_close(s_speaker);
        if (result != ESP_CODEC_DEV_OK) {
            ESP_LOGW(TAG, "speaker close returned %d", result);
        }
        s_speaker_open = false;
    }
    if (s_speaker != NULL) {
        esp_codec_dev_delete(s_speaker);
        s_speaker = NULL;
    }
    (void)bsp_feature_enable(BSP_FEATURE_SPEAKER, false);
}

static void release_hardware_lock(void)
{
    if (s_lock_held && s_hardware_path_mutex != NULL) {
        s_lock_held = false;
        xSemaphoreGive(s_hardware_path_mutex);
        s_hardware_path_mutex = NULL;
    }
}

static void capture_task(void *arg)
{
    (void)arg;
    uint32_t read_errors = 0;
    uint32_t encode_errors = 0;
    uint32_t send_errors = 0;
    uint32_t encoded_frames = 0;
    uint32_t measured_frames = 0;
    uint32_t level_samples = 0;
    uint64_t level_abs_sum = 0;
    uint32_t level_peak = 0;
    bool first_read_logged = false;
    bool first_read_done_logged = false;
    bool first_encode_logged = false;
    bool first_encode_done_logged = false;
    bool first_send_logged = false;

    ESP_LOGI(TAG,
             "CAPTURE_TASK_STARTED core=%d requested_bytes=%d sample_rate=%lu frame_ms=%d stack_hwm=%u",
             xPortGetCoreID(), s_capture_bytes, (unsigned long)s_sample_rate,
             s_frame_duration_ms,
             (unsigned)uxTaskGetStackHighWaterMark(NULL));

    while (tab5_xiaozhi_audio_is_listening()) {
        const int64_t read_started_us = esp_timer_get_time();
        if (!first_read_logged) {
            ESP_LOGI(TAG, "CAPTURE_FIRST_READ_BEGIN");
            first_read_logged = true;
        }
        const int read_result = esp_codec_dev_read(s_microphone,
                                                   s_capture_pcm,
                                                   s_capture_bytes);
        if (!first_read_done_logged) {
            ESP_LOGI(TAG,
                     "CAPTURE_FIRST_READ_DONE code=%d elapsed_ms=%lld stack_hwm=%u",
                     read_result,
                     (long long)((esp_timer_get_time() - read_started_us) / 1000),
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
            first_read_done_logged = true;
        }
        if (read_result != ESP_CODEC_DEV_OK) {
            ++read_errors;
            if (read_errors == 1 || (read_errors % 32U) == 0U) {
                ESP_LOGW(TAG, "microphone read failed code=%d count=%lu",
                         read_result, (unsigned long)read_errors);
            }
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (!tab5_xiaozhi_audio_is_listening()) {
            break;
        }

        const size_t sample_count = (size_t)s_capture_bytes / sizeof(*s_capture_pcm);
        for (size_t i = 0; i < sample_count; ++i) {
            const int32_t sample = s_capture_pcm[i];
            const uint32_t magnitude = (uint32_t)(sample < 0 ? -sample : sample);
            level_abs_sum += magnitude;
            if (magnitude > level_peak) {
                level_peak = magnitude;
            }
        }
        level_samples += (uint32_t)sample_count;
        ++measured_frames;
        if ((measured_frames % 8U) == 0U) {
            ESP_LOGI(TAG, "CAPTURE_LEVEL frames=%lu mean_abs=%llu peak=%lu",
                     (unsigned long)measured_frames,
                     (unsigned long long)(level_samples != 0
                         ? level_abs_sum / level_samples : 0),
                     (unsigned long)level_peak);
            level_abs_sum = 0;
            level_samples = 0;
            level_peak = 0;
        }

        esp_audio_enc_in_frame_t input = {
            .buffer = (uint8_t *)s_capture_pcm,
            .len = (uint32_t)s_capture_bytes,
        };
        esp_audio_enc_out_frame_t output = {
            .buffer = s_encoded_buffer,
            .len = (uint32_t)s_encoded_capacity,
            .encoded_bytes = 0,
            .pts = 0,
        };
        const int64_t encode_started_us = esp_timer_get_time();
        if (!first_encode_logged) {
            ESP_LOGI(TAG, "CAPTURE_FIRST_OPUS_ENCODE_BEGIN");
            first_encode_logged = true;
        }
        const esp_audio_err_t encode_result = esp_opus_enc_process(
            s_encoder, &input, &output);
        if (!first_encode_done_logged) {
            ESP_LOGI(TAG,
                     "CAPTURE_FIRST_OPUS_ENCODE_DONE code=%d bytes=%u elapsed_ms=%lld stack_hwm=%u",
                     (int)encode_result, (unsigned)output.encoded_bytes,
                     (long long)((esp_timer_get_time() - encode_started_us) / 1000),
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
            first_encode_done_logged = true;
        }
        if (encode_result != ESP_AUDIO_ERR_OK || output.encoded_bytes == 0) {
            ++encode_errors;
            if (encode_errors == 1 || (encode_errors % 32U) == 0U) {
                ESP_LOGW(TAG, "Opus encode failed code=%d count=%lu",
                         (int)encode_result,
                         (unsigned long)encode_errors);
            }
            continue;
        }

        esp_xiaozhi_chat_audio_t packet = {
            .sample_rate = (int)s_sample_rate,
            .frame_duration = s_frame_duration_ms,
            .timestamp = (uint32_t)(esp_timer_get_time() / 1000),
            .payload = s_encoded_buffer,
            .payload_size = output.encoded_bytes,
        };
        if (!first_send_logged) {
            ESP_LOGI(TAG, "CAPTURE_FIRST_PACKET_SEND_BEGIN bytes=%u",
                     (unsigned)output.encoded_bytes);
            first_send_logged = true;
        }
        const esp_err_t send_result = esp_xiaozhi_chat_send_audio_packet(
            s_chat_handle, &packet);
        ++encoded_frames;
        if (encoded_frames == 1) {
            ESP_LOGI(TAG,
                     "CAPTURE_FIRST_PACKET_SEND_DONE code=%s stack_hwm=%u",
                     esp_err_to_name(send_result),
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
        } else if ((encoded_frames % 64U) == 0U) {
            ESP_LOGI(TAG, "CAPTURE_PROGRESS frames=%lu read_errors=%lu encode_errors=%lu send_errors=%lu",
                     (unsigned long)encoded_frames,
                     (unsigned long)read_errors,
                     (unsigned long)encode_errors,
                     (unsigned long)send_errors);
        }
        if (send_result != ESP_OK) {
            ++send_errors;
            if (send_errors == 1 || (send_errors % 32U) == 0U) {
                ESP_LOGW(TAG, "audio packet send failed code=%s count=%lu",
                         esp_err_to_name(send_result),
                         (unsigned long)send_errors);
            }
        }
    }

    if (level_samples != 0) {
        ESP_LOGI(TAG, "CAPTURE_LEVEL_PARTIAL frames=%lu mean_abs=%llu peak=%lu",
                 (unsigned long)measured_frames,
                 (unsigned long long)(level_abs_sum / level_samples),
                 (unsigned long)level_peak);
    }

    xSemaphoreGive(s_capture_done);
    for (;;) {
        vTaskSuspend(NULL);
    }
}

static void playback_task(void *arg)
{
    (void)arg;
    received_packet_t packet;
    uint32_t decode_errors = 0;
    uint32_t write_errors = 0;
    uint32_t decoded_frames = 0;
    bool first_decode_logged = false;
    int applied_volume = -1;
    ESP_LOGI(TAG, "PLAYBACK_TASK_STARTED core=%d stack_hwm=%u",
             xPortGetCoreID(),
             (unsigned)uxTaskGetStackHighWaterMark(NULL));

    for (;;) {
        if (xQueueReceive(s_receive_queue, &packet, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (packet.size == 0) {
            break;
        }

        esp_audio_dec_in_raw_t input = {
            .buffer = packet.payload,
            .len = packet.size,
            .consumed = 0,
            .frame_recover = ESP_AUDIO_DEC_RECOVERY_NONE,
        };
        esp_audio_dec_out_frame_t output = {
            .buffer = (uint8_t *)s_playback_pcm,
            .len = (uint32_t)s_playback_capacity,
            .needed_size = 0,
            .decoded_size = 0,
        };
        esp_audio_dec_info_t info = {0};
        const int64_t decode_started_us = esp_timer_get_time();
        if (!first_decode_logged) {
            ESP_LOGI(TAG, "PLAYBACK_FIRST_OPUS_DECODE_BEGIN bytes=%u",
                     (unsigned)packet.size);
        }
        const esp_audio_err_t decode_result = esp_opus_dec_decode(
            s_decoder, &input, &output, &info);
        if (!first_decode_logged) {
            ESP_LOGI(TAG,
                     "PLAYBACK_FIRST_OPUS_DECODE_DONE code=%d bytes=%u elapsed_ms=%lld stack_hwm=%u",
                     (int)decode_result, (unsigned)output.decoded_size,
                     (long long)((esp_timer_get_time() - decode_started_us) / 1000),
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
            first_decode_logged = true;
        }
        if (decode_result != ESP_AUDIO_ERR_OK || output.decoded_size == 0) {
            ++decode_errors;
            if (decode_errors == 1 || (decode_errors % 32U) == 0U) {
                ESP_LOGW(TAG, "Opus decode failed code=%d count=%lu",
                         (int)decode_result,
                         (unsigned long)decode_errors);
            }
            continue;
        }

        const int requested_volume = tab5_xiaozhi_audio_get_volume();
        if (requested_volume != applied_volume) {
            const int volume_result = esp_codec_dev_set_out_vol(
                s_speaker, requested_volume);
            if (volume_result == ESP_CODEC_DEV_OK) {
                applied_volume = requested_volume;
                ESP_LOGI(TAG, "PLAYBACK_VOLUME percent=%d", requested_volume);
            } else if (write_errors == 0) {
                ESP_LOGW(TAG, "speaker volume update returned %d",
                         volume_result);
            }
        }

        ++decoded_frames;
        if (decoded_frames == 1) {
            ESP_LOGI(TAG, "PLAYBACK_FIRST_SPEAKER_WRITE_BEGIN bytes=%u",
                     (unsigned)output.decoded_size);
        }
        const int write_result = esp_codec_dev_write(
            s_speaker, s_playback_pcm, (int)output.decoded_size);
        if (decoded_frames == 1) {
            ESP_LOGI(TAG, "PLAYBACK_FIRST_SPEAKER_WRITE_DONE code=%d stack_hwm=%u",
                     write_result,
                     (unsigned)uxTaskGetStackHighWaterMark(NULL));
        } else if ((decoded_frames % 64U) == 0U) {
            ESP_LOGI(TAG,
                     "PLAYBACK_PROGRESS frames=%lu decode_errors=%lu write_errors=%lu",
                     (unsigned long)decoded_frames,
                     (unsigned long)decode_errors,
                     (unsigned long)write_errors);
        }
        if (write_result != ESP_CODEC_DEV_OK) {
            ++write_errors;
            if (write_errors == 1 || (write_errors % 32U) == 0U) {
                ESP_LOGW(TAG, "speaker write failed code=%d count=%lu",
                         write_result, (unsigned long)write_errors);
            }
        }
    }

    xSemaphoreGive(s_playback_done);
    vTaskDeleteWithCaps(NULL);
}

esp_err_t tab5_xiaozhi_audio_prepare(
    esp_xiaozhi_chat_handle_t chat_handle,
    const esp_xiaozhi_chat_audio_t *audio_params)
{
    if (chat_handle == 0 || audio_params == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (tab5_xiaozhi_audio_is_active() || s_lock_held) {
        return ESP_ERR_INVALID_STATE;
    }
    if (audio_params->format != NULL &&
        strcmp(audio_params->format, "opus") != 0) {
        ESP_LOGE(TAG, "unsupported negotiated audio format");
        return ESP_ERR_NOT_SUPPORTED;
    }

    esp_opus_enc_frame_duration_t encoder_duration;
    esp_opus_dec_frame_duration_t decoder_duration;
    if (!opus_sample_rate_supported(audio_params->sample_rate) ||
        audio_params->channels != 1 ||
        !opus_encoder_duration(audio_params->frame_duration,
                               &encoder_duration) ||
        !opus_decoder_duration(audio_params->frame_duration,
                               &decoder_duration)) {
        ESP_LOGE(TAG, "unsupported negotiated audio parameters rate=%d channels=%d duration=%d",
                 audio_params->sample_rate, audio_params->channels,
                 audio_params->frame_duration);
        return ESP_ERR_NOT_SUPPORTED;
    }

    const esp_err_t previous_session_error = tab5_xiaozhi_audio_release();
    if (previous_session_error != ESP_OK) {
        return previous_session_error;
    }
    if (s_receive_queue == NULL) {
        s_receive_queue = xQueueCreate(AUDIO_RX_QUEUE_LENGTH,
                                       sizeof(received_packet_t));
        if (s_receive_queue == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (s_capture_done == NULL) {
        s_capture_done = xSemaphoreCreateBinary();
        s_playback_done = xSemaphoreCreateBinary();
        if (s_capture_done == NULL || s_playback_done == NULL) {
            tab5_xiaozhi_audio_release();
            return ESP_ERR_NO_MEM;
        }
    }

    esp_opus_enc_config_t encoder_config = ESP_OPUS_ENC_CONFIG_DEFAULT();
    encoder_config.sample_rate = audio_params->sample_rate;
    encoder_config.channel = audio_params->channels;
    encoder_config.bits_per_sample = 16;
    encoder_config.bitrate = ESP_OPUS_BITRATE_AUTO;
    encoder_config.frame_duration = encoder_duration;
    encoder_config.application_mode = ESP_OPUS_ENC_APPLICATION_VOIP;
    encoder_config.complexity = 5;
    encoder_config.enable_fec = false;
    encoder_config.enable_dtx = false;
    encoder_config.enable_vbr = true;

    esp_audio_err_t audio_result = esp_opus_enc_open(
        &encoder_config, sizeof(encoder_config), &s_encoder);
    if (audio_result != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "Opus encoder open failed code=%d", (int)audio_result);
        tab5_xiaozhi_audio_release();
        return ESP_FAIL;
    }

    audio_result = esp_opus_enc_get_frame_size(
        s_encoder, &s_capture_bytes, &s_encoded_capacity);
    if (audio_result != ESP_AUDIO_ERR_OK || s_capture_bytes <= 0 ||
        s_encoded_capacity <= 0) {
        ESP_LOGE(TAG, "Opus frame size query failed code=%d", (int)audio_result);
        tab5_xiaozhi_audio_release();
        return ESP_FAIL;
    }

    esp_opus_dec_cfg_t decoder_config = ESP_OPUS_DEC_CONFIG_DEFAULT();
    decoder_config.sample_rate = (uint32_t)audio_params->sample_rate;
    decoder_config.channel = (uint8_t)audio_params->channels;
    decoder_config.frame_duration = decoder_duration;
    decoder_config.self_delimited = false;
    audio_result = esp_opus_dec_open(&decoder_config, sizeof(decoder_config),
                                     &s_decoder);
    if (audio_result != ESP_AUDIO_ERR_OK) {
        ESP_LOGE(TAG, "Opus decoder open failed code=%d", (int)audio_result);
        tab5_xiaozhi_audio_release();
        return ESP_FAIL;
    }

    s_capture_pcm = malloc((size_t)s_capture_bytes);
    s_encoded_buffer = malloc((size_t)s_encoded_capacity);
    s_playback_capacity = (size_t)audio_params->sample_rate *
                          (size_t)audio_params->channels * sizeof(int16_t) *
                          AUDIO_BUFFER_MAX_DURATION_MS / 1000U;
    s_playback_pcm = malloc(s_playback_capacity);
    if (s_capture_pcm == NULL || s_encoded_buffer == NULL ||
        s_playback_pcm == NULL) {
        tab5_xiaozhi_audio_release();
        return ESP_ERR_NO_MEM;
    }

    s_chat_handle = chat_handle;
    s_sample_rate = (uint32_t)audio_params->sample_rate;
    s_channels = (uint8_t)audio_params->channels;
    s_frame_duration_ms = audio_params->frame_duration;
    s_prepared = true;
    ESP_LOGI(TAG, "OPUS_READY rate=%lu channels=%u duration_ms=%d",
             (unsigned long)s_sample_rate, (unsigned)s_channels,
             s_frame_duration_ms);
    return ESP_OK;
}

void tab5_xiaozhi_audio_receive_packet(
    const esp_xiaozhi_chat_audio_t *packet, void *context)
{
    static uint32_t received_packets;
    (void)context;
    if (packet == NULL || packet->payload == NULL ||
        packet->payload_size == 0 || !tab5_xiaozhi_audio_is_active() ||
        s_receive_queue == NULL) {
        return;
    }
    if (packet->payload_size > AUDIO_RX_PACKET_MAX) {
        ESP_LOGW(TAG, "incoming packet dropped; size=%u",
                 (unsigned)packet->payload_size);
        return;
    }

    received_packet_t queued = {
        .timestamp = packet->timestamp,
        .size = (uint16_t)packet->payload_size,
    };
    memcpy(queued.payload, packet->payload, packet->payload_size);
    ++received_packets;
    if (received_packets == 1 || (received_packets % 16U) == 0U) {
        ESP_LOGI(TAG, "INCOMING_OPUS_PACKET count=%lu bytes=%u queued=%u",
                 (unsigned long)received_packets,
                 (unsigned)packet->payload_size,
                 (unsigned)uxQueueMessagesWaiting(s_receive_queue));
    }
    if (xQueueSend(s_receive_queue, &queued, 0) != pdTRUE) {
        static uint32_t dropped_packets;
        ++dropped_packets;
        if (dropped_packets == 1 || (dropped_packets % 16U) == 0U) {
            ESP_LOGW(TAG, "incoming packet queue full; dropped=%lu",
                     (unsigned long)dropped_packets);
        }
    }
}

static esp_err_t stop_capture_task(void)
{
    state_set(&s_listening, false);
    if (s_capture_task == NULL) {
        return ESP_OK;
    }
    if (s_capture_done == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (xSemaphoreTake(s_capture_done, 0) == pdTRUE) {
        vTaskDeleteWithCaps(s_capture_task);
        s_capture_task = NULL;
        return ESP_OK;
    }
    if (xSemaphoreTake(s_capture_done,
                       pdMS_TO_TICKS(AUDIO_TASK_STOP_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "capture task stop timed out; audio resources retained");
        return ESP_ERR_TIMEOUT;
    }
    vTaskDeleteWithCaps(s_capture_task);
    s_capture_task = NULL;
    return ESP_OK;
}

static esp_err_t stop_playback_task(bool drain_playback)
{
    if (s_playback_task == NULL) {
        return ESP_OK;
    }
    if (s_playback_done == NULL || s_receive_queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    if (xSemaphoreTake(s_playback_done, 0) == pdTRUE) {
        s_playback_task = NULL;
        return ESP_OK;
    }

    if (!drain_playback) {
        xQueueReset(s_receive_queue);
    }
    received_packet_t stop = {0};
    const TickType_t enqueue_wait = drain_playback
                                        ? pdMS_TO_TICKS(AUDIO_TASK_STOP_TIMEOUT_MS)
                                        : 0;
    if (xQueueSend(s_receive_queue, &stop, enqueue_wait) != pdTRUE) {
        ESP_LOGE(TAG, "could not signal playback task; audio resources retained");
        return ESP_ERR_TIMEOUT;
    }
    if (xSemaphoreTake(s_playback_done,
                       pdMS_TO_TICKS(AUDIO_TASK_STOP_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "playback task stop timed out; audio resources retained");
        return ESP_ERR_TIMEOUT;
    }
    s_playback_task = NULL;
    return ESP_OK;
}

esp_err_t tab5_xiaozhi_audio_start_listening(
    SemaphoreHandle_t hardware_path_mutex)
{
    if (!s_prepared || s_chat_handle == 0 || hardware_path_mutex == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (tab5_xiaozhi_audio_is_active() || s_lock_held) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(hardware_path_mutex, pdMS_TO_TICKS(300)) != pdTRUE) {
        ESP_LOGW(TAG, "audio hardware path is busy");
        return ESP_ERR_TIMEOUT;
    }
    s_hardware_path_mutex = hardware_path_mutex;
    s_lock_held = true;

    s_speaker = bsp_audio_codec_speaker_init();
    if (s_speaker == NULL) {
        ESP_LOGE(TAG, "BSP speaker codec initialization failed");
        close_devices();
        release_hardware_lock();
        return ESP_FAIL;
    }
    s_microphone = bsp_audio_codec_microphone_init();
    if (s_microphone == NULL) {
        ESP_LOGE(TAG, "BSP microphone codec initialization failed");
        close_devices();
        release_hardware_lock();
        return ESP_FAIL;
    }

    esp_codec_dev_sample_info_t sample_info = {
        .sample_rate = (int)s_sample_rate,
        .channel = (int)s_channels,
        .bits_per_sample = 16,
        .channel_mask = 0,
        .mclk_multiple = 0,
    };
    int codec_result = esp_codec_dev_open(s_microphone, &sample_info);
    if (codec_result != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "microphone open failed code=%d", codec_result);
        close_devices();
        release_hardware_lock();
        return ESP_FAIL;
    }
    s_microphone_open = true;

    codec_result = esp_codec_dev_open(s_speaker, &sample_info);
    if (codec_result != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "speaker open failed code=%d", codec_result);
        close_devices();
        release_hardware_lock();
        return ESP_FAIL;
    }
    s_speaker_open = true;
    codec_result = esp_codec_dev_set_in_gain(s_microphone, AUDIO_MIC_GAIN_DB);
    if (codec_result != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "microphone gain setup returned %d", codec_result);
    }
    codec_result = esp_codec_dev_set_out_vol(s_speaker,
                                             tab5_xiaozhi_audio_get_volume());
    if (codec_result != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "speaker volume setup returned %d", codec_result);
    }

    xQueueReset(s_receive_queue);
    (void)xSemaphoreTake(s_capture_done, 0);
    (void)xSemaphoreTake(s_playback_done, 0);
    state_set(&s_session_active, true);
    state_set(&s_listening, true);

    const uint32_t internal_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t psram_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    ESP_LOGI(TAG,
             "AUDIO_TASK_STACK_HEAP internal_free=%u internal_largest=%u psram_free=%u psram_largest=%u",
             (unsigned)heap_caps_get_free_size(internal_caps),
             (unsigned)heap_caps_get_largest_free_block(internal_caps),
             (unsigned)heap_caps_get_free_size(psram_caps),
             (unsigned)heap_caps_get_largest_free_block(psram_caps));

    if (xTaskCreateWithCaps(playback_task, "tab5_xz_play",
                            AUDIO_PLAY_TASK_STACK_SIZE, NULL,
                            AUDIO_PLAY_TASK_PRIORITY, &s_playback_task,
                            AUDIO_PLAY_TASK_STACK_CAPS) != pdPASS) {
        state_set(&s_session_active, false);
        state_set(&s_listening, false);
        close_devices();
        release_hardware_lock();
        s_playback_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreateWithCaps(capture_task, "tab5_xz_capture",
                            AUDIO_CAPTURE_TASK_STACK_SIZE, NULL,
                            AUDIO_CAPTURE_TASK_PRIORITY, &s_capture_task,
                            AUDIO_CAPTURE_TASK_STACK_CAPS) != pdPASS) {
        ESP_LOGE(TAG,
                 "CAPTURE_TASK_CREATE_FAILED stack_bytes=%u stack_caps=SPIRAM|8BIT internal_largest=%u psram_largest=%u",
                 AUDIO_CAPTURE_TASK_STACK_SIZE,
                 (unsigned)heap_caps_get_largest_free_block(internal_caps),
                 (unsigned)heap_caps_get_largest_free_block(psram_caps));
        state_set(&s_session_active, false);
        state_set(&s_listening, false);
        s_capture_task = NULL;
        const esp_err_t playback_stop_error = stop_playback_task(false);
        if (playback_stop_error != ESP_OK) {
            return playback_stop_error;
        }
        close_devices();
        release_hardware_lock();
        return ESP_ERR_NO_MEM;
    }

    StackType_t *capture_stack_start = xTaskGetStackStart(s_capture_task);
    ESP_LOGI(TAG, "CAPTURE_STACK_ALLOCATED start=%p external=%d",
             (void *)capture_stack_start,
             esp_ptr_external_ram(capture_stack_start));
    StackType_t *playback_stack_start = xTaskGetStackStart(s_playback_task);
    ESP_LOGI(TAG, "PLAYBACK_STACK_ALLOCATED start=%p external=%d",
             (void *)playback_stack_start,
             esp_ptr_external_ram(playback_stack_start));

    ESP_LOGI(TAG, "AUDIO_SESSION_STARTED rate=%lu duration_ms=%d volume=%d",
             (unsigned long)s_sample_rate, s_frame_duration_ms,
             tab5_xiaozhi_audio_get_volume());
    ESP_LOGI(TAG,
             "AUDIO_TASKS_CREATED capture_priority=%u capture_stack_bytes=%u playback_priority=%u playback_stack_bytes=%u",
             AUDIO_CAPTURE_TASK_PRIORITY, AUDIO_CAPTURE_TASK_STACK_SIZE,
             AUDIO_PLAY_TASK_PRIORITY, AUDIO_PLAY_TASK_STACK_SIZE);
    return ESP_OK;
}

esp_err_t tab5_xiaozhi_audio_stop_capture(void)
{
    if (!tab5_xiaozhi_audio_is_active()) {
        return ESP_OK;
    }
    const esp_err_t err = stop_capture_task();
    if (err != ESP_OK) {
        return err;
    }
    ESP_LOGI(TAG, "AUDIO_CAPTURE_STOPPED");
    return ESP_OK;
}

static esp_err_t stop_session(bool drain_playback)
{
    if (!s_lock_held && !tab5_xiaozhi_audio_is_active() &&
        s_capture_task == NULL && s_playback_task == NULL) {
        return ESP_OK;
    }

    state_set(&s_session_active, false);
    esp_err_t err = stop_capture_task();
    if (err != ESP_OK) {
        return err;
    }
    err = stop_playback_task(drain_playback);
    if (err != ESP_OK) {
        return err;
    }

    close_devices();
    release_hardware_lock();
    ESP_LOGI(TAG, "AUDIO_SESSION_STOPPED drain=%d", drain_playback);
    return ESP_OK;
}

esp_err_t tab5_xiaozhi_audio_finish_speaking(void)
{
    return stop_session(true);
}

esp_err_t tab5_xiaozhi_audio_abort_session(void)
{
    return stop_session(false);
}

esp_err_t tab5_xiaozhi_audio_release(void)
{
    const esp_err_t stop_error = tab5_xiaozhi_audio_abort_session();
    if (stop_error != ESP_OK) {
        return stop_error;
    }
    if (s_lock_held || s_capture_task != NULL || s_playback_task != NULL) {
        ESP_LOGE(TAG, "audio tasks still own resources; release deferred");
        return ESP_ERR_INVALID_STATE;
    }
    if (s_encoder != NULL) {
        esp_opus_enc_close(s_encoder);
        s_encoder = NULL;
    }
    if (s_decoder != NULL) {
        (void)esp_opus_dec_close(s_decoder);
        s_decoder = NULL;
    }
    free(s_capture_pcm);
    s_capture_pcm = NULL;
    free(s_encoded_buffer);
    s_encoded_buffer = NULL;
    free(s_playback_pcm);
    s_playback_pcm = NULL;
    s_capture_bytes = 0;
    s_encoded_capacity = 0;
    s_playback_capacity = 0;
    s_chat_handle = 0;
    s_sample_rate = 0;
    s_channels = 0;
    s_frame_duration_ms = 0;
    if (s_receive_queue != NULL) {
        vQueueDelete(s_receive_queue);
        s_receive_queue = NULL;
    }
    if (s_capture_done != NULL) {
        vSemaphoreDelete(s_capture_done);
        s_capture_done = NULL;
    }
    if (s_playback_done != NULL) {
        vSemaphoreDelete(s_playback_done);
        s_playback_done = NULL;
    }
    s_prepared = false;
    return ESP_OK;
}
