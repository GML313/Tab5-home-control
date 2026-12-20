#include "tab5_xiaozhi_service.h"

#include "audio/tab5_xiaozhi_audio.h"
#include "device_control/tab5_device_control.h"
#include "media/media_service.h"
#include "media/tab5_media_voice.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mcp_engine.h"
#include "esp_mcp_property.h"
#include "esp_mcp_tool.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "cJSON.h"
#include "esp_xiaozhi_chat.h"
#include "esp_xiaozhi_info.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "network/tab5_network_probe.h"
#include "robot/tab5_tonybot_service.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>

static const char *TAG = "TAB5_XIAOZHI";

#define XIAOZHI_COMMAND_QUEUE_LENGTH 8
#define XIAOZHI_WORKER_STACK_SIZE 12288

typedef enum {
    COMMAND_CONNECT = 0,
    COMMAND_DISCONNECT,
    COMMAND_TRANSPORT_CONNECTED,
    COMMAND_TRANSPORT_DISCONNECTED,
    COMMAND_AUDIO_CHANNEL_OPENED,
    COMMAND_AUDIO_CHANNEL_CLOSED,
    COMMAND_TTS_STARTED,
    COMMAND_TTS_STOPPED,
    COMMAND_START_LISTENING,
    COMMAND_STOP_LISTENING,
    COMMAND_SERVER_GOODBYE,
    COMMAND_CHAT_ERROR,
} command_type_t;

typedef struct {
    command_type_t type;
    esp_err_t error;
    char detail[40];
} xiaozhi_command_t;

static QueueHandle_t s_command_queue;
static bool s_service_started;
static bool s_event_handler_registered;
static bool s_chat_started;
static bool s_audio_channel_ready;
static bool s_reopen_audio_after_goodbye;
static esp_xiaozhi_chat_handle_t s_chat_handle;
static SemaphoreHandle_t s_hardware_path_mutex;
static esp_mcp_t *s_mcp_engine;
static tab5_xiaozhi_state_callback_t s_state_callback;
static tab5_xiaozhi_brightness_callback_t s_brightness_callback;
static tab5_xiaozhi_volume_callback_t s_volume_callback;
static void *s_callback_user_data;
static portMUX_TYPE s_state_mux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_auto_conversation_mux = portMUX_INITIALIZER_UNLOCKED;
static tab5_xiaozhi_state_t s_state = TAB5_XIAOZHI_STATE_IDLE;
static bool s_auto_conversation_requested;

static void process_start_listening(void);

static void auto_conversation_set(bool enabled)
{
    portENTER_CRITICAL(&s_auto_conversation_mux);
    s_auto_conversation_requested = enabled;
    portEXIT_CRITICAL(&s_auto_conversation_mux);
}

static bool auto_conversation_get(void)
{
    bool enabled;
    portENTER_CRITICAL(&s_auto_conversation_mux);
    enabled = s_auto_conversation_requested;
    portEXIT_CRITICAL(&s_auto_conversation_mux);
    return enabled;
}

static const char *network_state_name(tab5_network_state_t state)
{
    switch (state) {
    case TAB5_NETWORK_STATE_STOPPED: return "stopped";
    case TAB5_NETWORK_STATE_STARTING: return "starting";
    case TAB5_NETWORK_STATE_READY: return "ready";
    case TAB5_NETWORK_STATE_SCANNING: return "scanning";
    case TAB5_NETWORK_STATE_CONNECTING: return "connecting";
    case TAB5_NETWORK_STATE_CONNECTED: return "connected";
    case TAB5_NETWORK_STATE_DISCONNECTING: return "disconnecting";
    case TAB5_NETWORK_STATE_DISCONNECTED: return "disconnected";
    case TAB5_NETWORK_STATE_FAILED: return "failed";
    default: return "unknown";
    }
}

static void publish_state(tab5_xiaozhi_state_t state, const char *detail)
{
    portENTER_CRITICAL(&s_state_mux);
    s_state = state;
    portEXIT_CRITICAL(&s_state_mux);

    ESP_LOGI(TAG, "SERVICE_STATE state=%d detail_len=%u", (int)state,
             detail != NULL ? (unsigned)strlen(detail) : 0U);
    if (s_state_callback != NULL) {
        s_state_callback(state, detail != NULL ? detail : "",
                         s_callback_user_data);
    }
}

static esp_err_t enqueue_command(const xiaozhi_command_t *command)
{
    if (command == NULL || s_command_queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return xQueueSend(s_command_queue, command, 0) == pdTRUE
               ? ESP_OK
               : ESP_ERR_TIMEOUT;
}

static void queue_chat_event(command_type_t type, esp_err_t error,
                             const char *detail)
{
    xiaozhi_command_t command = {
        .type = type,
        .error = error,
    };
    if (detail != NULL) {
        (void)snprintf(command.detail, sizeof(command.detail), "%s", detail);
    }
    if (enqueue_command(&command) != ESP_OK) {
        ESP_LOGW(TAG, "CHAT_EVENT_QUEUE_FULL type=%d", (int)type);
    }
}

static void on_transport_event(void *user_data, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    (void)user_data;
    (void)event_data;
    if (event_base != ESP_XIAOZHI_CHAT_EVENTS) {
        return;
    }

    if (event_id == ESP_XIAOZHI_CHAT_EVENT_CONNECTED) {
        queue_chat_event(COMMAND_TRANSPORT_CONNECTED, ESP_OK, NULL);
    } else if (event_id == ESP_XIAOZHI_CHAT_EVENT_DISCONNECTED) {
        queue_chat_event(COMMAND_TRANSPORT_DISCONNECTED, ESP_OK, NULL);
    } else if (event_id == ESP_XIAOZHI_CHAT_EVENT_AUDIO_CHANNEL_OPENED) {
        queue_chat_event(COMMAND_AUDIO_CHANNEL_OPENED, ESP_OK, NULL);
    } else if (event_id == ESP_XIAOZHI_CHAT_EVENT_AUDIO_CHANNEL_CLOSED) {
        queue_chat_event(COMMAND_AUDIO_CHANNEL_CLOSED, ESP_OK, NULL);
    } else if (event_id == ESP_XIAOZHI_CHAT_EVENT_SERVER_GOODBYE) {
        queue_chat_event(COMMAND_SERVER_GOODBYE, ESP_OK, NULL);
    }
}

static void on_chat_message(esp_xiaozhi_chat_event_t event, void *event_data,
                            void *context)
{
    (void)context;
    if (event == ESP_XIAOZHI_CHAT_EVENT_CHAT_ERROR && event_data != NULL) {
        const esp_xiaozhi_chat_error_info_t *error = event_data;
        /* A transport close cancels the pending hello wait. Preserve the
         * transport error as the cause instead of surfacing this derivative.
         */
        if (error->code == ESP_ERR_INVALID_STATE && error->source != NULL &&
            strcmp(error->source, "hello") == 0) {
            ESP_LOGI(TAG, "CHAT_HELLO_CANCELLED_BY_TRANSPORT");
            return;
        }
        ESP_LOGW(TAG,
                 "CHAT_ERROR_HEAP source=%s internal_dma_free=%u largest=%u",
                 error->source != NULL ? error->source : "unknown",
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL |
                                                    MALLOC_CAP_DMA |
                                                    MALLOC_CAP_8BIT),
                 (unsigned)heap_caps_get_largest_free_block(
                     MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT));
        if (error->source != NULL &&
            strcmp(error->source, "udp_probe_timeout") == 0 &&
            s_chat_handle != 0) {
            esp_xiaozhi_udp_health_info_t health = {0};
            const esp_err_t health_error =
                esp_xiaozhi_chat_get_udp_health(s_chat_handle, &health);
            if (health_error == ESP_OK) {
                const int64_t now_us = esp_timer_get_time();
                const long long last_pong_age_ms =
                    health.last_pong_time_us > 0 &&
                            now_us >= health.last_pong_time_us
                        ? (long long)((now_us - health.last_pong_time_us) /
                                      1000)
                        : -1LL;
                ESP_LOGW(TAG,
                         "CHAT_UDP_HEALTH state=%d probe_sequence=%u attempts=%u last_pong_age_ms=%lld wifi_state=%d",
                         (int)health.state, (unsigned)health.probe_sequence,
                         health.attempts, last_pong_age_ms,
                         (int)tab5_network_service_get_state());
            } else {
                ESP_LOGW(TAG, "CHAT_UDP_HEALTH snapshot=%s",
                         esp_err_to_name(health_error));
            }
        }
        queue_chat_event(COMMAND_CHAT_ERROR, error->code, error->source);
    } else if (event == ESP_XIAOZHI_CHAT_EVENT_CHAT_TTS_STATE &&
               event_data != NULL) {
        const esp_xiaozhi_chat_tts_state_t *state = event_data;
        if (state->state == ESP_XIAOZHI_CHAT_TTS_STATE_START) {
            ESP_LOGI(TAG, "CHAT_TTS_STATE start");
            queue_chat_event(COMMAND_TTS_STARTED, ESP_OK, NULL);
        } else if (state->state == ESP_XIAOZHI_CHAT_TTS_STATE_STOP) {
            ESP_LOGI(TAG, "CHAT_TTS_STATE stop");
            queue_chat_event(COMMAND_TTS_STOPPED, ESP_OK, NULL);
        } else {
            ESP_LOGI(TAG, "CHAT_TTS_STATE sentence_start");
        }
    } else if (event == ESP_XIAOZHI_CHAT_EVENT_CHAT_JSON &&
               event_data != NULL) {
        const esp_xiaozhi_chat_json_t *message = event_data;
        ESP_LOGI(TAG, "CHAT_RX_JSON type=%s bytes=%u",
                 message->type != NULL ? message->type : "unknown",
                 (unsigned)message->length);
    }
    /* Chat text is intentionally not written to logs or persisted. */
}

static esp_err_t status_tool_callback(const esp_mcp_property_list_t *properties,
                                      esp_mcp_tool_result_t *result)
{
    (void)properties;
    if (result == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const tab5_network_state_t network = tab5_network_service_get_state();
    const int brightness = tab5_device_control_get_brightness();
    const int volume = media_player_get_volume();
    ESP_LOGI(TAG,
             "MCP_TOOL_INVOKED name=tab5_get_device_status wifi_state=%s brightness_percent=%d volume_percent=%d",
             network_state_name(network), brightness, volume);
    char structured[160];
    char text[160];
    (void)snprintf(structured, sizeof(structured),
                   "{\"wifi_state\":\"%s\",\"display_brightness_percent\":%d,\"audio_volume_percent\":%d}",
                   network_state_name(network), brightness, volume);
    (void)snprintf(text, sizeof(text),
                   "Wi-Fi state: %s; display brightness: %d%%; speaker volume: %d%%",
                   network_state_name(network), brightness, volume);

    esp_err_t err = esp_mcp_tool_result_set_structured_json(result, structured);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "MCP_TOOL_RESULT name=tab5_get_device_status result=%s",
                 esp_err_to_name(err));
        return err;
    }
    err = esp_mcp_tool_result_add_text(result, text);
    ESP_LOGI(TAG, "MCP_TOOL_RESULT name=tab5_get_device_status result=%s",
             esp_err_to_name(err));
    return err;
}

static esp_err_t brightness_tool_callback(
    const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    if (properties == NULL || result == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const int percent =
        esp_mcp_property_list_get_property_int(properties, "percent");
    if (percent < TAB5_DISPLAY_BRIGHTNESS_MIN ||
        percent > TAB5_DISPLAY_BRIGHTNESS_MAX) {
        ESP_LOGW(TAG,
                 "MCP_TOOL_INVOKED name=tab5_set_display_brightness result=invalid_argument percent=%d",
                 percent);
        (void)esp_mcp_tool_result_set_is_error(result, true);
        return esp_mcp_tool_result_add_text(
            result, "Brightness percent must be between 10 and 100.");
    }

    const esp_err_t err = tab5_device_control_set_brightness(percent);
    ESP_LOGI(TAG,
             "MCP_TOOL_INVOKED name=tab5_set_display_brightness percent=%d result=%s",
             percent, esp_err_to_name(err));
    if (err != ESP_OK) {
        (void)esp_mcp_tool_result_set_is_error(result, true);
        return esp_mcp_tool_result_add_text(
            result, "Tab5 display brightness could not be changed.");
    }

    if (s_brightness_callback != NULL) {
        s_brightness_callback(percent, s_callback_user_data);
    }

    char structured[72];
    char text[72];
    (void)snprintf(structured, sizeof(structured),
                   "{\"display_brightness_percent\":%d}", percent);
    (void)snprintf(text, sizeof(text), "Display brightness set to %d%%.",
                   percent);
    esp_err_t result_err =
        esp_mcp_tool_result_set_structured_json(result, structured);
    if (result_err != ESP_OK) {
        ESP_LOGW(TAG,
                 "MCP_TOOL_RESULT name=tab5_set_display_brightness percent=%d result=%s",
                 percent, esp_err_to_name(result_err));
        return result_err;
    }
    result_err = esp_mcp_tool_result_add_text(result, text);
    ESP_LOGI(TAG,
             "MCP_TOOL_RESULT name=tab5_set_display_brightness percent=%d result=%s",
             percent, esp_err_to_name(result_err));
    return result_err;
}

static esp_err_t volume_tool_callback(
    const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    if (properties == NULL || result == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const int volume =
        esp_mcp_property_list_get_property_int(properties, "volume");
    if (volume < 0 || volume > 100) {
        ESP_LOGW(TAG,
                 "MCP_TOOL_INVOKED name=self.audio_speaker.set_volume result=invalid_argument volume=%d",
                 volume);
        (void)esp_mcp_tool_result_set_is_error(result, true);
        return esp_mcp_tool_result_add_text(
            result, "Volume must be between 0 and 100.");
    }

    esp_err_t err = media_player_set_volume(volume);
    if (err == ESP_OK) {
        err = tab5_xiaozhi_audio_set_volume(volume);
    }
    ESP_LOGI(TAG,
             "MCP_TOOL_INVOKED name=self.audio_speaker.set_volume volume=%d result=%s",
             volume, esp_err_to_name(err));
    if (err != ESP_OK) {
        (void)esp_mcp_tool_result_set_is_error(result, true);
        return esp_mcp_tool_result_add_text(
            result, "Tab5 speaker volume could not be changed.");
    }

    if (s_volume_callback != NULL) {
        s_volume_callback(volume, s_callback_user_data);
    }

    char structured[64];
    char text[64];
    (void)snprintf(structured, sizeof(structured),
                   "{\"audio_volume_percent\":%d}", volume);
    (void)snprintf(text, sizeof(text), "Speaker volume set to %d%%.", volume);
    esp_err_t result_err =
        esp_mcp_tool_result_set_structured_json(result, structured);
    if (result_err != ESP_OK) {
        ESP_LOGW(TAG,
                 "MCP_TOOL_RESULT name=self.audio_speaker.set_volume volume=%d result=%s",
                 volume, esp_err_to_name(result_err));
        return result_err;
    }
    result_err = esp_mcp_tool_result_add_text(result, text);
    ESP_LOGI(TAG,
             "MCP_TOOL_RESULT name=self.audio_speaker.set_volume volume=%d result=%s",
             volume, esp_err_to_name(result_err));
    return result_err;
}

static const char *robot_action_result_name(
    tab5_tonybot_action_result_t result)
{
    switch (result) {
    case TAB5_TONYBOT_ACTION_OK:
        return "ok";
    case TAB5_TONYBOT_ACTION_ERR:
        return "err";
    case TAB5_TONYBOT_ACTION_NO_REPLY:
        return "no_reply";
    case TAB5_TONYBOT_ACTION_NOT_READY:
        return "not_ready";
    case TAB5_TONYBOT_ACTION_SEND_FAILED:
        return "send_failed";
    case TAB5_TONYBOT_ACTION_INVALID_ARGUMENT:
        return "invalid_argument";
    default:
        return "unknown";
    }
}

static esp_err_t robot_action_tool_callback(
    const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    if (properties == NULL || result == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const int action_id =
        esp_mcp_property_list_get_property_int(properties, "action_id");
    if (action_id < TAB5_TONYBOT_ACTION_MIN ||
        action_id > TAB5_TONYBOT_ACTION_MAX) {
        ESP_LOGW(TAG,
                 "MCP_TOOL_INVOKED name=tab5_robot_action result=invalid_argument action=%d",
                 action_id);
        (void)esp_mcp_tool_result_set_is_error(result, true);
        return esp_mcp_tool_result_add_text(
            result, "动作组编号必须在 0 到 158 之间。");
    }

    const tab5_tonybot_action_result_t reply =
        tab5_tonybot_send_action_and_wait(action_id,
                                          TAB5_TONYBOT_ACK_TIMEOUT_MS);
    const char *result_name = robot_action_result_name(reply);
    char text[256];
    bool is_error = false;
    switch (reply) {
    case TAB5_TONYBOT_ACTION_OK:
        (void)snprintf(text, sizeof(text), "已执行动作组 %d。", action_id);
        break;
    case TAB5_TONYBOT_ACTION_ERR:
        (void)snprintf(text, sizeof(text),
                       "机器人回应 ERR：动作组 %d 不存在，或舵机板未就绪。",
                       action_id);
        is_error = true;
        break;
    case TAB5_TONYBOT_ACTION_NO_REPLY:
        (void)snprintf(
            text, sizeof(text),
            "动作组 %d 已下发，但 %ums 内未收到回执；机器人可能正在执行长动作，这不一定是失败。",
            action_id, (unsigned)TAB5_TONYBOT_ACK_TIMEOUT_MS);
        break;
    case TAB5_TONYBOT_ACTION_NOT_READY:
        (void)snprintf(
            text, sizeof(text),
            "机器人链路未就绪：请先连接 Wi-Fi，并确认机器人已上电。");
        is_error = true;
        break;
    case TAB5_TONYBOT_ACTION_SEND_FAILED:
        (void)snprintf(text, sizeof(text), "动作组 %d 发送失败。", action_id);
        is_error = true;
        break;
    case TAB5_TONYBOT_ACTION_INVALID_ARGUMENT:
    default:
        (void)snprintf(text, sizeof(text),
                       "动作组编号必须在 0 到 158 之间。");
        is_error = true;
        break;
    }

    ESP_LOGI(TAG,
             "MCP_TOOL_INVOKED name=tab5_robot_action action=%d result=%s",
             action_id, result_name);
    if (is_error) {
        (void)esp_mcp_tool_result_set_is_error(result, true);
    }

    char structured[96];
    (void)snprintf(structured, sizeof(structured),
                   "{\"action_id\":%d,\"result\":\"%s\"}", action_id,
                   result_name);
    esp_err_t result_err =
        esp_mcp_tool_result_set_structured_json(result, structured);
    if (result_err != ESP_OK) {
        ESP_LOGW(TAG,
                 "MCP_TOOL_RESULT name=tab5_robot_action action=%d result=%s",
                 action_id, esp_err_to_name(result_err));
        return result_err;
    }
    result_err = esp_mcp_tool_result_add_text(result, text);
    ESP_LOGI(TAG,
             "MCP_TOOL_RESULT name=tab5_robot_action action=%d result=%s",
             action_id, esp_err_to_name(result_err));
    return result_err;
}

static esp_err_t robot_check_link_tool_callback(
    const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    (void)properties;
    if (result == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    char robot_ip[TAB5_TONYBOT_ROBOT_IP_LEN] = {0};
    bool found = false;
    const esp_err_t err = tab5_tonybot_probe_and_wait(
        TAB5_TONYBOT_ACK_TIMEOUT_MS, robot_ip, sizeof(robot_ip), &found);

    char structured[128];
    char text[160];
    bool is_error = false;
    const char *result_name = "not_found";
    if (err == ESP_OK && found) {
        result_name = "found";
        (void)snprintf(structured, sizeof(structured),
                       "{\"connected\":true,\"robot_ip\":\"%s\"}", robot_ip);
        (void)snprintf(text, sizeof(text), "连接正常，机器人地址 %s。",
                       robot_ip);
    } else if (err == ESP_ERR_INVALID_STATE) {
        result_name = "not_ready";
        is_error = true;
        (void)snprintf(structured, sizeof(structured),
                       "{\"connected\":false,\"error\":\"not_ready\"}");
        (void)snprintf(
            text, sizeof(text),
            "机器人链路未就绪：请先连接 Wi-Fi，并确认机器人已上电。");
    } else if (err != ESP_OK) {
        result_name = "send_failed";
        is_error = true;
        (void)snprintf(structured, sizeof(structured),
                       "{\"connected\":false,\"error\":\"send_failed\"}");
        (void)snprintf(text, sizeof(text), "探测失败：机器人指令发送失败。");
    } else {
        (void)snprintf(structured, sizeof(structured),
                       "{\"connected\":false}");
        (void)snprintf(text, sizeof(text), "连接失败：机器人没有回应。");
    }

    ESP_LOGI(TAG,
             "MCP_TOOL_INVOKED name=tab5_robot_check_link result=%s",
             result_name);
    if (is_error) {
        (void)esp_mcp_tool_result_set_is_error(result, true);
    }
    esp_err_t result_err =
        esp_mcp_tool_result_set_structured_json(result, structured);
    if (result_err != ESP_OK) {
        ESP_LOGW(TAG,
                 "MCP_TOOL_RESULT name=tab5_robot_check_link result=%s",
                 esp_err_to_name(result_err));
        return result_err;
    }
    result_err = esp_mcp_tool_result_add_text(result, text);
    ESP_LOGI(TAG, "MCP_TOOL_RESULT name=tab5_robot_check_link result=%s",
             esp_err_to_name(result_err));
    return result_err;
}


static esp_err_t music_list_tool_callback(
    const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    (void)properties;
    if (result == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const size_t count = tab5_media_voice_music_count();
    ESP_LOGI(TAG, "MCP_TOOL_INVOKED name=tab5_music_list count=%u",
             (unsigned)count);

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddNumberToObject(root, "count", (double)count);
    cJSON *tracks = cJSON_AddArrayToObject(root, "tracks");
    if (tracks == NULL) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }

    const size_t text_capacity = 96U + count * 280U;
    char *text = malloc(text_capacity);
    if (text == NULL) {
        cJSON_Delete(root);
        return ESP_ERR_NO_MEM;
    }
    int written = snprintf(text, text_capacity, "本地音乐共 %u 首",
                           (unsigned)count);
    size_t offset = written > 0 ? (size_t)written : 0U;
    if (offset >= text_capacity) {
        offset = text_capacity - 1U;
    }
    if (count == 0) {
        (void)snprintf(&text[offset], text_capacity - offset,
                       "。未找到可播放的音频文件；请确认 SD/USB 已插入后重新进入小智页面。");
    }
    for (size_t i = 0; i < count; ++i) {
        char label[256];
        if (tab5_media_voice_music_label(i, label, sizeof(label)) != ESP_OK) {
            continue;
        }
        cJSON *track = cJSON_CreateObject();
        if (track == NULL) {
            cJSON_Delete(root);
            free(text);
            return ESP_ERR_NO_MEM;
        }
        cJSON_AddNumberToObject(track, "index", (double)(i + 1U));
        cJSON_AddStringToObject(track, "label", label);
        cJSON_AddItemToArray(tracks, track);

        const size_t remaining = text_capacity - offset;
        written = snprintf(&text[offset], remaining, "\n%u. %s",
                           (unsigned)(i + 1U), label);
        if (written < 0) {
            break;
        }
        if ((size_t)written >= remaining) {
            offset = text_capacity - 1U;
            break;
        }
        offset += (size_t)written;
    }

    char *structured = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (structured == NULL) {
        free(text);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err =
        esp_mcp_tool_result_set_structured_json(result, structured);
    cJSON_free(structured);
    if (err == ESP_OK) {
        err = esp_mcp_tool_result_add_text(result, text);
    }
    free(text);
    ESP_LOGI(TAG, "MCP_TOOL_RESULT name=tab5_music_list result=%s",
             esp_err_to_name(err));
    return err;
}

static esp_err_t music_play_tool_callback(
    const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    if (properties == NULL || result == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    const char *query =
        esp_mcp_property_list_get_property_string(properties, "query");
    const int index =
        esp_mcp_property_list_get_property_int(properties, "index");
    char title[TAB5_MEDIA_VOICE_TITLE_MAX];
    size_t resolved_index = 0;
    const esp_err_t err = tab5_media_voice_schedule_play(
        index, query, title, sizeof(title), &resolved_index);
    ESP_LOGI(TAG,
             "MCP_TOOL_INVOKED name=tab5_music_play index=%d query_len=%u result=%s resolved=%u",
             index, (unsigned)(query != NULL ? strlen(query) : 0U),
             esp_err_to_name(err), (unsigned)resolved_index);
    if (err != ESP_OK) {
        (void)esp_mcp_tool_result_set_is_error(result, true);
        if (err == ESP_ERR_NOT_FOUND) {
            return esp_mcp_tool_result_add_text(
                result,
                "没有找到匹配的本地歌曲。请先调用 tab5_music_list 查看可用歌曲。");
        }
        if (err == ESP_ERR_INVALID_ARG) {
            return esp_mcp_tool_result_add_text(
                result,
                "请提供 index（tab5_music_list 返回的 1 开始序号）或 query（歌名关键词）。");
        }
        return esp_mcp_tool_result_add_text(
            result, "无法安排本地音乐播放。");
    }

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddBoolToObject(root, "queued", true);
    cJSON_AddNumberToObject(root, "index", (double)resolved_index);
    cJSON_AddStringToObject(root, "title", title);
    char *structured = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (structured == NULL) {
        return ESP_ERR_NO_MEM;
    }
    char text[256];
    (void)snprintf(text, sizeof(text),
                   "已安排播放第 %u 首：%s。播放将在本次回复结束后开始。",
                   (unsigned)resolved_index, title);
    esp_err_t result_err =
        esp_mcp_tool_result_set_structured_json(result, structured);
    cJSON_free(structured);
    if (result_err == ESP_OK) {
        result_err = esp_mcp_tool_result_add_text(result, text);
    }
    ESP_LOGI(TAG, "MCP_TOOL_RESULT name=tab5_music_play result=%s",
             esp_err_to_name(result_err));
    return result_err;
}

static esp_err_t music_stop_tool_callback(
    const esp_mcp_property_list_t *properties, esp_mcp_tool_result_t *result)
{
    (void)properties;
    if (result == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const esp_err_t err = tab5_media_voice_schedule_stop();
    ESP_LOGI(TAG, "MCP_TOOL_INVOKED name=tab5_music_stop result=%s",
             esp_err_to_name(err));
    if (err != ESP_OK) {
        (void)esp_mcp_tool_result_set_is_error(result, true);
        return esp_mcp_tool_result_add_text(
            result, "当前没有正在播放的本地音乐。");
    }
    esp_err_t result_err = esp_mcp_tool_result_set_structured_json(
        result, "{\"queued\":true,\"action\":\"stop\"}");
    if (result_err == ESP_OK) {
        result_err = esp_mcp_tool_result_add_text(
            result, "将在本次回复结束后停止播放本地音乐。");
    }
    ESP_LOGI(TAG, "MCP_TOOL_RESULT name=tab5_music_stop result=%s",
             esp_err_to_name(result_err));
    return result_err;
}

static esp_err_t add_music_list_tool(esp_mcp_t *engine)
{
    esp_mcp_tool_t *tool = esp_mcp_tool_create_ex(
        "tab5_music_list", "List Tab5 local music",
        "列出 SD 卡和 USB 存储中扫描到的本地音乐（MP3/FLAC/M4A/AAC/OGG/Opus/WAV），"
        "返回 1 开始的序号和名称。用户要播放本地歌曲前先调用。"
        "最多返回 32 首；界面列表可以浏览更多。",
        music_list_tool_callback);
    if (tool == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const esp_err_t err = esp_mcp_add_tool(engine, tool);
    if (err != ESP_OK) {
        (void)esp_mcp_tool_destroy(tool);
    }
    return err;
}

static esp_err_t add_music_play_tool(esp_mcp_t *engine)
{
    esp_mcp_tool_t *tool = esp_mcp_tool_create_ex(
        "tab5_music_play", "Play Tab5 local music",
        "播放 SD 卡或 USB 中的本地音乐。参数 index 为 tab5_music_list 返回的 1 开始序号，"
        "query 为歌名关键词（二选一，index 优先）。播放会在本次回复结束后开始；"
        "音乐播放时点击“开始聆听”会先暂停音乐，语音回合结束后自动继续。",
        music_play_tool_callback);
    if (tool == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_mcp_property_t *index = esp_mcp_property_create_with_int_and_range(
        "index", 0, 0, TAB5_MEDIA_VOICE_MAX_TRACKS);
    esp_mcp_property_t *query =
        esp_mcp_property_create_with_string("query", "");
    if (index == NULL || query == NULL) {
        if (index != NULL) {
            (void)esp_mcp_property_destroy(index);
        }
        if (query != NULL) {
            (void)esp_mcp_property_destroy(query);
        }
        (void)esp_mcp_tool_destroy(tool);
        return ESP_ERR_NO_MEM;
    }
    (void)esp_mcp_property_set_max_length(query, 128);

    esp_err_t err = esp_mcp_tool_add_property(tool, index);
    if (err == ESP_OK) {
        err = esp_mcp_tool_add_property(tool, query);
    }
    if (err != ESP_OK) {
        (void)esp_mcp_property_destroy(index);
        (void)esp_mcp_property_destroy(query);
        (void)esp_mcp_tool_destroy(tool);
        return err;
    }
    err = esp_mcp_add_tool(engine, tool);
    if (err != ESP_OK) {
        (void)esp_mcp_tool_destroy(tool);
    }
    return err;
}

static esp_err_t add_music_stop_tool(esp_mcp_t *engine)
{
    esp_mcp_tool_t *tool = esp_mcp_tool_create_ex(
        "tab5_music_stop", "Stop Tab5 local music",
        "停止当前由小智播放的本地音乐。", music_stop_tool_callback);
    if (tool == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const esp_err_t err = esp_mcp_add_tool(engine, tool);
    if (err != ESP_OK) {
        (void)esp_mcp_tool_destroy(tool);
    }
    return err;
}

static esp_err_t add_status_tool(esp_mcp_t *engine)
{
    esp_mcp_tool_t *tool = esp_mcp_tool_create_ex(
        "tab5_get_device_status", "Get Tab5 device status",
        "Read the Tab5 Wi-Fi service state and display brightness. Does not expose the Wi-Fi name or credentials.",
        status_tool_callback);
    if (tool == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const esp_err_t err = esp_mcp_add_tool(engine, tool);
    if (err != ESP_OK) {
        (void)esp_mcp_tool_destroy(tool);
    }
    return err;
}

static esp_err_t add_volume_tool(esp_mcp_t *engine)
{
    esp_mcp_tool_t *tool = esp_mcp_tool_create_ex(
        "self.audio_speaker.set_volume", "Set Tab5 speaker volume",
        "设置 Tab5 扬声器音量，参数 volume 为 0 到 100 的百分比。"
        "该音量同时作用于小智语音回复和本地音乐；用户要求调高、调低或指定音量时调用。",
        volume_tool_callback);
    if (tool == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_mcp_property_t *volume = esp_mcp_property_create_with_int_and_range(
        "volume", media_player_get_volume(), 0, 100);
    if (volume == NULL) {
        (void)esp_mcp_tool_destroy(tool);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = esp_mcp_tool_add_property(tool, volume);
    if (err != ESP_OK) {
        (void)esp_mcp_property_destroy(volume);
        (void)esp_mcp_tool_destroy(tool);
        return err;
    }
    err = esp_mcp_add_tool(engine, tool);
    if (err != ESP_OK) {
        (void)esp_mcp_tool_destroy(tool);
    }
    return err;
}

static esp_err_t add_brightness_tool(esp_mcp_t *engine)
{
    esp_mcp_tool_t *tool = esp_mcp_tool_create_ex(
        "tab5_set_display_brightness", "Set Tab5 display brightness",
        "Set the Tab5 LCD backlight percentage from 10 to 100.",
        brightness_tool_callback);
    if (tool == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_mcp_property_t *percent = esp_mcp_property_create_with_int_and_range(
        "percent", tab5_device_control_get_brightness(),
        TAB5_DISPLAY_BRIGHTNESS_MIN,
        TAB5_DISPLAY_BRIGHTNESS_MAX);
    if (percent == NULL) {
        (void)esp_mcp_tool_destroy(tool);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = esp_mcp_tool_add_property(tool, percent);
    if (err != ESP_OK) {
        (void)esp_mcp_property_destroy(percent);
        (void)esp_mcp_tool_destroy(tool);
        return err;
    }
    err = esp_mcp_add_tool(engine, tool);
    if (err != ESP_OK) {
        (void)esp_mcp_tool_destroy(tool);
    }
    return err;
}

static esp_err_t add_robot_action_tool(esp_mcp_t *engine)
{
    esp_mcp_tool_t *tool = esp_mcp_tool_create_ex(
        "tab5_robot_action", "Control Tonybot robot",
        "控制 Tonybot 人形机器人执行动作组，参数 action_id 是动作组编号。"
        "站立行走：0 立正、19 快速立正、18 前进过渡、21 前进一步、22 后退、"
        "23 左转原地、24 右转原地、34 左转前进、35 右转前进、31 下蹲前进、49 原地踏步。"
        "身体运动：7 俯卧撑、8 仰卧起坐、16 下蹲、30 下蹲立正、17 大鹏展翅、"
        "50 扭腰、62 捶胸、11 左侧滑、12 右侧滑、15 开怀大笑、26 抱娃娃、"
        "27 伸右手、28 双手前撑、29 双手后撑、48 介绍动作。"
        "打招呼：9 挥手、10 鞠躬。"
        "格斗踢球：55 左脚射门、56 右脚射门、51 左侧踢、52 右侧踢、"
        "57 左勾拳、58 右勾拳、53 左弯勾拳、54 右弯勾拳、59 前进拳击、"
        "60 下蹲拳、61 咏春拳。"
        "倒地起立：101 后倒站立、102 前倒站立。"
        "抓取：78 抓取、79 放下、80 抓着前进、81 抓着走。"
        "体操：103 体操。"
        "舞蹈：150 街舞、151 江南Style、152 小苹果、153 La Song、154 倍儿爽、"
        "155 Fantastic Baby、156 超级冠军、157 青春修炼手册、158 爱出发。"
        "用户只说跳舞没指定哪支时用 150。只支持以上编号，其他编号没有动作文件。",
        robot_action_tool_callback);
    if (tool == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_mcp_property_t *action_id =
        esp_mcp_property_create_with_int_and_range(
            "action_id", TAB5_TONYBOT_ACTION_DEFAULT,
            TAB5_TONYBOT_ACTION_MIN, TAB5_TONYBOT_ACTION_MAX);
    if (action_id == NULL) {
        (void)esp_mcp_tool_destroy(tool);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = esp_mcp_tool_add_property(tool, action_id);
    if (err != ESP_OK) {
        (void)esp_mcp_property_destroy(action_id);
        (void)esp_mcp_tool_destroy(tool);
        return err;
    }
    err = esp_mcp_add_tool(engine, tool);
    if (err != ESP_OK) {
        (void)esp_mcp_tool_destroy(tool);
    }
    return err;
}

static esp_err_t add_robot_check_link_tool(esp_mcp_t *engine)
{
    esp_mcp_tool_t *tool = esp_mcp_tool_create_ex(
        "tab5_robot_check_link", "Check Tonybot robot link",
        "检查与 Tonybot 机器人的网络连接。用户问机器人连上了吗、能不能连上机器人时调用。",
        robot_check_link_tool_callback);
    if (tool == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const esp_err_t err = esp_mcp_add_tool(engine, tool);
    if (err != ESP_OK) {
        (void)esp_mcp_tool_destroy(tool);
    }
    return err;
}

static esp_err_t create_mcp_engine(esp_mcp_t **engine_out)
{
    if (engine_out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *engine_out = NULL;

    esp_mcp_t *engine = NULL;
    esp_err_t err = esp_mcp_create(&engine);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_mcp_set_xiaozhi_server_identity(engine, "M5Stack Tab5",
                                              "native-hmi-1");
    if (err == ESP_OK) {
        err = add_status_tool(engine);
    }
    if (err == ESP_OK) {
        err = add_brightness_tool(engine);
    }
    if (err == ESP_OK) {
        err = add_volume_tool(engine);
    }
    if (err == ESP_OK) {
        err = add_robot_action_tool(engine);
    }
    if (err == ESP_OK) {
        err = add_robot_check_link_tool(engine);
    }
    if (err == ESP_OK) {
        err = add_music_list_tool(engine);
    }
    if (err == ESP_OK) {
        err = add_music_play_tool(engine);
    }
    if (err == ESP_OK) {
        err = add_music_stop_tool(engine);
    }
    if (err != ESP_OK) {
        (void)esp_mcp_destroy(engine);
        return err;
    }
    *engine_out = engine;
    return ESP_OK;
}

static esp_err_t register_transport_events(void)
{
    if (s_event_handler_registered) {
        return ESP_OK;
    }
    const esp_err_t err = esp_event_handler_register(
        ESP_XIAOZHI_CHAT_EVENTS, ESP_EVENT_ANY_ID, on_transport_event, NULL);
    if (err == ESP_OK) {
        s_event_handler_registered = true;
    }
    return err;
}

static void fail_chat_start(esp_err_t error)
{
    tab5_media_voice_stop_all();
    esp_err_t cleanup_error = tab5_xiaozhi_audio_abort_session();
    if (cleanup_error == ESP_OK) {
        cleanup_error = tab5_xiaozhi_audio_release();
    }
    s_audio_channel_ready = false;
    if (cleanup_error != ESP_OK) {
        ESP_LOGE(TAG, "audio cleanup deferred after chat error: %s",
                 esp_err_to_name(cleanup_error));
        publish_state(TAB5_XIAOZHI_STATE_FAILED,
                      "audio task stop timed out; retry disconnect");
        return;
    }
    if (s_chat_handle != 0) {
        (void)esp_xiaozhi_chat_deinit(s_chat_handle);
        s_chat_handle = 0;
    }
    if (s_mcp_engine != NULL) {
        (void)esp_mcp_destroy(s_mcp_engine);
        s_mcp_engine = NULL;
    }
    s_chat_started = false;
    char detail[48];
    (void)snprintf(detail, sizeof(detail), "%s", esp_err_to_name(error));
    publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
}

static void log_http_bootstrap_preflight(void)
{
    esp_netif_t *station = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip_info = {0};
    const esp_err_t ip_result = station != NULL
                                    ? esp_netif_get_ip_info(station, &ip_info)
                                    : ESP_ERR_NOT_FOUND;
    const bool has_ipv4 = ip_result == ESP_OK && ip_info.ip.addr != 0;
    const time_t now = time(NULL);
    const bool clock_valid = now >= (time_t)1704067200;

    ESP_LOGI(TAG,
             "HTTP_BOOTSTRAP_PREFLIGHT wifi=%s ipv4=%d clock_valid=%d epoch=%lld",
             network_state_name(tab5_network_service_get_state()), has_ipv4,
             clock_valid, (long long)now);
}

static void log_bootstrap_endpoint_connectivity(void)
{
    const char *url = CONFIG_XIAOZHI_OTA_URL;
    const char *authority = NULL;
    int port = 0;
    if (strncmp(url, "https://", 8) == 0) {
        authority = url + 8;
        port = 443;
    } else if (strncmp(url, "http://", 7) == 0) {
        authority = url + 7;
        port = 80;
    } else {
        ESP_LOGE(TAG, "HTTP_ENDPOINT_PREFLIGHT result=unsupported_scheme");
        return;
    }

    const char *authority_end = strpbrk(authority, "/?#");
    if (authority_end == NULL) {
        authority_end = authority + strlen(authority);
    }
    const char *port_separator = memchr(authority, ':',
                                        (size_t)(authority_end - authority));
    const char *host_end = port_separator != NULL ? port_separator
                                                   : authority_end;
    const size_t host_length = (size_t)(host_end - authority);
    char host[128];
    if (host_length == 0 || host_length >= sizeof(host)) {
        ESP_LOGE(TAG, "HTTP_ENDPOINT_PREFLIGHT result=invalid_host");
        return;
    }
    memcpy(host, authority, host_length);
    host[host_length] = '\0';

    if (port_separator != NULL) {
        char *port_end = NULL;
        const unsigned long parsed_port = strtoul(port_separator + 1,
                                                  &port_end, 10);
        if (port_end != authority_end || parsed_port == 0 ||
            parsed_port > 65535UL) {
            ESP_LOGE(TAG, "HTTP_ENDPOINT_PREFLIGHT result=invalid_port");
            return;
        }
        port = (int)parsed_port;
    }

    char port_text[6];
    (void)snprintf(port_text, sizeof(port_text), "%d", port);
    const struct addrinfo hints = {
        .ai_family = AF_UNSPEC,
        .ai_socktype = SOCK_STREAM,
        .ai_protocol = IPPROTO_TCP,
    };
    struct addrinfo *addresses = NULL;
    const int dns_result = getaddrinfo(host, port_text, &hints, &addresses);
    if (dns_result != 0 || addresses == NULL) {
        ESP_LOGE(TAG, "HTTP_ENDPOINT_PREFLIGHT dns=failed resolver=%d",
                 dns_result);
        if (addresses != NULL) {
            freeaddrinfo(addresses);
        }
        return;
    }

    size_t address_count = 0;
    for (const struct addrinfo *address = addresses; address != NULL;
         address = address->ai_next) {
        ++address_count;
    }
    ESP_LOGI(TAG, "HTTP_ENDPOINT_PREFLIGHT dns=ok addresses=%u port=%d",
             (unsigned)address_count, port);

    const struct addrinfo *address = addresses;
    const char *stage = "socket";
    int failure_code = 0;
    int socket_fd = socket(address->ai_family, address->ai_socktype,
                           address->ai_protocol);
    bool connected = false;
    if (socket_fd < 0) {
        failure_code = errno;
    } else {
        const int current_flags = fcntl(socket_fd, F_GETFL, 0);
        if (current_flags < 0 ||
            fcntl(socket_fd, F_SETFL, current_flags | O_NONBLOCK) < 0) {
            stage = "nonblocking";
            failure_code = errno;
        } else {
            stage = "connect";
            const int connect_result = connect(socket_fd, address->ai_addr,
                                               address->ai_addrlen);
            if (connect_result == 0) {
                connected = true;
            } else if (errno == EINPROGRESS || errno == EWOULDBLOCK) {
                fd_set write_set;
                FD_ZERO(&write_set);
                FD_SET(socket_fd, &write_set);
                struct timeval timeout = {
                    .tv_sec = 2,
                    .tv_usec = 0,
                };
                const int select_result = select(socket_fd + 1, NULL,
                                                 &write_set, NULL, &timeout);
                if (select_result == 0) {
                    stage = "connect_timeout";
                    failure_code = ETIMEDOUT;
                } else if (select_result < 0) {
                    stage = "select";
                    failure_code = errno;
                } else {
                    int socket_error = 0;
                    socklen_t socket_error_length = sizeof(socket_error);
                    if (getsockopt(socket_fd, SOL_SOCKET, SO_ERROR,
                                   &socket_error,
                                   &socket_error_length) < 0) {
                        stage = "getsockopt";
                        failure_code = errno;
                    } else if (socket_error != 0) {
                        stage = "connect";
                        failure_code = socket_error;
                    } else {
                        connected = true;
                    }
                }
            } else {
                failure_code = errno;
            }
        }
    }

    if (connected) {
        ESP_LOGI(TAG, "HTTP_ENDPOINT_PREFLIGHT tcp=ok port=%d", port);
    } else {
        ESP_LOGE(TAG,
                 "HTTP_ENDPOINT_PREFLIGHT tcp=failed stage=%s code=%d",
                 stage, failure_code);
    }
    if (socket_fd >= 0) {
        close(socket_fd);
    }
    freeaddrinfo(addresses);
}

static void process_open_audio_channel(void)
{
    if (s_chat_handle == 0 || !s_chat_started) {
        publish_state(TAB5_XIAOZHI_STATE_FAILED,
                      "transport is not ready for audio");
        return;
    }
    if (esp_xiaozhi_chat_is_audio_channel_opened(s_chat_handle)) {
        return;
    }

    s_audio_channel_ready = false;
    const esp_err_t cleanup_error = tab5_xiaozhi_audio_release();
    if (cleanup_error != ESP_OK) {
        char detail[48];
        (void)snprintf(detail, sizeof(detail), "audio cleanup: %s",
                       esp_err_to_name(cleanup_error));
        publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
        return;
    }
    publish_state(TAB5_XIAOZHI_STATE_AUDIO_CHANNEL_OPENING,
                  "negotiating Opus audio channel");
    const esp_xiaozhi_chat_audio_t requested_audio = {
        .format = "opus",
        .sample_rate = 16000,
        .channels = 1,
        .frame_duration = 60,
    };
    const esp_err_t err = esp_xiaozhi_chat_open_audio_channel(
        s_chat_handle, &requested_audio, NULL, 0);
    if (err != ESP_OK) {
        char detail[48];
        (void)snprintf(detail, sizeof(detail), "audio open: %s",
                       esp_err_to_name(err));
        publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
    }
}

static void process_audio_channel_opened(void)
{
    if (s_chat_handle == 0 || !s_chat_started ||
        !esp_xiaozhi_chat_is_audio_channel_opened(s_chat_handle)) {
        return;
    }

    esp_xiaozhi_chat_audio_t negotiated_audio = {0};
    esp_err_t err = esp_xiaozhi_chat_get_audio_params(
        s_chat_handle, &negotiated_audio);
    if (err == ESP_OK) {
        err = tab5_xiaozhi_audio_prepare(s_chat_handle, &negotiated_audio);
    }
    if (err != ESP_OK) {
        const esp_err_t cleanup_error = tab5_xiaozhi_audio_release();
        s_audio_channel_ready = false;
        (void)esp_xiaozhi_chat_close_audio_channel(s_chat_handle);
        char detail[48];
        if (cleanup_error == ESP_OK) {
            (void)snprintf(detail, sizeof(detail), "audio setup: %s",
                           esp_err_to_name(err));
        } else {
            (void)snprintf(detail, sizeof(detail), "audio cleanup: %s",
                           esp_err_to_name(cleanup_error));
        }
        publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
        return;
    }

    s_audio_channel_ready = true;
    ESP_LOGI(TAG, "AUDIO_CHANNEL_READY format=%s rate=%d channels=%d frame_ms=%d",
             negotiated_audio.format != NULL ? negotiated_audio.format : "opus",
             negotiated_audio.sample_rate, negotiated_audio.channels,
             negotiated_audio.frame_duration);
    publish_state(TAB5_XIAOZHI_STATE_AUDIO_READY,
                  "audio channel and Opus codecs ready");
    if (auto_conversation_get() && !tab5_media_voice_is_active()) {
        ESP_LOGI(TAG, "AUTO_LISTENING_TRIGGER reason=audio_ready");
        process_start_listening();
    }
}

static void process_start_listening(void)
{
    if (s_chat_handle == 0 || !s_chat_started || !s_audio_channel_ready ||
        s_hardware_path_mutex == NULL) {
        publish_state(TAB5_XIAOZHI_STATE_FAILED,
                      "connect Xiaozhi and wait for audio ready");
        return;
    }
    if (tab5_xiaozhi_audio_is_active()) {
        const tab5_xiaozhi_state_t active_state =
            tab5_xiaozhi_audio_is_listening()
                ? TAB5_XIAOZHI_STATE_LISTENING
                : TAB5_XIAOZHI_STATE_WAITING_FOR_REPLY;
        publish_state(active_state, "audio session is already active");
        return;
    }

    bool music_paused = false;
    if (tab5_media_voice_is_active()) {
        const esp_err_t pause_err =
            tab5_media_voice_pause_for_listening(&music_paused);
        if (pause_err != ESP_OK || !music_paused) {
            char detail[48];
            (void)snprintf(detail, sizeof(detail), "music pause: %s",
                           esp_err_to_name(pause_err));
            publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
            return;
        }
        ESP_LOGI(TAG, "LOCAL_MUSIC_PAUSED_FOR_LISTENING");
    }

    esp_err_t err = esp_xiaozhi_chat_send_start_listening(
        s_chat_handle, ESP_XIAOZHI_CHAT_LISTENING_MODE_AUTO);
    if (err != ESP_OK) {
        if (music_paused) {
            tab5_media_voice_apply_after_turn();
        }
        char detail[48];
        (void)snprintf(detail, sizeof(detail), "start listening: %s",
                       esp_err_to_name(err));
        publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
        return;
    }

    err = tab5_xiaozhi_audio_start_listening(s_hardware_path_mutex);
    if (err != ESP_OK) {
        (void)esp_xiaozhi_chat_send_stop_listening(s_chat_handle);
        const esp_err_t cleanup_error = tab5_xiaozhi_audio_abort_session();
        if (music_paused) {
            tab5_media_voice_apply_after_turn();
        }
        char detail[48];
        if (cleanup_error == ESP_OK) {
            (void)snprintf(detail, sizeof(detail), "audio device: %s",
                           esp_err_to_name(err));
        } else {
            (void)snprintf(detail, sizeof(detail), "audio cleanup: %s",
                           esp_err_to_name(cleanup_error));
        }
        publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
        return;
    }

    publish_state(TAB5_XIAOZHI_STATE_LISTENING,
                  "automatic speech detection is active");
    ESP_LOGI(TAG, "AUTO_LISTENING_STARTED mode=auto");
}

static void process_stop_listening(void)
{
    if (s_chat_handle == 0 || !s_chat_started ||
        !tab5_xiaozhi_audio_is_active()) {
        publish_state(s_audio_channel_ready ? TAB5_XIAOZHI_STATE_AUDIO_READY
                                            : TAB5_XIAOZHI_STATE_CONNECTED,
                      "no active listening session");
        return;
    }

    esp_err_t err = tab5_xiaozhi_audio_stop_capture();
    if (err != ESP_OK) {
        char detail[48];
        (void)snprintf(detail, sizeof(detail), "capture stop: %s",
                       esp_err_to_name(err));
        publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
        return;
    }

    err = esp_xiaozhi_chat_send_stop_listening(s_chat_handle);
    ESP_LOGI(TAG, "STOP_LISTENING_SENT code=%s", esp_err_to_name(err));
    if (err != ESP_OK) {
        const esp_err_t cleanup_error = tab5_xiaozhi_audio_abort_session();
        if (cleanup_error == ESP_OK) {
            tab5_media_voice_apply_after_turn();
        }
        char detail[48];
        if (cleanup_error == ESP_OK) {
            (void)snprintf(detail, sizeof(detail), "stop listening: %s",
                           esp_err_to_name(err));
        } else {
            (void)snprintf(detail, sizeof(detail), "audio cleanup: %s",
                           esp_err_to_name(cleanup_error));
        }
        publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
        return;
    }

    publish_state(TAB5_XIAOZHI_STATE_WAITING_FOR_REPLY,
                  "utterance sent; waiting for TTS");
}

static void process_connect(void)
{
    const tab5_xiaozhi_state_t state = tab5_xiaozhi_service_get_state();
    if (state == TAB5_XIAOZHI_STATE_BOOTSTRAPPING ||
        state == TAB5_XIAOZHI_STATE_ACTIVATING ||
        state == TAB5_XIAOZHI_STATE_CONNECTING ||
        state == TAB5_XIAOZHI_STATE_CONNECTED ||
        state == TAB5_XIAOZHI_STATE_AUDIO_CHANNEL_OPENING ||
        state == TAB5_XIAOZHI_STATE_AUDIO_READY ||
        state == TAB5_XIAOZHI_STATE_LISTENING ||
        state == TAB5_XIAOZHI_STATE_WAITING_FOR_REPLY ||
        state == TAB5_XIAOZHI_STATE_SPEAKING) {
        publish_state(state, "connection request acknowledged; already active");
        return;
    }

    if (tab5_network_service_get_state() != TAB5_NETWORK_STATE_CONNECTED) {
        publish_state(TAB5_XIAOZHI_STATE_WAITING_WIFI,
                      "Connect Wi-Fi in Settings before starting Xiaozhi.");
        return;
    }

    esp_err_t err = register_transport_events();
    if (err != ESP_OK) {
        fail_chat_start(err);
        return;
    }

    if (s_chat_handle != 0) {
        const tab5_xiaozhi_state_t current_state =
            tab5_xiaozhi_service_get_state();
        const bool needs_restart =
            current_state == TAB5_XIAOZHI_STATE_DISCONNECTED ||
            current_state == TAB5_XIAOZHI_STATE_FAILED;

        if (s_chat_started && !needs_restart) {
            if (esp_xiaozhi_chat_is_audio_channel_opened(s_chat_handle)) {
                process_audio_channel_opened();
            } else {
                process_open_audio_channel();
            }
            return;
        }

        if (needs_restart) {
            ESP_LOGI(TAG,
                     "CHAT_RESTART cleanup previous transport state=%d",
                     (int)current_state);
            if (s_chat_started) {
                err = tab5_xiaozhi_audio_abort_session();
                if (err != ESP_OK) {
                    ESP_LOGE(TAG, "CHAT_RESTART audio abort failed: %s",
                             esp_err_to_name(err));
                    publish_state(TAB5_XIAOZHI_STATE_FAILED,
                                  "audio cleanup pending; retry connect");
                    return;
                }

                err = esp_xiaozhi_chat_stop(s_chat_handle);
                if (err != ESP_OK) {
                    ESP_LOGE(TAG, "CHAT_RESTART transport cleanup failed: %s",
                             esp_err_to_name(err));
                    fail_chat_start(err);
                    return;
                }
                s_chat_started = false;
            }

            s_audio_channel_ready = false;
            err = tab5_xiaozhi_audio_release();
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "CHAT_RESTART audio release failed: %s",
                         esp_err_to_name(err));
                publish_state(TAB5_XIAOZHI_STATE_FAILED,
                              "audio cleanup pending; retry connect");
                return;
            }
        }

        publish_state(TAB5_XIAOZHI_STATE_CONNECTING, "transport restart");
        err = esp_xiaozhi_chat_start(s_chat_handle);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "CHAT_RESTART start failed: %s",
                     esp_err_to_name(err));
            fail_chat_start(err);
            return;
        }
        s_chat_started = true;
        return;
    }

    publish_state(TAB5_XIAOZHI_STATE_BOOTSTRAPPING, "HTTP bootstrap");
    log_http_bootstrap_preflight();
    log_bootstrap_endpoint_connectivity();
    esp_xiaozhi_chat_info_t info = {0};
    err = esp_xiaozhi_chat_get_info(&info);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "HTTP_BOOTSTRAP_FAILED result=%s", esp_err_to_name(err));
        (void)esp_xiaozhi_chat_free_info(&info);
        fail_chat_start(err);
        return;
    }

    const time_t bootstrap_time = time(NULL);
    ESP_LOGI(TAG,
             "BOOTSTRAP_CONFIG mqtt=%d websocket=%d server_time=%d clock_valid=%d epoch=%lld",
             info.has_mqtt_config, info.has_websocket_config,
             info.has_server_time,
             bootstrap_time >= (time_t)1704067200,
             (long long)bootstrap_time);

    if (info.has_activation_challenge) {
        publish_state(TAB5_XIAOZHI_STATE_ACTIVATING, "device activation");
        err = esp_xiaozhi_chat_activate(&info, NULL);
        if (err == ESP_ERR_TIMEOUT) {
            const char *activation_detail = info.activation_code != NULL
                                                ? info.activation_code
                                                : (info.activation_message != NULL
                                                       ? info.activation_message
                                                       : "Activation is pending.");
            publish_state(TAB5_XIAOZHI_STATE_ACTIVATION_PENDING,
                          activation_detail);
            (void)esp_xiaozhi_chat_free_info(&info);
            return;
        }
        if (err != ESP_OK) {
            (void)esp_xiaozhi_chat_free_info(&info);
            fail_chat_start(err);
            return;
        }
    }

    const bool has_mqtt = info.has_mqtt_config;
    const bool has_websocket = info.has_websocket_config;
    (void)esp_xiaozhi_chat_free_info(&info);

    esp_mcp_t *engine = NULL;
    err = create_mcp_engine(&engine);
    if (err != ESP_OK) {
        fail_chat_start(err);
        return;
    }

    esp_xiaozhi_chat_config_t config = ESP_XIAOZHI_CHAT_DEFAULT_CONFIG();
    config.mcp_engine = engine;
    /* Keep engine ownership here so init failures and deinit stay single-free. */
    config.owns_mcp_engine = false;
    config.has_mqtt_config = has_mqtt;
    config.has_websocket_config = has_websocket;
    config.event_callback = on_chat_message;
    config.packet_callback = tab5_xiaozhi_audio_receive_packet;
    err = esp_xiaozhi_chat_init(&config, &s_chat_handle);
    if (err != ESP_OK) {
        (void)esp_mcp_destroy(engine);
        s_chat_handle = 0;
        fail_chat_start(err);
        return;
    }
    s_mcp_engine = engine;

    publish_state(TAB5_XIAOZHI_STATE_CONNECTING,
                  has_mqtt ? "MQTT transport" : "WebSocket transport");
    err = esp_xiaozhi_chat_start(s_chat_handle);
    if (err != ESP_OK) {
        fail_chat_start(err);
        return;
    }
    s_chat_started = true;
    ESP_LOGI(TAG, "MCP_ENGINE_READY tools=8 transport=%s",
             has_mqtt ? "mqtt" : has_websocket ? "websocket" : "unconfigured");
}

static void process_disconnect(void)
{
    tab5_media_voice_stop_all();
    s_reopen_audio_after_goodbye = false;
    if (s_chat_handle == 0 || !s_chat_started) {
        const esp_err_t cleanup_error = tab5_xiaozhi_audio_release();
        if (cleanup_error != ESP_OK) {
            char detail[48];
            (void)snprintf(detail, sizeof(detail), "audio cleanup: %s",
                           esp_err_to_name(cleanup_error));
            publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
            return;
        }
        s_audio_channel_ready = false;
        publish_state(TAB5_XIAOZHI_STATE_DISCONNECTED, "already stopped");
        return;
    }

    esp_err_t err = tab5_xiaozhi_audio_abort_session();
    if (err != ESP_OK) {
        publish_state(TAB5_XIAOZHI_STATE_FAILED,
                      "audio tasks still stopping; retry disconnect");
        return;
    }

    err = esp_xiaozhi_chat_stop(s_chat_handle);
    if (err != ESP_OK) {
        char detail[48];
        (void)snprintf(detail, sizeof(detail), "%s", esp_err_to_name(err));
        publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
        return;
    }

    s_chat_started = false;
    err = tab5_xiaozhi_audio_release();
    if (err != ESP_OK) {
        char detail[48];
        (void)snprintf(detail, sizeof(detail), "audio cleanup: %s",
                       esp_err_to_name(err));
        publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
        return;
    }
    s_audio_channel_ready = false;
    publish_state(TAB5_XIAOZHI_STATE_DISCONNECTED, "user requested stop");
}

static void handle_chat_event(const xiaozhi_command_t *command)
{
    switch (command->type) {
    case COMMAND_TRANSPORT_CONNECTED:
        publish_state(TAB5_XIAOZHI_STATE_CONNECTED,
                      "MCP tools registered; opening audio");
        process_open_audio_channel();
        break;
    case COMMAND_TRANSPORT_DISCONNECTED:
        ESP_LOGW(TAG, "CHAT_TRANSPORT_DISCONNECTED");
        tab5_media_voice_stop_all();
        auto_conversation_set(false);
        s_reopen_audio_after_goodbye = false;
        s_audio_channel_ready = false;
        if (tab5_xiaozhi_audio_release() == ESP_OK) {
            publish_state(TAB5_XIAOZHI_STATE_DISCONNECTED,
                          "transport disconnected");
        } else {
            publish_state(TAB5_XIAOZHI_STATE_FAILED,
                          "audio cleanup pending after disconnect");
        }
        break;
    case COMMAND_SERVER_GOODBYE: {
        const bool reopen_audio = auto_conversation_get() &&
                                  s_chat_started && s_chat_handle != 0;
        ESP_LOGI(TAG, "CHAT_SERVER_GOODBYE auto_reopen=%d", reopen_audio);
        s_audio_channel_ready = false;
        s_reopen_audio_after_goodbye = reopen_audio;
        if (reopen_audio) {
            publish_state(TAB5_XIAOZHI_STATE_AUDIO_CHANNEL_OPENING,
                          "server ended the turn; opening the next audio session");
        } else {
            auto_conversation_set(false);
            publish_state(TAB5_XIAOZHI_STATE_DISCONNECTED,
                          "server closed the audio session");
        }
        break;
    }
    case COMMAND_AUDIO_CHANNEL_CLOSED: {
        const bool reopen_audio = s_reopen_audio_after_goodbye &&
                                  auto_conversation_get() &&
                                  s_chat_started && s_chat_handle != 0;
        const bool channel_was_ready = s_audio_channel_ready;
        s_audio_channel_ready = false;
        s_reopen_audio_after_goodbye = false;
        if (reopen_audio) {
            ESP_LOGI(TAG,
                     "AUTO_AUDIO_CHANNEL_REOPEN reason=server_goodbye");
            process_open_audio_channel();
            break;
        }
        auto_conversation_set(false);
        if (tab5_xiaozhi_audio_release() != ESP_OK) {
            publish_state(TAB5_XIAOZHI_STATE_FAILED,
                          "audio cleanup pending after channel close");
        } else if (channel_was_ready && s_chat_started &&
                   tab5_xiaozhi_service_get_state() !=
                       TAB5_XIAOZHI_STATE_FAILED) {
            publish_state(TAB5_XIAOZHI_STATE_FAILED,
                          "audio channel closed");
        }
        break;
    }
    case COMMAND_AUDIO_CHANNEL_OPENED:
        process_audio_channel_opened();
        break;
    case COMMAND_TTS_STARTED:
        if (auto_conversation_get() &&
            tab5_xiaozhi_audio_is_listening()) {
            const esp_err_t capture_error =
                tab5_xiaozhi_audio_stop_capture();
            ESP_LOGI(TAG,
                     "AUTO_LISTENING_STOPPED reason=tts_started result=%s",
                     esp_err_to_name(capture_error));
            if (capture_error != ESP_OK) {
                (void)tab5_xiaozhi_audio_abort_session();
                auto_conversation_set(false);
                publish_state(TAB5_XIAOZHI_STATE_FAILED,
                              "could not stop microphone for playback");
                break;
            }
        }
        if (tab5_xiaozhi_audio_is_active()) {
            publish_state(TAB5_XIAOZHI_STATE_SPEAKING,
                          "playing Xiaozhi response");
        }
        break;
    case COMMAND_TTS_STOPPED:
        {
            const esp_err_t finish_error =
                tab5_xiaozhi_audio_finish_speaking();
            if (finish_error != ESP_OK) {
                auto_conversation_set(false);
                char detail[48];
                (void)snprintf(detail, sizeof(detail), "playback stop: %s",
                               esp_err_to_name(finish_error));
                publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
            } else {
                if (tab5_media_voice_is_active()) {
                    tab5_media_voice_apply_after_turn();
                }
                const bool music_active = tab5_media_voice_is_active();
                if (s_audio_channel_ready && s_chat_handle != 0 &&
                    !esp_xiaozhi_chat_is_audio_channel_opened(s_chat_handle)) {
                    s_audio_channel_ready = false;
                    ESP_LOGI(TAG,
                             "AUTO_LISTENING_SKIPPED reason=server_closed_audio_channel");
                } else if (s_audio_channel_ready && music_active) {
                    publish_state(
                        TAB5_XIAOZHI_STATE_AUDIO_READY,
                        "local music active; tap listen to interrupt");
                } else if (s_audio_channel_ready && auto_conversation_get()) {
                    ESP_LOGI(TAG, "AUTO_LISTENING_TRIGGER reason=tts_stopped");
                    process_start_listening();
                } else if (s_audio_channel_ready) {
                    publish_state(TAB5_XIAOZHI_STATE_AUDIO_READY,
                                  "response complete; ready to listen");
                }
            }
        }
        break;
    case COMMAND_START_LISTENING:
        process_start_listening();
        break;
    case COMMAND_STOP_LISTENING:
        process_stop_listening();
        break;
    case COMMAND_CHAT_ERROR: {
        tab5_media_voice_stop_all();
        auto_conversation_set(false);
        ESP_LOGE(TAG, "CHAT_ERROR code=%s source=%s",
                 esp_err_to_name(command->error),
                 command->detail[0] != '\0' ? command->detail : "unknown");
        const esp_err_t cleanup_error = tab5_xiaozhi_audio_release();
        s_audio_channel_ready = false;
        char detail[80];
        if (cleanup_error == ESP_OK) {
            (void)snprintf(detail, sizeof(detail), "%s (%s)",
                           esp_err_to_name(command->error),
                           command->detail[0] != '\0' ? command->detail : "chat");
        } else {
            (void)snprintf(detail, sizeof(detail), "audio cleanup: %s",
                           esp_err_to_name(cleanup_error));
        }
        publish_state(TAB5_XIAOZHI_STATE_FAILED, detail);
        break;
    }
    default:
        break;
    }
}

static void xiaozhi_worker_task(void *arg)
{
    (void)arg;
    xiaozhi_command_t command;
    for (;;) {
        if (xQueueReceive(s_command_queue, &command, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (command.type == COMMAND_CONNECT) {
            process_connect();
        } else if (command.type == COMMAND_DISCONNECT) {
            process_disconnect();
        } else if (command.type == COMMAND_START_LISTENING) {
            process_start_listening();
        } else if (command.type == COMMAND_STOP_LISTENING) {
            process_stop_listening();
        } else {
            handle_chat_event(&command);
        }
    }
}

esp_err_t tab5_xiaozhi_service_start(
    tab5_xiaozhi_state_callback_t state_callback,
    tab5_xiaozhi_brightness_callback_t brightness_callback,
    tab5_xiaozhi_volume_callback_t volume_callback,
    void *user_data,
    SemaphoreHandle_t hardware_path_mutex)
{
    if (s_service_started) {
        s_state_callback = state_callback;
        s_brightness_callback = brightness_callback;
        s_volume_callback = volume_callback;
        s_callback_user_data = user_data;
        s_hardware_path_mutex = hardware_path_mutex;
        return ESP_OK;
    }

    s_command_queue = xQueueCreate(XIAOZHI_COMMAND_QUEUE_LENGTH,
                                   sizeof(xiaozhi_command_t));
    if (s_command_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_state_callback = state_callback;
    s_brightness_callback = brightness_callback;
    s_volume_callback = volume_callback;
    s_callback_user_data = user_data;
    s_hardware_path_mutex = hardware_path_mutex;
    if (xTaskCreate(xiaozhi_worker_task, "tab5_xiaozhi",
                    XIAOZHI_WORKER_STACK_SIZE, NULL, 5, NULL) != pdPASS) {
        vQueueDelete(s_command_queue);
        s_command_queue = NULL;
        return ESP_ERR_NO_MEM;
    }

    s_service_started = true;
    return ESP_OK;
}

esp_err_t tab5_xiaozhi_service_connect(void)
{
    auto_conversation_set(true);
    const xiaozhi_command_t command = {.type = COMMAND_CONNECT};
    const esp_err_t err = enqueue_command(&command);
    if (err != ESP_OK) {
        auto_conversation_set(false);
    }
    return err;
}

esp_err_t tab5_xiaozhi_service_disconnect(void)
{
    auto_conversation_set(false);
    const xiaozhi_command_t command = {.type = COMMAND_DISCONNECT};
    return enqueue_command(&command);
}

esp_err_t tab5_xiaozhi_service_start_listening(void)
{
    const xiaozhi_command_t command = {.type = COMMAND_START_LISTENING};
    return enqueue_command(&command);
}

esp_err_t tab5_xiaozhi_service_stop_listening(void)
{
    const xiaozhi_command_t command = {.type = COMMAND_STOP_LISTENING};
    return enqueue_command(&command);
}

tab5_xiaozhi_state_t tab5_xiaozhi_service_get_state(void)
{
    tab5_xiaozhi_state_t state;
    portENTER_CRITICAL(&s_state_mux);
    state = s_state;
    portEXIT_CRITICAL(&s_state_mux);
    return state;
}
