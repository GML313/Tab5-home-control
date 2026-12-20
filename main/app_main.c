#include "audio/tab5_audio_probe.h"
#include "audio/tab5_xiaozhi_audio.h"
#include "bsp/esp-bsp.h"
#include "bsp/m5stack_tab5.h"
#include "device_control/tab5_device_control.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "input/tab5_keyboard_input.h"
#include "media/media_service.h"
#include "media/picture_preview.h"
#include "media/tab5_media_voice.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "network/tab5_media_upload.h"
#include "network/tab5_network_probe.h"
#include "power/tab5_battery_monitor.h"
#include "robot/tab5_tonybot_service.h"
#include "storage/sdcard_probe.h"
#include "storage/usb_storage.h"
#include "ui/shell.h"
#include "xiaozhi/tab5_xiaozhi_service.h"

#include <ctype.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

static const char *TAG = "TAB5_NATIVE";

#define VOICE_MUSIC_TITLE_MAX 128
/* Preserve the uploader's maximum 1280-pixel long edge in either orientation.
 * The fullscreen viewer aspect-fills and crops; pre-fitting the decode buffer
 * to 1280x720 would force it to upscale a second time. */
#define PICTURE_DECODE_MAX_WIDTH 1280
#define PICTURE_DECODE_MAX_HEIGHT 1280
#define AUDIO_DMA_HEAP_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT)
#define AUDIO_VOLUME_MIN 0
#define AUDIO_VOLUME_MAX 100
#define AUDIO_VOLUME_STEP 10

typedef enum {
    MEDIA_LOOP_OFF = 0,
    MEDIA_LOOP_SINGLE,
    MEDIA_LOOP_LIST,
} media_loop_mode_t;

static void log_audio_dma_heap(const char *stage)
{
    ESP_LOGI(TAG, "AUDIO_DMA_HEAP stage=%s free=%u largest=%u",
             stage,
             (unsigned)heap_caps_get_free_size(AUDIO_DMA_HEAP_CAPS),
             (unsigned)heap_caps_get_largest_free_block(AUDIO_DMA_HEAP_CAPS));
}

#if LV_USE_LOG
static void lvgl_log_to_esp_log(lv_log_level_t level, const char *message)
{
    esp_log_level_t esp_level = ESP_LOG_INFO;
    switch (level) {
    case LV_LOG_LEVEL_TRACE:
        esp_level = ESP_LOG_DEBUG;
        break;
    case LV_LOG_LEVEL_WARN:
        esp_level = ESP_LOG_WARN;
        break;
    case LV_LOG_LEVEL_ERROR:
        esp_level = ESP_LOG_ERROR;
        break;
    case LV_LOG_LEVEL_USER:
    case LV_LOG_LEVEL_INFO:
    default:
        esp_level = ESP_LOG_INFO;
        break;
    }
    esp_log_write(esp_level, "LVGL", "%s", message);
}
#endif

static bool s_hw_probe_started;
static bool s_network_service_requested;
static bool s_xiaozhi_service_requested;
static bool s_voice_page_active;
static portMUX_TYPE s_voice_page_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_robot_page_active;
static portMUX_TYPE s_robot_page_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_hardware_path_mutex;
static bool s_media_scan_started;
static bool s_media_playback_started;
static media_file_list_t s_media_file_list;
static media_file_list_t s_media_scan_scratch;
static tab5_ui_media_item_t s_media_ui_items[TAB5_UI_MEDIA_PAGE_SIZE];
static char s_media_ui_labels[TAB5_UI_MEDIA_PAGE_SIZE][256];
static size_t s_media_page;
static tab5_ui_module_id_t s_media_page_module;
static char s_media_play_path[MEDIA_PATH_MAX_LEN];
static media_file_type_t s_media_play_type;
static char s_current_picture_path[MEDIA_PATH_MAX_LEN];
static tab5_picture_preview_t s_picture_preview;
static lv_image_dsc_t s_picture_preview_image;
static bool s_media_sd_ready;
static bool s_media_usb_ready;
static bool s_media_scan_had_error;
static uint32_t s_storage_epoch;
static portMUX_TYPE s_media_request_mux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_storage_epoch_mux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_picture_decode_mux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_picture_decode_generation;
static bool s_picture_decode_active;
static bool s_media_stop_requested;
static media_loop_mode_t s_media_loop_mode = MEDIA_LOOP_OFF;
static portMUX_TYPE s_media_loop_mux = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t s_keyboard_input_queue;

/* Local music controlled by the Xiaozhi page. The playback task itself owns the
 * shared filesystem mutex, so pausing releases the audio path for Xiaozhi. */
static bool s_voice_music_playing;
static bool s_media_playback_voice;
static char s_voice_music_title[VOICE_MUSIC_TITLE_MAX];
static bool s_voice_pending_play;
static bool s_voice_pending_stop;
static char s_voice_pending_path[MEDIA_PATH_MAX_LEN];
static media_file_type_t s_voice_pending_type;
static char s_voice_pending_title[VOICE_MUSIC_TITLE_MAX];
static portMUX_TYPE s_voice_music_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_voice_prepare_started;
static bool s_voice_connect_requested;
static portMUX_TYPE s_voice_prepare_mux = portMUX_INITIALIZER_UNLOCKED;

#define MEDIA_SCAN_TASK_STACK 8192
#define MEDIA_PLAY_TASK_STACK 24576
#define PICTURE_DECODE_TASK_STACK 8192
#define VOICE_PREPARE_TASK_STACK 8192
#define KEYBOARD_INPUT_QUEUE_LENGTH 8

typedef struct {
    uint8_t key_code;
    uint8_t modifier;
} keyboard_input_event_t;

static void on_hardware_keyboard_input(uint8_t key_code, uint8_t modifier,
                                       void *user_data)
{
    (void)user_data;
    if (key_code == 0 || key_code == 0xFF ||
        s_keyboard_input_queue == NULL) {
        return;
    }

    const keyboard_input_event_t event = {
        .key_code = key_code,
        .modifier = modifier,
    };
    if (xQueueSend(s_keyboard_input_queue, &event, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Hardware keyboard input queue full; key event dropped");
    }
}

static void keyboard_input_task(void *arg)
{
    (void)arg;
    keyboard_input_event_t event;
    for (;;) {
        if (xQueueReceive(s_keyboard_input_queue, &event, portMAX_DELAY) !=
            pdTRUE) {
            continue;
        }
        if (bsp_display_lock(portMAX_DELAY)) {
            tab5_ui_shell_wifi_keyboard_hid_key(event.key_code,
                                               event.modifier);
            bsp_display_unlock();
        } else {
            ESP_LOGW(TAG, "Could not lock LVGL for keyboard input");
        }
    }
}

#if CONFIG_TAB5_HMI_LANG_ZH_CN
#define STATUS_NETWORK_FAILED     "网络扫描失败"
#define STATUS_XIAOZHI_READY       "请先在设置中连接 Wi-Fi"
#define STATUS_XIAOZHI_WIFI_READY  "Wi-Fi 已连接，点开始小智"
#define STATUS_XIAOZHI_BOOTSTRAP   "正在连接小智服务"
#define STATUS_XIAOZHI_ACTIVATING  "正在激活小智设备"
#define STATUS_XIAOZHI_REACTIVATING "正在重新激活小智"
#define STATUS_XIAOZHI_ALREADY_ACTIVE "小智已连接，当前自动聆听中"
#define STATUS_XIAOZHI_CONNECT_IN_PROGRESS "小智连接处理中，请稍候"
#define STATUS_XIAOZHI_CONNECTING "正在建立小智连接"
#define STATUS_XIAOZHI_CONNECTED  "小智已连接，正在打开语音通道"
#define STATUS_XIAOZHI_AUDIO_READY "小智就绪，点开始聆听"
#define STATUS_XIAOZHI_LISTENING  "自动聆听中，说完停顿后自动回复"
#define STATUS_XIAOZHI_WAITING    "语音已发送，等待小智回复"
#define STATUS_XIAOZHI_SPEAKING   "小智正在回复"
#define STATUS_XIAOZHI_DISCONNECTED "小智已断开"
#define STATUS_XIAOZHI_FAILED      "小智连接失败"
#define STATUS_VOICE_MUSIC_PLAYING_FMT "正在播放: %s"
#define STATUS_WIFI_STARTING      "Wi-Fi 启动中"
#define STATUS_WIFI_READY         "Wi-Fi 已就绪，请扫描"
#define STATUS_WIFI_SCANNING      "正在扫描 Wi-Fi"
#define STATUS_WIFI_SCAN_FAILED  "Wi-Fi 扫描失败"
#define STATUS_WIFI_CONNECTING    "正在连接 Wi-Fi"
#define STATUS_WIFI_CONNECTED    "Wi-Fi 已连接"
#define STATUS_WIFI_DISCONNECTED "Wi-Fi 已断开"
#define STATUS_WIFI_FAILED       "Wi-Fi 操作失败"
#define STATUS_AUDIO_PENDING      "点按设置运行诊断"
#define STATUS_STORAGE_PENDING    "点按设置运行诊断"
#define STATUS_ROBOT_NOT_PROBED    "机器人未探测"
#define STATUS_ROBOT_PROBING       "正在探测机器人"
#define STATUS_ROBOT_NOT_FOUND     "未发现机器人"
#define STATUS_ROBOT_WIFI_REQUIRED "请先在设置中连接 Wi-Fi"
#define STATUS_ROBOT_WAITING_WIFI  "等待 Wi-Fi 连接"
#define STATUS_ROBOT_FOUND_FMT     "机器人 %s"
#define STATUS_ROBOT_SENT_FMT      "已发送 A%d"
#define STATUS_ROBOT_SEND_FAILED   "机器人发送失败"
#define STATUS_ROBOT_SERVICE_FAILED "机器人服务启动失败"
#define STATUS_DIAGNOSTIC_PENDING "点按开始硬件诊断"
#define STATUS_AUDIO_RUNNING      "音频诊断中"
#define STATUS_STORAGE_RUNNING    "存储诊断中"
#define STATUS_AUDIO_OK           "音频成功"
#define STATUS_AUDIO_FAILED       "音频失败"
#define STATUS_STORAGE_OK         "SD卡已挂载"
#define STATUS_STORAGE_FAILED     "SD卡未就绪"
#define STATUS_TASK_FAILED        "诊断任务启动失败"
#define STATUS_MEDIA_SCANNING     "正在扫描 SD / USB"
#define STATUS_MEDIA_SOURCES_NONE "SD / USB 未就绪"
#define STATUS_MEDIA_SCAN_FAILED  "存储读取失败"
#define STATUS_USB_AVAILABLE      "USB 已连接，请点扫描"
#define STATUS_USB_REMOVED        "USB 已移除，请重新扫描"
#define STATUS_USB_FAILED         "USB 盘不可用（需 FAT）"
#define STATUS_MEDIA_PLAYING      "播放中"
#define STATUS_MEDIA_PLAY_STOPPED "PLAYBACK STOPPED"
#define STATUS_MEDIA_PLAY_DONE    "PLAYBACK FINISHED"
#define STATUS_MEDIA_PLAY_FAILED  "播放失败"
#define STATUS_PICTURE_READY      "图片浏览"
#define STATUS_PICTURE_OPENING    "正在打开图片"
#define STATUS_PICTURE_FAILED     "图片失败"
#define STATUS_MEDIA_BUSY         "MEDIA TASK RUNNING"
#else
#define STATUS_NETWORK_FAILED     "NETWORK SCAN FAILED"
#define STATUS_XIAOZHI_READY       "CONNECT WI-FI IN SETTINGS"
#define STATUS_XIAOZHI_WIFI_READY  "WI-FI READY; TAP CONNECT"
#define STATUS_XIAOZHI_BOOTSTRAP   "CONNECTING TO XIAOZHI SERVICE"
#define STATUS_XIAOZHI_ACTIVATING  "ACTIVATING XIAOZHI DEVICE"
#define STATUS_XIAOZHI_REACTIVATING "REACTIVATING XIAOZHI"
#define STATUS_XIAOZHI_ALREADY_ACTIVE "XIAOZHI ONLINE; AUTO-LISTENING"
#define STATUS_XIAOZHI_CONNECT_IN_PROGRESS "XIAOZHI CONNECTION IN PROGRESS"
#define STATUS_XIAOZHI_CONNECTING "STARTING XIAOZHI TRANSPORT"
#define STATUS_XIAOZHI_CONNECTED  "XIAOZHI CONNECTED; OPENING AUDIO"
#define STATUS_XIAOZHI_AUDIO_READY "XIAOZHI READY; START LISTENING"
#define STATUS_XIAOZHI_LISTENING  "AUTO-LISTENING; PAUSE TO SEND"
#define STATUS_XIAOZHI_WAITING    "AUDIO SENT; WAITING FOR REPLY"
#define STATUS_XIAOZHI_SPEAKING   "XIAOZHI IS SPEAKING"
#define STATUS_XIAOZHI_DISCONNECTED "XIAOZHI DISCONNECTED"
#define STATUS_XIAOZHI_FAILED      "XIAOZHI CONNECTION FAILED"
#define STATUS_VOICE_MUSIC_PLAYING_FMT "PLAYING: %s"
#define STATUS_WIFI_STARTING      "STARTING WI-FI"
#define STATUS_WIFI_READY         "WI-FI READY - TAP SCAN"
#define STATUS_WIFI_SCANNING      "SCANNING WI-FI"
#define STATUS_WIFI_SCAN_FAILED  "WI-FI SCAN FAILED"
#define STATUS_WIFI_CONNECTING    "CONNECTING TO WI-FI"
#define STATUS_WIFI_CONNECTED    "WI-FI CONNECTED"
#define STATUS_WIFI_DISCONNECTED "WI-FI DISCONNECTED"
#define STATUS_WIFI_FAILED       "WI-FI OPERATION FAILED"
#define STATUS_AUDIO_PENDING      "TAP SETTINGS TO TEST"
#define STATUS_STORAGE_PENDING    "TAP SETTINGS TO TEST"
#define STATUS_ROBOT_NOT_PROBED    "ROBOT NOT PROBED"
#define STATUS_ROBOT_PROBING       "PROBING ROBOT"
#define STATUS_ROBOT_NOT_FOUND     "ROBOT NOT FOUND"
#define STATUS_ROBOT_WIFI_REQUIRED "CONNECT WI-FI IN SETTINGS"
#define STATUS_ROBOT_WAITING_WIFI  "WAITING FOR WI-FI"
#define STATUS_ROBOT_FOUND_FMT     "ROBOT %s"
#define STATUS_ROBOT_SENT_FMT      "SENT A%d"
#define STATUS_ROBOT_SEND_FAILED   "ROBOT SEND FAILED"
#define STATUS_ROBOT_SERVICE_FAILED "ROBOT SERVICE START FAILED"
#define STATUS_DIAGNOSTIC_PENDING "TAP TO START DIAGNOSTICS"
#define STATUS_AUDIO_RUNNING      "AUDIO DIAGNOSTIC RUNNING"
#define STATUS_STORAGE_RUNNING    "STORAGE DIAGNOSTIC RUNNING"
#define STATUS_AUDIO_OK           "AUDIO OK"
#define STATUS_AUDIO_FAILED       "AUDIO FAILED"
#define STATUS_STORAGE_OK         "SD CARD MOUNTED"
#define STATUS_STORAGE_FAILED     "SD CARD NOT READY"
#define STATUS_TASK_FAILED        "FAILED TO START DIAGNOSTICS"
#define STATUS_MEDIA_SCANNING     "SCANNING SD CARD"
#define STATUS_MEDIA_PLAYING      "PLAYING"
#define STATUS_MEDIA_PLAY_STOPPED "PLAYBACK STOPPED"
#define STATUS_MEDIA_PLAY_DONE    "PLAYBACK FINISHED"
#define STATUS_MEDIA_PLAY_FAILED  "PLAYBACK FAILED"
#define STATUS_PICTURE_READY      "PICTURE PREVIEW"
#define STATUS_PICTURE_OPENING    "OPENING PICTURE"
#define STATUS_PICTURE_FAILED     "JPEG OPEN FAILED"
#define STATUS_MEDIA_BUSY         "MEDIA TASK RUNNING"
#define STATUS_MEDIA_SOURCES_NONE "NO SD / USB MEDIA"
#define STATUS_MEDIA_SCAN_FAILED  "STORAGE READ FAILED"
#define STATUS_USB_AVAILABLE      "USB READY - TAP SCAN"
#define STATUS_USB_REMOVED        "USB REMOVED - RESCAN"
#define STATUS_USB_FAILED         "USB DRIVE UNAVAILABLE"
#endif

static esp_err_t request_voice_connect(void);

static void set_module_status(tab5_ui_module_id_t module, const char *text)
{
    if (bsp_display_lock(portMAX_DELAY)) {
        tab5_ui_shell_set_module_status(module, text);
        bsp_display_unlock();
    }
}

static bool voice_music_snapshot_title(char *out, size_t out_size)
{
    bool playing;
    portENTER_CRITICAL(&s_voice_music_mux);
    playing = s_voice_music_playing;
    if (playing && out != NULL && out_size > 0) {
        (void)snprintf(out, out_size, "%s", s_voice_music_title);
    }
    portEXIT_CRITICAL(&s_voice_music_mux);
    return playing && out != NULL && out_size > 0;
}

static bool xiaozhi_state_owns_voice_status(tab5_xiaozhi_state_t state)
{
    return state == TAB5_XIAOZHI_STATE_BOOTSTRAPPING ||
           state == TAB5_XIAOZHI_STATE_ACTIVATING ||
           state == TAB5_XIAOZHI_STATE_ACTIVATION_PENDING ||
           state == TAB5_XIAOZHI_STATE_CONNECTING ||
           state == TAB5_XIAOZHI_STATE_CONNECTED ||
           state == TAB5_XIAOZHI_STATE_AUDIO_CHANNEL_OPENING ||
           state == TAB5_XIAOZHI_STATE_AUDIO_READY ||
           state == TAB5_XIAOZHI_STATE_LISTENING ||
           state == TAB5_XIAOZHI_STATE_WAITING_FOR_REPLY ||
           state == TAB5_XIAOZHI_STATE_SPEAKING;
}

static bool xiaozhi_state_is_active(tab5_xiaozhi_state_t state)
{
    return state == TAB5_XIAOZHI_STATE_AUDIO_READY ||
           state == TAB5_XIAOZHI_STATE_LISTENING ||
           state == TAB5_XIAOZHI_STATE_WAITING_FOR_REPLY ||
           state == TAB5_XIAOZHI_STATE_SPEAKING;
}

static bool xiaozhi_state_is_connecting(tab5_xiaozhi_state_t state)
{
    return state == TAB5_XIAOZHI_STATE_BOOTSTRAPPING ||
           state == TAB5_XIAOZHI_STATE_ACTIVATING ||
           state == TAB5_XIAOZHI_STATE_CONNECTING ||
           state == TAB5_XIAOZHI_STATE_CONNECTED ||
           state == TAB5_XIAOZHI_STATE_AUDIO_CHANNEL_OPENING;
}

static void voice_page_set_active(bool active)
{
    portENTER_CRITICAL(&s_voice_page_mux);
    s_voice_page_active = active;
    portEXIT_CRITICAL(&s_voice_page_mux);
}

static bool voice_page_is_active(void)
{
    bool active;
    portENTER_CRITICAL(&s_voice_page_mux);
    active = s_voice_page_active;
    portEXIT_CRITICAL(&s_voice_page_mux);
    return active;
}

static void robot_page_set_active(bool active)
{
    portENTER_CRITICAL(&s_robot_page_mux);
    s_robot_page_active = active;
    portEXIT_CRITICAL(&s_robot_page_mux);
}

static bool robot_page_is_active(void)
{
    bool active;
    portENTER_CRITICAL(&s_robot_page_mux);
    active = s_robot_page_active;
    portEXIT_CRITICAL(&s_robot_page_mux);
    return active;
}

static const char *xiaozhi_status_text(tab5_xiaozhi_state_t state,
                                       const char *detail)
{
    if ((state == TAB5_XIAOZHI_STATE_ACTIVATION_PENDING ||
         state == TAB5_XIAOZHI_STATE_FAILED) &&
        detail != NULL && detail[0] != '\0') {
        /* Details are short service codes; chat text is never passed here. */
        return detail;
    }

    switch (state) {
    case TAB5_XIAOZHI_STATE_IDLE:
    case TAB5_XIAOZHI_STATE_WAITING_WIFI:
        return STATUS_XIAOZHI_READY;
    case TAB5_XIAOZHI_STATE_BOOTSTRAPPING:
        return STATUS_XIAOZHI_BOOTSTRAP;
    case TAB5_XIAOZHI_STATE_ACTIVATING:
    case TAB5_XIAOZHI_STATE_ACTIVATION_PENDING:
        return STATUS_XIAOZHI_ACTIVATING;
    case TAB5_XIAOZHI_STATE_CONNECTING:
        return STATUS_XIAOZHI_CONNECTING;
    case TAB5_XIAOZHI_STATE_CONNECTED:
        return STATUS_XIAOZHI_CONNECTED;
    case TAB5_XIAOZHI_STATE_AUDIO_CHANNEL_OPENING:
        return STATUS_XIAOZHI_CONNECTED;
    case TAB5_XIAOZHI_STATE_AUDIO_READY:
        return STATUS_XIAOZHI_AUDIO_READY;
    case TAB5_XIAOZHI_STATE_LISTENING:
        return STATUS_XIAOZHI_LISTENING;
    case TAB5_XIAOZHI_STATE_WAITING_FOR_REPLY:
        return STATUS_XIAOZHI_WAITING;
    case TAB5_XIAOZHI_STATE_SPEAKING:
        return STATUS_XIAOZHI_SPEAKING;
    case TAB5_XIAOZHI_STATE_DISCONNECTED:
        return STATUS_XIAOZHI_DISCONNECTED;
    case TAB5_XIAOZHI_STATE_FAILED:
        return STATUS_XIAOZHI_FAILED;
    default:
        return STATUS_XIAOZHI_READY;
    }
}

static void on_xiaozhi_state_changed(tab5_xiaozhi_state_t state,
                                     const char *detail, void *user_data)
{
    (void)user_data;
    if (state == TAB5_XIAOZHI_STATE_AUDIO_READY) {
        char title[VOICE_MUSIC_TITLE_MAX];
        if (voice_music_snapshot_title(title, sizeof(title))) {
            char status[VOICE_MUSIC_TITLE_MAX + 32];
            (void)snprintf(status, sizeof(status),
                           STATUS_VOICE_MUSIC_PLAYING_FMT, title);
            set_module_status(TAB5_UI_MODULE_VOICE_ASSISTANT, status);
            return;
        }
    }
    set_module_status(TAB5_UI_MODULE_VOICE_ASSISTANT,
                      xiaozhi_status_text(state, detail));
}

static void on_xiaozhi_brightness_changed(int percent, void *user_data)
{
    (void)user_data;
    if (bsp_display_lock(portMAX_DELAY)) {
        tab5_ui_shell_set_display_brightness(percent);
        bsp_display_unlock();
    }
}

static void on_xiaozhi_volume_changed(int percent, void *user_data)
{
    (void)user_data;
    if (bsp_display_lock(portMAX_DELAY)) {
        tab5_ui_shell_set_audio_volume(percent);
        bsp_display_unlock();
    }
}

static void hardware_probe_task(void *arg)
{
    (void)arg;

    (void)xSemaphoreTake(s_hardware_path_mutex, portMAX_DELAY);
    ESP_LOGI(TAG, "HARDWARE_DIAGNOSTICS_STARTED");
    set_module_status(TAB5_UI_MODULE_SETTINGS, STATUS_AUDIO_RUNNING);
    const esp_err_t audio_result = tab5_audio_probe_run_once();

    set_module_status(TAB5_UI_MODULE_SETTINGS, STATUS_STORAGE_RUNNING);
    const esp_err_t storage_result = storage_sdcard_probe_mount();
    xSemaphoreGive(s_hardware_path_mutex);

    set_module_status(TAB5_UI_MODULE_PICTURES,
                      storage_result == ESP_OK ? STATUS_STORAGE_OK : STATUS_STORAGE_FAILED);

    if (bsp_display_lock(portMAX_DELAY)) {
#if CONFIG_TAB5_HMI_LANG_ZH_CN
        if (audio_result == ESP_OK && storage_result == ESP_OK) {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                            "音频成功，SD卡已挂载");
        } else if (audio_result == ESP_OK) {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                            "音频成功，SD卡未就绪");
        } else if (storage_result == ESP_OK) {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                            "音频失败，SD卡已挂载");
        } else {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                            "音频失败，SD卡未就绪");
        }
#else
        if (audio_result == ESP_OK && storage_result == ESP_OK) {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                            "AUDIO OK, SD CARD MOUNTED");
        } else if (audio_result == ESP_OK) {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                            "AUDIO OK, SD CARD NOT READY");
        } else if (storage_result == ESP_OK) {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                            "AUDIO FAILED, SD CARD MOUNTED");
        } else {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                            "AUDIO AND STORAGE FAILED");
        }
#endif
        s_hw_probe_started = false;
        bsp_display_unlock();
    } else {
        s_hw_probe_started = false;
    }

    ESP_LOGI(TAG, "HARDWARE_DIAGNOSTICS_FINISHED audio=%s storage=%s",
             esp_err_to_name(audio_result), esp_err_to_name(storage_result));
    vTaskDelete(NULL);
}

static const char *module_name(tab5_ui_module_id_t module)
{
    switch (module) {
    case TAB5_UI_MODULE_VOICE_ASSISTANT:
        return "voice_assistant";
    case TAB5_UI_MODULE_MUSIC:
        return "music";
    case TAB5_UI_MODULE_PICTURES:
        return "pictures";
    case TAB5_UI_MODULE_DEVICE_CONTROL:
        return "device_control";
    case TAB5_UI_MODULE_SETTINGS:
        return "settings";
    default:
        return "unknown";
    }
}

static bool queue_hardware_probe(void)
{
    if (s_hw_probe_started) {
        return false;
    }
    if (s_hardware_path_mutex == NULL) {
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                        STATUS_TASK_FAILED);
        ESP_LOGE(TAG, "Hardware path mutex is unavailable");
        return false;
    }

    s_hw_probe_started = true;
    tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                    STATUS_AUDIO_RUNNING);
    if (xTaskCreate(hardware_probe_task, "tab5_hw_probe", 6144,
                    NULL, 5, NULL) != pdPASS) {
        s_hw_probe_started = false;
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                        STATUS_TASK_FAILED);
        ESP_LOGE(TAG, "Could not create hardware diagnostics task");
        return false;
    }

    ESP_LOGI(TAG, "HARDWARE_DIAGNOSTICS_QUEUED");
    return true;
}

static void network_service_event(const tab5_network_event_t *event,
                                  void *context)
{
    (void)context;
    if (event == NULL) {
        return;
    }

    char status[96];
    char upload_url[128] = {0};
    bool upload_update = false;
    const char *voice_status = NULL;
    bool update_access_points = false;
    bool clear_access_points = false;
    tab5_network_access_point_t access_points[TAB5_NETWORK_MAX_ACCESS_POINTS];
    tab5_ui_wifi_access_point_t ui_access_points[TAB5_NETWORK_MAX_ACCESS_POINTS];
    size_t access_point_count = 0;
    bool truncated = false;

    switch (event->type) {
    case TAB5_NETWORK_EVENT_SERVICE_READY:
        (void)snprintf(status, sizeof(status), "%s", STATUS_WIFI_READY);
        voice_status = STATUS_WIFI_READY;
        break;
    case TAB5_NETWORK_EVENT_SERVICE_FAILED:
        (void)snprintf(status, sizeof(status), "%s", STATUS_WIFI_FAILED);
        voice_status = STATUS_NETWORK_FAILED;
        break;
    case TAB5_NETWORK_EVENT_SCAN_COMPLETE: {
        const esp_err_t result = tab5_network_get_access_points(
            access_points, TAB5_NETWORK_MAX_ACCESS_POINTS,
            &access_point_count, &truncated);
        if (result == ESP_OK) {
            for (size_t i = 0; i < access_point_count; ++i) {
                ui_access_points[i].ssid = access_points[i].ssid;
                ui_access_points[i].rssi = access_points[i].rssi;
                ui_access_points[i].secured = access_points[i].secured;
            }
            update_access_points = true;
        } else {
            clear_access_points = true;
            ESP_LOGW(TAG, "Could not read Wi-Fi scan results: %s",
                     esp_err_to_name(result));
        }
#if CONFIG_TAB5_HMI_LANG_ZH_CN
        (void)snprintf(status, sizeof(status), "扫描完成：%u 个网络%s",
                       (unsigned)access_point_count,
                       truncated ? "（列表已截断）" : "");
#else
        (void)snprintf(status, sizeof(status), "SCAN COMPLETE: %u NETWORKS%s",
                       (unsigned)access_point_count,
                       truncated ? " (LIST TRUNCATED)" : "");
#endif
        voice_status = status;
        break;
    }
    case TAB5_NETWORK_EVENT_CONNECTING:
#if CONFIG_TAB5_HMI_LANG_ZH_CN
        (void)snprintf(status, sizeof(status), "正在连接：%.32s", event->ssid);
#else
        (void)snprintf(status, sizeof(status), "CONNECTING: %.32s", event->ssid);
#endif
        voice_status = STATUS_WIFI_CONNECTING;
        break;
    case TAB5_NETWORK_EVENT_GOT_IP:
#if CONFIG_TAB5_HMI_LANG_ZH_CN
        (void)snprintf(status, sizeof(status), "已连接：%.32s%s", event->ssid,
                       event->storage_error == ESP_OK ? "" : "（保存失败）");
#else
        (void)snprintf(status, sizeof(status), "CONNECTED: %.32s%s", event->ssid,
                       event->storage_error == ESP_OK ? "" : " (SAVE FAILED)");
#endif
        voice_status = status;
        break;
    case TAB5_NETWORK_EVENT_DISCONNECTED:
        (void)snprintf(status, sizeof(status), "%s", STATUS_WIFI_DISCONNECTED);
        voice_status = STATUS_WIFI_DISCONNECTED;
        break;
    case TAB5_NETWORK_EVENT_CONNECT_FAILED:
#if CONFIG_TAB5_HMI_LANG_ZH_CN
        (void)snprintf(status, sizeof(status), "连接失败（原因 %ld）",
                       (long)event->disconnect_reason);
#else
        (void)snprintf(status, sizeof(status), "CONNECTION FAILED (%ld)",
                       (long)event->disconnect_reason);
#endif
        voice_status = STATUS_NETWORK_FAILED;
        break;
    case TAB5_NETWORK_EVENT_OPERATION_FAILED:
        if (event->operation == TAB5_NETWORK_OPERATION_SCAN) {
            (void)snprintf(status, sizeof(status), "%s", STATUS_WIFI_SCAN_FAILED);
            clear_access_points = true;
        } else {
            (void)snprintf(status, sizeof(status), "%s", STATUS_WIFI_FAILED);
        }
        voice_status = status;
        ESP_LOGW(TAG, "Wi-Fi operation %d failed: %s",
                 (int)event->operation, esp_err_to_name(event->error));
        break;
    case TAB5_NETWORK_EVENT_CREDENTIALS_SAVED:
#if CONFIG_TAB5_HMI_LANG_ZH_CN
        (void)snprintf(status, sizeof(status), "网络已保存到设备");
#else
        (void)snprintf(status, sizeof(status), "WI-FI CREDENTIALS SAVED");
#endif
        voice_status = STATUS_WIFI_CONNECTED;
        break;
    case TAB5_NETWORK_EVENT_CREDENTIALS_SAVE_FAILED:
#if CONFIG_TAB5_HMI_LANG_ZH_CN
        (void)snprintf(status, sizeof(status), "连接成功，但保存网络失败");
#else
        (void)snprintf(status, sizeof(status), "CONNECTED, CREDENTIAL SAVE FAILED");
#endif
        voice_status = STATUS_WIFI_CONNECTED;
        break;
    case TAB5_NETWORK_EVENT_CREDENTIALS_CLEARED:
#if CONFIG_TAB5_HMI_LANG_ZH_CN
        (void)snprintf(status, sizeof(status), "已清除保存的网络");
#else
        (void)snprintf(status, sizeof(status), "SAVED NETWORK CLEARED");
#endif
        break;
    default:
        return;
    }

    if (event->type == TAB5_NETWORK_EVENT_GOT_IP) {
        char ipv4[16] = {0};
        if (esp_ip4addr_ntoa(&event->ip_info.ip, ipv4, sizeof(ipv4)) != NULL) {
            upload_update = true;
            const esp_err_t upload_err = tab5_media_upload_service_start(
                ipv4, s_hardware_path_mutex);
            if (upload_err == ESP_OK) {
                (void)snprintf(upload_url, sizeof(upload_url), "%s",
                               tab5_media_upload_service_url());
            } else {
                ESP_LOGW(TAG, "Upload service startup failed: %s",
                         esp_err_to_name(upload_err));
            }
        }
    } else if (event->type == TAB5_NETWORK_EVENT_DISCONNECTED ||
               event->type == TAB5_NETWORK_EVENT_CONNECT_FAILED ||
               event->type == TAB5_NETWORK_EVENT_SERVICE_FAILED) {
        upload_update = true;
    }

    if (bsp_display_lock(portMAX_DELAY)) {
        if (event->type == TAB5_NETWORK_EVENT_GOT_IP) {
            tab5_ui_shell_clear_wifi_password();
        }
        if (upload_update) {
            tab5_ui_shell_set_upload_address(
                upload_url[0] != '\0' ? upload_url : NULL);
        }
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS, status);
        const tab5_xiaozhi_state_t xiaozhi_state =
            tab5_xiaozhi_service_get_state();
        if (voice_status != NULL &&
            !xiaozhi_state_owns_voice_status(xiaozhi_state) &&
            xiaozhi_state != TAB5_XIAOZHI_STATE_FAILED) {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_VOICE_ASSISTANT,
                                            voice_status);
        }
        if (update_access_points) {
            tab5_ui_shell_set_wifi_access_points(
                ui_access_points, access_point_count, truncated);
        } else if (clear_access_points) {
            tab5_ui_shell_set_wifi_access_points(NULL, 0, false);
        }
        bsp_display_unlock();
    }

    ESP_LOGI(TAG, "WIFI_SERVICE_EVENT type=%d operation=%d error=%s",
             (int)event->type, (int)event->operation,
             esp_err_to_name(event->error));

    if (event->type == TAB5_NETWORK_EVENT_GOT_IP &&
        voice_page_is_active() && s_xiaozhi_service_requested &&
        tab5_xiaozhi_service_get_state() ==
            TAB5_XIAOZHI_STATE_WAITING_WIFI) {
        ESP_LOGI(TAG, "XIAOZHI_AUTO_CONNECT reason=wifi_ready");
        const esp_err_t err = tab5_xiaozhi_service_connect();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Xiaozhi auto-connect queue failed: %s",
                     esp_err_to_name(err));
        }
    }

    if (robot_page_is_active()) {
        if (event->type == TAB5_NETWORK_EVENT_GOT_IP) {
            ESP_LOGI(TAG, "ROBOT_AUTO_PROBE reason=wifi_ready");
            set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                              STATUS_ROBOT_PROBING);
            const esp_err_t probe_err = tab5_tonybot_probe_async();
            if (probe_err != ESP_OK) {
                set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                                  STATUS_ROBOT_SEND_FAILED);
                ESP_LOGW(TAG, "Robot auto-probe queue failed: %s",
                         esp_err_to_name(probe_err));
            }
        } else if (event->type == TAB5_NETWORK_EVENT_SERVICE_READY ||
                   event->type == TAB5_NETWORK_EVENT_DISCONNECTED ||
                   event->type == TAB5_NETWORK_EVENT_CONNECT_FAILED ||
                   event->type == TAB5_NETWORK_EVENT_SERVICE_FAILED) {
            set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                              STATUS_ROBOT_WIFI_REQUIRED);
        }
    }
}

static esp_err_t ensure_network_service_started(void)
{
    if (s_network_service_requested) {
        return ESP_OK;
    }

    s_network_service_requested = true;
    const esp_err_t err = tab5_network_service_start(network_service_event,
                                                    NULL);
    if (err != ESP_OK) {
        s_network_service_requested = false;
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                        STATUS_WIFI_FAILED);
        ESP_LOGE(TAG, "Could not start Wi-Fi service: %s",
                 esp_err_to_name(err));
        return err;
    }

    switch (tab5_network_service_get_state()) {
    case TAB5_NETWORK_STATE_READY:
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                        STATUS_WIFI_READY);
        break;
    case TAB5_NETWORK_STATE_CONNECTED:
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                        STATUS_WIFI_CONNECTED);
        break;
    case TAB5_NETWORK_STATE_FAILED:
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                        STATUS_WIFI_FAILED);
        break;
    default:
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                        STATUS_WIFI_STARTING);
        break;
    }
    return ESP_OK;
}

static void on_wifi_action(tab5_ui_wifi_action_t action, const char *ssid,
                           const char *password, bool remember_credentials,
                           void *user_data)
{
    (void)user_data;
    if (action == TAB5_UI_WIFI_ACTION_DIAGNOSTICS) {
        (void)queue_hardware_probe();
        return;
    }

    if (ensure_network_service_started() != ESP_OK) {
        return;
    }

    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
    switch (action) {
    case TAB5_UI_WIFI_ACTION_SCAN:
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                        STATUS_WIFI_SCANNING);
        err = tab5_network_scan();
        break;
    case TAB5_UI_WIFI_ACTION_CONNECT:
        err = tab5_network_connect(ssid, password, remember_credentials);
        if (err == ESP_OK) {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                            STATUS_WIFI_CONNECTING);
        }
        break;
    case TAB5_UI_WIFI_ACTION_DISCONNECT:
        err = tab5_network_disconnect();
        if (err == ESP_OK) {
#if CONFIG_TAB5_HMI_LANG_ZH_CN
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                            "正在断开 Wi-Fi");
#else
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                            "DISCONNECTING WI-FI");
#endif
        }
        break;
    case TAB5_UI_WIFI_ACTION_CONNECT_SAVED:
        err = tab5_network_connect_saved();
        if (err == ESP_OK) {
#if CONFIG_TAB5_HMI_LANG_ZH_CN
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                            "正在读取已保存网络");
#else
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                            "LOADING SAVED WI-FI");
#endif
        }
        break;
    case TAB5_UI_WIFI_ACTION_CLEAR_SAVED:
        err = tab5_network_clear_saved_credentials();
        break;
    case TAB5_UI_WIFI_ACTION_DIAGNOSTICS:
        break;
    }

    if (err != ESP_OK) {
        tab5_ui_shell_set_module_status(
            TAB5_UI_MODULE_SETTINGS,
            action == TAB5_UI_WIFI_ACTION_SCAN ? STATUS_WIFI_SCAN_FAILED
                                               : STATUS_WIFI_FAILED);
        ESP_LOGW(TAG, "Wi-Fi UI action %d could not be queued: %s",
                 (int)action, esp_err_to_name(err));
    }
}

static esp_err_t ensure_xiaozhi_service_started(void)
{
    if (s_xiaozhi_service_requested) {
        return ESP_OK;
    }

    const esp_err_t err = tab5_xiaozhi_service_start(
        on_xiaozhi_state_changed, on_xiaozhi_brightness_changed,
        on_xiaozhi_volume_changed, NULL, s_hardware_path_mutex);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Could not start Xiaozhi service: %s",
                 esp_err_to_name(err));
        return err;
    }

    s_xiaozhi_service_requested = true;
    ESP_LOGI(TAG, "XIAOZHI_SERVICE_STARTED");
    return ESP_OK;
}

static void on_voice_action(tab5_ui_voice_action_t action, void *user_data)
{
    (void)user_data;
    if (ensure_xiaozhi_service_started() != ESP_OK) {
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_VOICE_ASSISTANT,
                                        STATUS_XIAOZHI_FAILED);
        return;
    }

    esp_err_t err;
    if (action == TAB5_UI_VOICE_ACTION_REACTIVATE) {
        const tab5_xiaozhi_state_t state =
            tab5_xiaozhi_service_get_state();
        if (xiaozhi_state_is_active(state)) {
            ESP_LOGI(TAG,
                     "XIAOZHI_PAGE_ACTION action=reactivate result=already_active state=%d",
                     (int)state);
            tab5_ui_shell_set_module_status(
                TAB5_UI_MODULE_VOICE_ASSISTANT,
                STATUS_XIAOZHI_ALREADY_ACTIVE);
            return;
        }
        if (xiaozhi_state_is_connecting(state)) {
            ESP_LOGI(TAG,
                     "XIAOZHI_PAGE_ACTION action=reactivate result=in_progress state=%d",
                     (int)state);
            tab5_ui_shell_set_module_status(
                TAB5_UI_MODULE_VOICE_ASSISTANT,
                STATUS_XIAOZHI_CONNECT_IN_PROGRESS);
            return;
        }
        if (ensure_network_service_started() != ESP_OK) {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_VOICE_ASSISTANT,
                                            STATUS_XIAOZHI_FAILED);
            return;
        }
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_VOICE_ASSISTANT,
                                        STATUS_XIAOZHI_REACTIVATING);
        ESP_LOGI(TAG,
                 "XIAOZHI_PAGE_ACTION action=reactivate result=queue state=%d",
                 (int)state);
        err = request_voice_connect();
    } else if (action == TAB5_UI_VOICE_ACTION_START_LISTENING) {
        err = tab5_xiaozhi_service_start_listening();
    } else {
        err = tab5_xiaozhi_service_stop_listening();
    }

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not queue Xiaozhi action: %s",
                 esp_err_to_name(err));
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_VOICE_ASSISTANT,
                                        STATUS_XIAOZHI_FAILED);
    }
}

static void on_display_brightness_changed(int percent, void *user_data)
{
    (void)user_data;
    const esp_err_t err = tab5_device_control_set_brightness(percent);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not set display brightness: %s",
                 esp_err_to_name(err));
    }
}

static void robot_service_event(const tab5_tonybot_event_t *event,
                                void *user_data)
{
    (void)user_data;
    if (event == NULL) {
        return;
    }

    char status[128];
    switch (event->type) {
    case TAB5_TONYBOT_EVENT_PROBE_DONE:
        if (event->error == ESP_ERR_INVALID_STATE) {
            set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                              STATUS_ROBOT_WIFI_REQUIRED);
        } else if (event->error != ESP_OK) {
            set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                              STATUS_ROBOT_SEND_FAILED);
        } else if (event->found) {
            (void)snprintf(status, sizeof(status), STATUS_ROBOT_FOUND_FMT,
                           event->robot_ip);
            set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL, status);
        } else {
            set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                              STATUS_ROBOT_NOT_FOUND);
        }
        break;
    case TAB5_TONYBOT_EVENT_ACTION_SENT:
        (void)snprintf(status, sizeof(status), STATUS_ROBOT_SENT_FMT,
                       event->action_id);
        set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL, status);
        ESP_LOGI(TAG, "ROBOT_UI_ACTION action=%d result=sent",
                 event->action_id);
        break;
    case TAB5_TONYBOT_EVENT_ACTION_FAILED:
        set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                          event->error == ESP_ERR_INVALID_STATE
                              ? STATUS_ROBOT_WIFI_REQUIRED
                              : STATUS_ROBOT_SEND_FAILED);
        ESP_LOGW(TAG, "ROBOT_UI_ACTION action=%d result=failed error=%s",
                 event->action_id, esp_err_to_name(event->error));
        break;
    default:
        break;
    }
}

static void on_robot_action(tab5_ui_robot_action_t action, int action_id,
                            void *user_data)
{
    (void)user_data;
    if (action == TAB5_UI_ROBOT_ACTION_PROBE) {
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                                        STATUS_ROBOT_PROBING);
        const esp_err_t err = tab5_tonybot_probe_async();
        if (err != ESP_OK) {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                                            STATUS_ROBOT_SEND_FAILED);
            ESP_LOGW(TAG, "Could not queue robot probe: %s",
                     esp_err_to_name(err));
        }
        return;
    }

    const esp_err_t err = tab5_tonybot_send_action_async(action_id);
    if (err != ESP_OK) {
        tab5_ui_shell_set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                                        STATUS_ROBOT_SEND_FAILED);
        ESP_LOGW(TAG, "Could not queue robot action %d: %s", action_id,
                 esp_err_to_name(err));
    }
}

static uint32_t storage_epoch_get(void)
{
    uint32_t epoch;
    taskENTER_CRITICAL(&s_storage_epoch_mux);
    epoch = s_storage_epoch;
    taskEXIT_CRITICAL(&s_storage_epoch_mux);
    return epoch;
}

static void storage_epoch_advance(void)
{
    taskENTER_CRITICAL(&s_storage_epoch_mux);
    ++s_storage_epoch;
    taskEXIT_CRITICAL(&s_storage_epoch_mux);
}

static bool path_is_under_mount(const char *path, const char *mount)
{
    if (path == NULL || mount == NULL) {
        return false;
    }
    const size_t mount_length = strlen(mount);
    return strncmp(path, mount, mount_length) == 0 &&
           (path[mount_length] == '\0' || path[mount_length] == '/');
}

static size_t utf8_prefix_length(const char *text, size_t max_bytes)
{
    if (text == NULL) {
        return 0;
    }
    const size_t length = strlen(text);
    if (length <= max_bytes) {
        return length;
    }
    size_t cut = max_bytes;
    while (cut > 0 && ((unsigned char)text[cut] & 0xC0U) == 0x80U) {
        --cut;
    }
    return cut;
}

static bool media_entry_matches_module(const media_file_entry_t *entry,
                                       tab5_ui_module_id_t module)
{
    if (entry == NULL) {
        return false;
    }
    return module == TAB5_UI_MODULE_MUSIC
               ? media_file_type_is_audio(entry->type)
               : entry->type == MEDIA_FILE_TYPE_JPEG;
}

static esp_err_t append_media_scan_results(const media_file_list_t *source)
{
    if (source == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    for (size_t i = 0; i < source->count; ++i) {
        const esp_err_t append_err =
            media_file_list_append(&s_media_file_list, &source->entries[i]);
        if (append_err != ESP_OK) {
            s_media_file_list.truncated = true;
            return append_err;
        }
    }
    if (source->truncated) {
        s_media_file_list.truncated = true;
    }
    return ESP_OK;
}

/* Called while holding the shared filesystem mutex. A missing card does not
 * prevent the other medium from being scanned. */
static esp_err_t scan_media_sources(void)
{
    media_file_list_clear(&s_media_file_list);
    s_media_sd_ready = false;
    s_media_usb_ready = false;
    s_media_scan_had_error = false;
    bool any_scan_succeeded = false;
    bool any_scan_ready = false;
    esp_err_t last_scan_error = ESP_ERR_NOT_FOUND;

    esp_err_t sd_mount_result = ESP_ERR_NOT_FOUND;
    if (bsp_sdcard_get_handle() != NULL) {
        sd_mount_result = ESP_OK;
    } else {
        sd_mount_result = storage_sdcard_probe_mount();
    }
    if (sd_mount_result == ESP_OK && bsp_sdcard_get_handle() != NULL) {
        s_media_sd_ready = true;
        any_scan_ready = true;
        const esp_err_t scan_result = media_browser_scan_directory(
            storage_sdcard_mount_path(), &s_media_scan_scratch);
        const esp_err_t append_result =
            append_media_scan_results(&s_media_scan_scratch);
        if (append_result == ESP_ERR_NO_MEM) {
            s_media_scan_had_error = true;
            ESP_LOGW(TAG, "SD media catalog could not grow: %s",
                     esp_err_to_name(append_result));
        }
        if (scan_result == ESP_OK) {
            any_scan_succeeded = true;
        } else {
            s_media_scan_had_error = true;
            last_scan_error = scan_result;
            ESP_LOGW(TAG, "SD media scan failed: %s",
                     esp_err_to_name(scan_result));
        }
    }

    s_media_usb_ready = storage_usb_msc_is_mounted();
    if (s_media_usb_ready) {
        any_scan_ready = true;
        const esp_err_t scan_result = media_browser_scan_directory(
            STORAGE_USB_MOUNT_POINT, &s_media_scan_scratch);
        const esp_err_t append_result =
            append_media_scan_results(&s_media_scan_scratch);
        if (append_result == ESP_ERR_NO_MEM) {
            s_media_scan_had_error = true;
            ESP_LOGW(TAG, "USB media catalog could not grow: %s",
                     esp_err_to_name(append_result));
        }
        if (scan_result == ESP_OK) {
            any_scan_succeeded = true;
        } else {
            s_media_scan_had_error = true;
            last_scan_error = scan_result;
            ESP_LOGW(TAG, "USB media scan failed: %s",
                     esp_err_to_name(scan_result));
        }
    }

    if (any_scan_succeeded) {
        return ESP_OK;
    }
    if (any_scan_ready) {
        return last_scan_error;
    }
    return sd_mount_result;
}

static esp_err_t request_voice_connect(void)
{
    bool prepared_deferred = false;
    portENTER_CRITICAL(&s_voice_prepare_mux);
    if (s_voice_prepare_started) {
        s_voice_connect_requested = true;
        prepared_deferred = true;
    }
    portEXIT_CRITICAL(&s_voice_prepare_mux);
    if (prepared_deferred) {
        ESP_LOGI(TAG, "XIAOZHI_CONNECT_DEFERRED reason=music_catalog_scan");
        return ESP_OK;
    }
    return tab5_xiaozhi_service_connect();
}

static void voice_music_prepare_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "VOICE_MUSIC_PREPARE_STARTED");

    /* A music/picture page scan may still be finishing its UI update. Let it
     * release the catalog before this task replaces it. */
    for (int i = 0; i < 300 && s_media_scan_started; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (s_hardware_path_mutex != NULL &&
        xSemaphoreTake(s_hardware_path_mutex, portMAX_DELAY) == pdTRUE) {
        const esp_err_t result = scan_media_sources();
        xSemaphoreGive(s_hardware_path_mutex);
        ESP_LOGI(TAG, "VOICE_MUSIC_PREPARE result=%s songs=%u",
                 esp_err_to_name(result),
                 (unsigned)tab5_media_voice_music_count());
    }

    bool should_connect;
    portENTER_CRITICAL(&s_voice_prepare_mux);
    s_voice_prepare_started = false;
    should_connect = s_voice_connect_requested;
    s_voice_connect_requested = false;
    portEXIT_CRITICAL(&s_voice_prepare_mux);

    if (should_connect && voice_page_is_active()) {
        const esp_err_t err = tab5_xiaozhi_service_connect();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Xiaozhi connect after music scan failed: %s",
                     esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "XIAOZHI_PAGE_ACTION action=enter_auto_connect");
        }
    }
    vTaskDelete(NULL);
}

static void start_voice_music_prepare(void)
{
    bool already_started;
    portENTER_CRITICAL(&s_voice_prepare_mux);
    already_started = s_voice_prepare_started;
    s_voice_connect_requested = true;
    if (!already_started) {
        s_voice_prepare_started = true;
    }
    portEXIT_CRITICAL(&s_voice_prepare_mux);
    if (already_started) {
        return;
    }

    if (xTaskCreateWithCaps(voice_music_prepare_task,
                            "tab5_voice_prep", VOICE_PREPARE_TASK_STACK,
                            NULL, 5, NULL,
                            MALLOC_CAP_SPIRAM) != pdPASS) {
        portENTER_CRITICAL(&s_voice_prepare_mux);
        s_voice_prepare_started = false;
        s_voice_connect_requested = false;
        portEXIT_CRITICAL(&s_voice_prepare_mux);
        ESP_LOGE(TAG, "Could not create voice music prepare task");
        if (voice_page_is_active()) {
            (void)tab5_xiaozhi_service_connect();
        }
    }
}

static size_t media_module_item_count(tab5_ui_module_id_t module)
{
    size_t total = 0;
    for (size_t i = 0; i < s_media_file_list.count; ++i) {
        if (media_entry_matches_module(&s_media_file_list.entries[i],
                                      module)) {
            ++total;
        }
    }
    return total;
}

/* Call while holding the BSP display lock. Only the visible page is built. */
static void show_media_page(tab5_ui_module_id_t module, size_t requested_page)
{
    const size_t page_size = TAB5_UI_MEDIA_PAGE_SIZE;
    const size_t total = media_module_item_count(module);
    const size_t page_count =
        total == 0 ? 0 : (total + page_size - 1U) / page_size;
    size_t page = requested_page;
    if (page_count == 0) {
        page = 0;
    } else if (page >= page_count) {
        page = page_count - 1;
    }

    s_media_page = page;
    s_media_page_module = module;
    const size_t first = page * page_size;
    const size_t end = first + page_size;
    size_t slot = 0;
    size_t filtered_index = 0;
    for (size_t i = 0;
         i < s_media_file_list.count && slot < page_size; ++i) {
        const media_file_entry_t *entry = &s_media_file_list.entries[i];
        if (!media_entry_matches_module(entry, module)) {
            continue;
        }
        if (filtered_index >= first && filtered_index < end) {
            const char *source =
                path_is_under_mount(entry->path, BSP_SD_MOUNT_POINT)
                    ? "[SD] "
                    : "[USB] ";
            const char *base = media_file_basename(entry);
            if (base == NULL) {
                base = "";
            }
            const size_t base_length = utf8_prefix_length(base, 248);
            (void)snprintf(s_media_ui_labels[slot],
                           sizeof(s_media_ui_labels[slot]), "%s%.*s",
                           source, (int)base_length, base);
            s_media_ui_items[slot].label = s_media_ui_labels[slot];
            s_media_ui_items[slot].token = i;
            ++slot;
        }
        ++filtered_index;
    }

    char status[128];
    const unsigned current_page =
        page_count == 0 ? 0U : (unsigned)(page + 1U);
    const unsigned pages = (unsigned)page_count;
#if CONFIG_TAB5_HMI_LANG_ZH_CN
    (void)snprintf(status, sizeof(status), "%s %s / %s: %u [%u/%u]%s",
                   s_media_sd_ready ? "SD已就绪" : "无SD",
                   s_media_usb_ready ? "USB已就绪" : "无USB",
                   module == TAB5_UI_MODULE_MUSIC ? "MUSIC" : "JPG",
                   (unsigned)total, current_page, pages,
                   s_media_scan_had_error ? " / 部分读取失败" : "");
#else
    (void)snprintf(status, sizeof(status), "%s / %s / %s: %u [%u/%u]%s",
                   s_media_sd_ready ? "SD READY" : "NO SD",
                   s_media_usb_ready ? "USB READY" : "NO USB",
                   module == TAB5_UI_MODULE_MUSIC ? "MUSIC" : "JPG",
                   (unsigned)total, current_page, pages,
                   s_media_scan_had_error ? " / PARTIAL READ ERROR" : "");
#endif
    tab5_ui_shell_set_media_items(module, s_media_ui_items, slot,
                                  s_media_file_list.truncated, page > 0,
                                  page + 1U < page_count, status);
}

static void media_scan_task(void *arg)
{
    const tab5_ui_module_id_t module =
        (tab5_ui_module_id_t)(uintptr_t)arg;
    const uint32_t scan_epoch = storage_epoch_get();
    esp_err_t result = ESP_ERR_INVALID_STATE;

    if (s_hardware_path_mutex != NULL &&
        xSemaphoreTake(s_hardware_path_mutex, portMAX_DELAY) == pdTRUE) {
        result = scan_media_sources();
        xSemaphoreGive(s_hardware_path_mutex);
    }

    if (bsp_display_lock(portMAX_DELAY)) {
        s_media_scan_started = false;
        if (scan_epoch != storage_epoch_get()) {
            ESP_LOGI(TAG, "MEDIA_SCAN_DISCARDED storage changed during scan");
        } else if (result != ESP_OK) {
            s_media_page = 0;
            s_media_page_module = module;
            tab5_ui_shell_set_media_items(module, NULL, 0, false, false, false,
                                          s_media_sd_ready || s_media_usb_ready
                                              ? STATUS_MEDIA_SCAN_FAILED
                                              : STATUS_MEDIA_SOURCES_NONE);
        } else {
            show_media_page(module, 0);
        }
        bsp_display_unlock();
    }

    ESP_LOGI(TAG, "MEDIA_SCAN_FINISHED module=%s result=%s files=%u truncated=%d",
             module_name(module), esp_err_to_name(result),
             (unsigned)s_media_file_list.count,
             s_media_file_list.truncated);
    vTaskDelete(NULL);
}

typedef struct {
    uint32_t generation;
    char path[MEDIA_PATH_MAX_LEN];
} picture_decode_job_t;

static void cancel_picture_decode(void)
{
    taskENTER_CRITICAL(&s_picture_decode_mux);
    ++s_picture_decode_generation;
    taskEXIT_CRITICAL(&s_picture_decode_mux);
}

static void picture_decode_task(void *arg)
{
    picture_decode_job_t *job = (picture_decode_job_t *)arg;
    tab5_picture_preview_t next_preview = {0};
    const esp_err_t decode_result = tab5_picture_preview_decode(
        job->path, PICTURE_DECODE_MAX_WIDTH, PICTURE_DECODE_MAX_HEIGHT,
        &next_preview);

    if (bsp_display_lock(portMAX_DELAY)) {
        bool current;
        taskENTER_CRITICAL(&s_picture_decode_mux);
        current = s_picture_decode_active &&
                  s_picture_decode_generation == job->generation;
        taskEXIT_CRITICAL(&s_picture_decode_mux);
        if (current) {
            if (decode_result != ESP_OK) {
                show_media_page(TAB5_UI_MODULE_PICTURES, s_media_page);
                tab5_ui_shell_set_module_status(TAB5_UI_MODULE_PICTURES,
                                                STATUS_PICTURE_FAILED);
                ESP_LOGW(TAG, "Could not decode JPEG preview path=%s result=%s",
                         job->path, esp_err_to_name(decode_result));
            } else {
                tab5_picture_preview_t previous_preview = s_picture_preview;
                s_picture_preview = next_preview;
                next_preview.pixels = NULL;
                s_picture_preview_image = (lv_image_dsc_t) {
                    .header = {
                        .magic = LV_IMAGE_HEADER_MAGIC,
                        .cf = LV_COLOR_FORMAT_RGB565,
                        .w = s_picture_preview.width,
                        .h = s_picture_preview.height,
                        .stride = s_picture_preview.stride,
                    },
                    .data_size = s_picture_preview.data_size,
                    .data = s_picture_preview.pixels,
                };
                if (!tab5_ui_shell_show_picture(&s_picture_preview_image,
                                                job->path)) {
                    tab5_picture_preview_release(&s_picture_preview);
                    s_picture_preview = previous_preview;
                    if (s_picture_preview.pixels != NULL) {
                        s_picture_preview_image = (lv_image_dsc_t) {
                            .header = {
                                .magic = LV_IMAGE_HEADER_MAGIC,
                                .cf = LV_COLOR_FORMAT_RGB565,
                                .w = s_picture_preview.width,
                                .h = s_picture_preview.height,
                                .stride = s_picture_preview.stride,
                            },
                            .data_size = s_picture_preview.data_size,
                            .data = s_picture_preview.pixels,
                        };
                    } else {
                        memset(&s_picture_preview_image, 0,
                               sizeof(s_picture_preview_image));
                        tab5_ui_shell_clear_picture();
                    }
                    show_media_page(TAB5_UI_MODULE_PICTURES, s_media_page);
                    tab5_ui_shell_set_module_status(
                        TAB5_UI_MODULE_PICTURES, STATUS_PICTURE_FAILED);
                    ESP_LOGW(TAG, "Could not present decoded JPEG preview: %s",
                             job->path);
                } else {
                    tab5_picture_preview_release(&previous_preview);
                    memcpy(s_current_picture_path, job->path,
                           strlen(job->path) + 1U);
                    show_media_page(TAB5_UI_MODULE_PICTURES, s_media_page);
                    ESP_LOGI(TAG, "PICTURE_OPENED path=%s preview=%ux%u",
                             job->path, (unsigned)s_picture_preview.width,
                             (unsigned)s_picture_preview.height);
                }
            }
        }
        taskENTER_CRITICAL(&s_picture_decode_mux);
        s_picture_decode_active = false;
        taskEXIT_CRITICAL(&s_picture_decode_mux);
        bsp_display_unlock();
    } else {
        taskENTER_CRITICAL(&s_picture_decode_mux);
        s_picture_decode_active = false;
        taskEXIT_CRITICAL(&s_picture_decode_mux);
    }

    if (next_preview.pixels != NULL) {
        tab5_picture_preview_release(&next_preview);
    }
    heap_caps_free(job);
    vTaskDeleteWithCaps(NULL);
}

static esp_err_t start_picture_decode(const char *path)
{
    if (path == NULL || path[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t path_length = strlen(path);
    if (path_length >= MEDIA_PATH_MAX_LEN) {
        return ESP_ERR_INVALID_SIZE;
    }
    picture_decode_job_t *job = heap_caps_malloc(
        sizeof(*job), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (job == NULL) {
        return ESP_ERR_NO_MEM;
    }

    bool busy;
    uint32_t generation = 0;
    taskENTER_CRITICAL(&s_picture_decode_mux);
    busy = s_picture_decode_active;
    if (!busy) {
        s_picture_decode_active = true;
        ++s_picture_decode_generation;
        generation = s_picture_decode_generation;
    }
    taskEXIT_CRITICAL(&s_picture_decode_mux);
    if (busy) {
        heap_caps_free(job);
        return ESP_ERR_INVALID_STATE;
    }

    job->generation = generation;
    memcpy(job->path, path, path_length + 1U);
    if (xTaskCreateWithCaps(picture_decode_task, "tab5_pic_dec",
                            PICTURE_DECODE_TASK_STACK, job, 5, NULL,
                            MALLOC_CAP_SPIRAM) != pdPASS) {
        taskENTER_CRITICAL(&s_picture_decode_mux);
        s_picture_decode_active = false;
        taskEXIT_CRITICAL(&s_picture_decode_mux);
        heap_caps_free(job);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static void queue_media_scan(tab5_ui_module_id_t module)
{
    if (s_media_scan_started) {
        tab5_ui_shell_set_module_status(module, STATUS_MEDIA_BUSY);
        return;
    }
    if (s_hardware_path_mutex == NULL) {
        tab5_ui_shell_set_media_items(module, NULL, 0, false, false, false,
                                      STATUS_TASK_FAILED);
        return;
    }

    s_media_scan_started = true;
    /* The catalog is cleared by scan_media_sources() under the filesystem
     * mutex. Keeping the old entries visible here until then lets a list-loop
     * playback resolve its next track without racing a UI-side free. */
    s_media_page = 0;
    s_media_page_module = module;
    if (module == TAB5_UI_MODULE_PICTURES) {
        cancel_picture_decode();
        tab5_ui_shell_clear_picture();
        tab5_picture_preview_release(&s_picture_preview);
        memset(&s_picture_preview_image, 0, sizeof(s_picture_preview_image));
        s_current_picture_path[0] = '\0';
    }
    tab5_ui_shell_set_media_items(module, NULL, 0, false, false, false,
                                  STATUS_MEDIA_SCANNING);

    if (xTaskCreate(media_scan_task, "tab5_media_scan",
                    MEDIA_SCAN_TASK_STACK, (void *)(uintptr_t)module,
                    5, NULL) != pdPASS) {
        s_media_scan_started = false;
        tab5_ui_shell_set_media_items(module, NULL, 0, false, false, false,
                                      STATUS_TASK_FAILED);
        ESP_LOGE(TAG, "Could not create media scan task");
    }
}

static void set_media_stop_requested(bool stop_requested)
{
    portENTER_CRITICAL(&s_media_request_mux);
    s_media_stop_requested = stop_requested;
    portEXIT_CRITICAL(&s_media_request_mux);
}

static bool media_stop_requested(void)
{
    bool stop_requested;
    portENTER_CRITICAL(&s_media_request_mux);
    stop_requested = s_media_stop_requested;
    portEXIT_CRITICAL(&s_media_request_mux);
    return stop_requested;
}

static media_loop_mode_t media_loop_mode_get(void)
{
    media_loop_mode_t mode;
    portENTER_CRITICAL(&s_media_loop_mux);
    mode = s_media_loop_mode;
    portEXIT_CRITICAL(&s_media_loop_mux);
    return mode;
}

static void media_loop_mode_set(media_loop_mode_t mode)
{
    portENTER_CRITICAL(&s_media_loop_mux);
    s_media_loop_mode = mode;
    portEXIT_CRITICAL(&s_media_loop_mux);
}

static const char *media_loop_mode_name(media_loop_mode_t mode)
{
    switch (mode) {
    case MEDIA_LOOP_SINGLE:
        return "single";
    case MEDIA_LOOP_LIST:
        return "list";
    case MEDIA_LOOP_OFF:
    default:
        return "off";
    }
}

/* Must be called while holding the BSP display lock. */
static void apply_audio_volume_locked(int volume)
{
    if (volume < AUDIO_VOLUME_MIN) {
        volume = AUDIO_VOLUME_MIN;
    } else if (volume > AUDIO_VOLUME_MAX) {
        volume = AUDIO_VOLUME_MAX;
    }

    const esp_err_t media_result = media_player_set_volume(volume);
    const esp_err_t xiaozhi_result = tab5_xiaozhi_audio_set_volume(volume);
    tab5_ui_shell_set_audio_volume(volume);
    ESP_LOGI(TAG, "AUDIO_VOLUME percent=%d media=%s xiaozhi=%s", volume,
             esp_err_to_name(media_result),
             esp_err_to_name(xiaozhi_result));
}

/* Pick the next audio entry after current_path, wrapping at the end. The
 * catalog is PSRAM-backed and owned by the shared filesystem mutex. */
static bool media_find_next_audio(const char *current_path, char *next_path,
                                  size_t next_path_size,
                                  media_file_type_t *next_type)
{
    if (current_path == NULL || next_path == NULL || next_path_size == 0 ||
        next_type == NULL || s_hardware_path_mutex == NULL) {
        return false;
    }

    while (xSemaphoreTake(s_hardware_path_mutex, pdMS_TO_TICKS(50)) != pdTRUE) {
        if (media_stop_requested() || media_player_is_stop_requested()) {
            return false;
        }
    }

    const media_file_entry_t *next = NULL;
    size_t current_index = 0;
    bool have_current = false;
    for (size_t i = 0; i < s_media_file_list.count; ++i) {
        const media_file_entry_t *entry = &s_media_file_list.entries[i];
        if (media_file_type_is_audio(entry->type) &&
            strcmp(entry->path, current_path) == 0) {
            have_current = true;
            current_index = i;
            break;
        }
    }

    if (have_current) {
        for (size_t i = current_index + 1;
             i < s_media_file_list.count && next == NULL; ++i) {
            if (media_file_type_is_audio(s_media_file_list.entries[i].type)) {
                next = &s_media_file_list.entries[i];
            }
        }
        for (size_t i = 0; i <= current_index && next == NULL; ++i) {
            if (media_file_type_is_audio(s_media_file_list.entries[i].type)) {
                next = &s_media_file_list.entries[i];
            }
        }
    } else {
        for (size_t i = 0; i < s_media_file_list.count && next == NULL; ++i) {
            if (media_file_type_is_audio(s_media_file_list.entries[i].type)) {
                next = &s_media_file_list.entries[i];
            }
        }
    }

    bool found = false;
    if (next != NULL && strlen(next->path) < next_path_size) {
        memcpy(next_path, next->path, strlen(next->path) + 1U);
        *next_type = next->type;
        found = true;
    }
    xSemaphoreGive(s_hardware_path_mutex);
    return found;
}

static void media_playback_task(void *arg);

static esp_err_t start_media_playback(const char *path,
                                      media_file_type_t type,
                                      bool from_voice,
                                      const char *voice_title)
{
    if (path == NULL || path[0] == '\0' ||
        strlen(path) >= sizeof(s_media_play_path)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_media_playback_started || s_media_scan_started) {
        return ESP_ERR_INVALID_STATE;
    }

    memcpy(s_media_play_path, path, strlen(path) + 1U);
    s_media_play_type = type;
    media_player_clear_stop_request();
    set_media_stop_requested(false);
    s_media_playback_started = true;
    portENTER_CRITICAL(&s_voice_music_mux);
    s_media_playback_voice = from_voice;
    s_voice_music_playing = from_voice;
    if (from_voice) {
        (void)snprintf(s_voice_music_title, sizeof(s_voice_music_title), "%s",
                       voice_title != NULL ? voice_title : "");
    } else {
        s_voice_music_title[0] = '\0';
    }
    portEXIT_CRITICAL(&s_voice_music_mux);

    if (xTaskCreateWithCaps(media_playback_task, "tab5_media_play",
                            MEDIA_PLAY_TASK_STACK, NULL, 5, NULL,
                            MALLOC_CAP_SPIRAM) != pdPASS) {
        s_media_playback_started = false;
        portENTER_CRITICAL(&s_voice_music_mux);
        s_media_playback_voice = false;
        s_voice_music_playing = false;
        s_voice_music_title[0] = '\0';
        portEXIT_CRITICAL(&s_voice_music_mux);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static void media_playback_task(void *arg)
{
    (void)arg;
    esp_err_t result = ESP_ERR_INVALID_STATE;
    char play_path[MEDIA_PATH_MAX_LEN];
    memcpy(play_path, s_media_play_path, sizeof(play_path));
    media_file_type_t play_type = s_media_play_type;

    bool voice_playback = false;
    portENTER_CRITICAL(&s_voice_music_mux);
    voice_playback = s_media_playback_voice;
    portEXIT_CRITICAL(&s_voice_music_mux);

    for (;;) {
        result = ESP_ERR_INVALID_STATE;
        if (!media_stop_requested() && !media_player_is_stop_requested() &&
            s_hardware_path_mutex != NULL) {
            if (play_type == MEDIA_FILE_TYPE_WAV) {
                result = media_wav_player_play(play_path,
                                               s_hardware_path_mutex);
            } else {
                result = media_audio_player_play(play_path, play_type,
                                                 s_hardware_path_mutex);
            }
        } else if (media_stop_requested() ||
                   media_player_is_stop_requested()) {
            result = ESP_OK;
        }

        if (result != ESP_OK || voice_playback ||
            media_stop_requested() || media_player_is_stop_requested()) {
            break;
        }

        const media_loop_mode_t loop_mode = media_loop_mode_get();
        if (loop_mode == MEDIA_LOOP_OFF) {
            break;
        }
        if (loop_mode == MEDIA_LOOP_SINGLE) {
            ESP_LOGI(TAG, "MEDIA_LOOP_NEXT mode=single path=%s", play_path);
            continue;
        }

        char next_path[MEDIA_PATH_MAX_LEN];
        media_file_type_t next_type = play_type;
        if (!media_find_next_audio(play_path, next_path, sizeof(next_path),
                                   &next_type)) {
            ESP_LOGI(TAG, "MEDIA_LOOP_NEXT mode=list result=none path=%s",
                     play_path);
            break;
        }
        memcpy(play_path, next_path, strlen(next_path) + 1U);
        play_type = next_type;
        ESP_LOGI(TAG, "MEDIA_LOOP_NEXT mode=list path=%s", play_path);
    }

    portENTER_CRITICAL(&s_voice_music_mux);
    if (voice_playback) {
        s_media_playback_voice = false;
        s_voice_music_playing = false;
        s_voice_music_title[0] = '\0';
    }
    portEXIT_CRITICAL(&s_voice_music_mux);

    const bool stop_requested =
        media_stop_requested() || media_player_is_stop_requested();
    if (bsp_display_lock(portMAX_DELAY)) {
        s_media_playback_started = false;
        tab5_ui_shell_set_module_status(
            TAB5_UI_MODULE_MUSIC,
            result == ESP_OK
                ? (stop_requested ? STATUS_MEDIA_PLAY_STOPPED
                                  : STATUS_MEDIA_PLAY_DONE)
                : STATUS_MEDIA_PLAY_FAILED);
        if (voice_playback && voice_page_is_active() &&
            tab5_xiaozhi_service_get_state() ==
                TAB5_XIAOZHI_STATE_AUDIO_READY) {
            tab5_ui_shell_set_module_status(
                TAB5_UI_MODULE_VOICE_ASSISTANT, STATUS_XIAOZHI_AUDIO_READY);
        }
        bsp_display_unlock();
    }

    ESP_LOGI(TAG,
             "MEDIA_PLAYBACK_FINISHED type=%s result=%s stack_hwm=%u path=%s",
             media_file_type_name(play_type),
             esp_err_to_name(result),
             (unsigned)uxTaskGetStackHighWaterMark(NULL), play_path);
    vTaskDeleteWithCaps(NULL);
}

static void on_media_event(tab5_ui_module_id_t module,
                           tab5_ui_media_action_t action,
                           size_t token, void *user_data)
{
    (void)user_data;

    if (action == TAB5_UI_MEDIA_ACTION_VOLUME_DOWN ||
        action == TAB5_UI_MEDIA_ACTION_VOLUME_UP) {
        const int delta = action == TAB5_UI_MEDIA_ACTION_VOLUME_UP
                              ? AUDIO_VOLUME_STEP
                              : -AUDIO_VOLUME_STEP;
        apply_audio_volume_locked(media_player_get_volume() + delta);
        return;
    }

    if (action == TAB5_UI_MEDIA_ACTION_LOOP_SINGLE ||
        action == TAB5_UI_MEDIA_ACTION_LOOP_LIST) {
        if (module != TAB5_UI_MODULE_MUSIC) {
            return;
        }
        const media_loop_mode_t target =
            action == TAB5_UI_MEDIA_ACTION_LOOP_SINGLE ? MEDIA_LOOP_SINGLE
                                                       : MEDIA_LOOP_LIST;
        const media_loop_mode_t current = media_loop_mode_get();
        const media_loop_mode_t next =
            current == target ? MEDIA_LOOP_OFF : target;
        media_loop_mode_set(next);
        tab5_ui_shell_set_media_loop_modes(next == MEDIA_LOOP_SINGLE,
                                           next == MEDIA_LOOP_LIST);
        ESP_LOGI(TAG, "MEDIA_LOOP_MODE mode=%s",
                 media_loop_mode_name(next));
        return;
    }

    if (action == TAB5_UI_MEDIA_ACTION_REFRESH) {
        queue_media_scan(module);
        return;
    }

    if (action == TAB5_UI_MEDIA_ACTION_STOP) {
        set_media_stop_requested(true);
        const esp_err_t result = media_wav_player_request_stop();
        tab5_ui_shell_set_module_status(
            module, (result == ESP_OK || result == ESP_ERR_INVALID_STATE)
                        ? STATUS_MEDIA_PLAY_STOPPED
                        : STATUS_MEDIA_PLAY_FAILED);
        return;
    }

    if (action == TAB5_UI_MEDIA_ACTION_PAGE_PREV ||
        action == TAB5_UI_MEDIA_ACTION_PAGE_NEXT) {
        if (module != TAB5_UI_MODULE_MUSIC &&
            module != TAB5_UI_MODULE_PICTURES) {
            return;
        }
        if (s_media_scan_started) {
            tab5_ui_shell_set_module_status(module, STATUS_MEDIA_BUSY);
            return;
        }
        const size_t total = media_module_item_count(module);
        const size_t page_count =
            total == 0
                ? 0
                : (total + TAB5_UI_MEDIA_PAGE_SIZE - 1U) /
                      TAB5_UI_MEDIA_PAGE_SIZE;
        size_t page = s_media_page_module == module ? s_media_page : 0;
        if (action == TAB5_UI_MEDIA_ACTION_PAGE_PREV) {
            if (page == 0) {
                return;
            }
            --page;
        } else {
            if (page + 1U >= page_count) {
                return;
            }
            ++page;
        }
        show_media_page(module, page);
        return;
    }

    if (action != TAB5_UI_MEDIA_ACTION_SELECT_ITEM) {
        return;
    }
    ESP_LOGI(TAG, "MEDIA_ITEM_SELECTED module=%s token=%u",
             module_name(module), (unsigned)token);
    if (s_media_scan_started || s_media_playback_started ||
        token >= s_media_file_list.count) {
        tab5_ui_shell_set_module_status(module, STATUS_MEDIA_BUSY);
        return;
    }

    const media_file_entry_t *entry = &s_media_file_list.entries[token];
    if (module == TAB5_UI_MODULE_PICTURES &&
        entry->type == MEDIA_FILE_TYPE_JPEG) {
        const esp_err_t decode_start = start_picture_decode(entry->path);
        if (decode_start == ESP_ERR_INVALID_STATE) {
            tab5_ui_shell_set_module_status(module, STATUS_MEDIA_BUSY);
        } else if (decode_start != ESP_OK) {
            tab5_ui_shell_set_module_status(module, STATUS_TASK_FAILED);
            ESP_LOGE(TAG, "Could not start picture decode task: %s",
                     esp_err_to_name(decode_start));
        } else {
            tab5_ui_shell_set_module_status(module, STATUS_PICTURE_OPENING);
            ESP_LOGI(TAG, "PICTURE_OPEN_REQUESTED path=%s", entry->path);
        }
        return;
    }

    if (module != TAB5_UI_MODULE_MUSIC ||
        !media_file_type_is_audio(entry->type)) {
        return;
    }
    if (s_hardware_path_mutex == NULL) {
        tab5_ui_shell_set_module_status(module, STATUS_TASK_FAILED);
        return;
    }

    if (start_media_playback(entry->path, entry->type, false, NULL) !=
        ESP_OK) {
        tab5_ui_shell_set_module_status(module, STATUS_TASK_FAILED);
        ESP_LOGE(TAG, "Could not create media playback task");
        return;
    }
    tab5_ui_shell_set_module_status(module, STATUS_MEDIA_PLAYING);
}


static const media_file_entry_t *voice_music_entry_at(size_t music_index)
{
    size_t seen = 0;
    for (size_t i = 0; i < s_media_file_list.count; ++i) {
        const media_file_entry_t *entry = &s_media_file_list.entries[i];
        if (!media_file_type_is_audio(entry->type)) {
            continue;
        }
        if (seen == music_index) {
            return entry;
        }
        ++seen;
        if (seen >= TAB5_MEDIA_VOICE_MAX_TRACKS) {
            break;
        }
    }
    return NULL;
}

static bool text_contains_casefold(const char *text, const char *needle)
{
    if (text == NULL || needle == NULL) {
        return false;
    }
    const size_t needle_length = strlen(needle);
    if (needle_length == 0) {
        return true;
    }
    for (const char *start = text; *start != '\0'; ++start) {
        size_t matched = 0;
        while (matched < needle_length && start[matched] != '\0' &&
               tolower((unsigned char)start[matched]) ==
                   tolower((unsigned char)needle[matched])) {
            ++matched;
        }
        if (matched == needle_length) {
            return true;
        }
    }
    return false;
}

size_t tab5_media_voice_music_count(void)
{
    size_t count = 0;
    for (size_t i = 0; i < s_media_file_list.count; ++i) {
        if (media_file_type_is_audio(s_media_file_list.entries[i].type)) {
            ++count;
            if (count >= TAB5_MEDIA_VOICE_MAX_TRACKS) {
                break;
            }
        }
    }
    return count;
}

esp_err_t tab5_media_voice_music_label(size_t index, char *out,
                                       size_t out_size)
{
    if (out == NULL || out_size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    out[0] = '\0';
    const media_file_entry_t *entry = voice_music_entry_at(index);
    if (entry == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    const char *source =
        path_is_under_mount(entry->path, BSP_SD_MOUNT_POINT) ? "[SD] "
                                                             : "[USB] ";
    const char *base = media_file_basename(entry);
    const size_t source_length = strlen(source);
    const size_t base_limit =
        out_size > source_length + 1U ? out_size - source_length - 1U : 0U;
    const size_t base_length = utf8_prefix_length(base, base_limit);
    (void)snprintf(out, out_size, "%s%.*s", source, (int)base_length, base);
    return ESP_OK;
}

esp_err_t tab5_media_voice_schedule_play(int index, const char *query,
                                         char *title, size_t title_size,
                                         size_t *resolved_index)
{
    if (title == NULL || title_size == 0 || resolved_index == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    title[0] = '\0';
    *resolved_index = 0;

    const media_file_entry_t *match = NULL;
    size_t match_index = 0;
    if (index > 0) {
        match_index = (size_t)index - 1U;
        match = voice_music_entry_at(match_index);
    } else if (query != NULL && query[0] != '\0') {
        size_t seen = 0;
        for (size_t i = 0; i < s_media_file_list.count; ++i) {
            const media_file_entry_t *entry = &s_media_file_list.entries[i];
            if (!media_file_type_is_audio(entry->type)) {
                continue;
            }
            if (text_contains_casefold(media_file_basename(entry), query)) {
                match = entry;
                match_index = seen;
                break;
            }
            ++seen;
            if (seen >= TAB5_MEDIA_VOICE_MAX_TRACKS) {
                break;
            }
        }
    } else {
        return ESP_ERR_INVALID_ARG;
    }
    if (match == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

    const char *name = media_file_basename(match);
    const size_t title_length = utf8_prefix_length(name, title_size - 1U);
    memcpy(title, name, title_length);
    title[title_length] = '\0';
    portENTER_CRITICAL(&s_voice_music_mux);
    s_voice_pending_play = true;
    s_voice_pending_stop = false;
    memcpy(s_voice_pending_path, match->path, strlen(match->path) + 1U);
    s_voice_pending_type = match->type;
    const size_t pending_title_length =
        utf8_prefix_length(name, sizeof(s_voice_pending_title) - 1U);
    memcpy(s_voice_pending_title, name, pending_title_length);
    s_voice_pending_title[pending_title_length] = '\0';
    portEXIT_CRITICAL(&s_voice_music_mux);
    *resolved_index = match_index + 1U;
    ESP_LOGI(TAG, "VOICE_MUSIC_QUEUED index=%u title=%s type=%s",
             (unsigned)*resolved_index, name,
             media_file_type_name(match->type));
    return ESP_OK;
}

esp_err_t tab5_media_voice_schedule_stop(void)
{
    if (!tab5_media_voice_is_active()) {
        return ESP_ERR_NOT_FOUND;
    }
    portENTER_CRITICAL(&s_voice_music_mux);
    s_voice_pending_stop = true;
    s_voice_pending_play = false;
    s_voice_pending_path[0] = '\0';
    s_voice_pending_title[0] = '\0';
    portEXIT_CRITICAL(&s_voice_music_mux);
    ESP_LOGI(TAG, "VOICE_MUSIC_STOP_QUEUED");
    return ESP_OK;
}

static void stop_media_playback_and_wait(void)
{
    set_media_stop_requested(true);
    (void)media_wav_player_request_stop();
    const TickType_t start = xTaskGetTickCount();
    for (;;) {
        bool voice_playing;
        portENTER_CRITICAL(&s_voice_music_mux);
        voice_playing = s_voice_music_playing;
        portEXIT_CRITICAL(&s_voice_music_mux);
        if (!voice_playing && !s_media_playback_started) {
            break;
        }
        if ((xTaskGetTickCount() - start) >= pdMS_TO_TICKS(2000)) {
            ESP_LOGW(TAG, "MEDIA_PLAYBACK_STOP_TIMEOUT voice_playing=%d started=%d",
                     voice_playing, s_media_playback_started);
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

bool tab5_media_voice_is_active(void)
{
    bool active;
    portENTER_CRITICAL(&s_voice_music_mux);
    active = s_voice_pending_play || s_voice_pending_stop ||
             s_voice_music_playing;
    portEXIT_CRITICAL(&s_voice_music_mux);
    return active;
}

esp_err_t tab5_media_voice_pause_for_listening(bool *paused)
{
    if (paused == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *paused = false;

    bool voice_playing;
    char title[VOICE_MUSIC_TITLE_MAX];
    portENTER_CRITICAL(&s_voice_music_mux);
    voice_playing = s_voice_music_playing;
    (void)snprintf(title, sizeof(title), "%s", s_voice_music_title);
    portEXIT_CRITICAL(&s_voice_music_mux);
    if (!voice_playing) {
        return tab5_media_voice_is_active() ? ESP_ERR_INVALID_STATE : ESP_OK;
    }

    for (int i = 0; i < 100 && !media_player_is_active(); ++i) {
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (!media_player_is_active()) {
        return ESP_OK;
    }
    if (media_player_is_paused()) {
        *paused = true;
        return ESP_OK;
    }
    esp_err_t err = media_player_request_pause();
    if (err != ESP_OK) {
        return media_player_is_active() ? err : ESP_OK;
    }
    err = media_player_wait_paused(1500);
    if (err == ESP_ERR_INVALID_STATE) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "LOCAL_MUSIC_PAUSE_FAILED result=%s",
                 esp_err_to_name(err));
        return err;
    }
    *paused = true;
    ESP_LOGI(TAG, "LOCAL_MUSIC_PAUSED title=%s", title);
    return ESP_OK;
}

void tab5_media_voice_apply_after_turn(void)
{
    bool pending_play;
    bool pending_stop;
    char path[MEDIA_PATH_MAX_LEN];
    media_file_type_t type;
    char title[VOICE_MUSIC_TITLE_MAX];
    portENTER_CRITICAL(&s_voice_music_mux);
    pending_play = s_voice_pending_play;
    pending_stop = s_voice_pending_stop;
    (void)snprintf(path, sizeof(path), "%s", s_voice_pending_path);
    type = s_voice_pending_type;
    (void)snprintf(title, sizeof(title), "%s", s_voice_pending_title);
    s_voice_pending_play = false;
    s_voice_pending_stop = false;
    s_voice_pending_path[0] = '\0';
    s_voice_pending_title[0] = '\0';
    portEXIT_CRITICAL(&s_voice_music_mux);

    if (pending_play) {
        stop_media_playback_and_wait();
        const esp_err_t err =
            start_media_playback(path, type, true, title);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "VOICE_MUSIC_START_FAILED result=%s title=%s",
                     esp_err_to_name(err), title);
        } else {
            ESP_LOGI(TAG, "VOICE_MUSIC_STARTED title=%s", title);
        }
        return;
    }
    if (pending_stop) {
        stop_media_playback_and_wait();
        ESP_LOGI(TAG, "VOICE_MUSIC_STOPPED");
        return;
    }

    bool voice_playing;
    portENTER_CRITICAL(&s_voice_music_mux);
    voice_playing = s_voice_music_playing;
    portEXIT_CRITICAL(&s_voice_music_mux);
    if (voice_playing && media_player_is_active() &&
        media_player_is_paused()) {
        const esp_err_t err = media_player_request_resume();
        ESP_LOGI(TAG, "LOCAL_MUSIC_RESUMED result=%s",
                 esp_err_to_name(err));
    }
}

void tab5_media_voice_stop_all(void)
{
    bool voice_playing;
    portENTER_CRITICAL(&s_voice_music_mux);
    s_voice_pending_play = false;
    s_voice_pending_stop = false;
    s_voice_pending_path[0] = '\0';
    s_voice_pending_title[0] = '\0';
    voice_playing = s_voice_music_playing;
    portEXIT_CRITICAL(&s_voice_music_mux);
    if (voice_playing) {
        set_media_stop_requested(true);
        (void)media_wav_player_request_stop();
        ESP_LOGI(TAG, "LOCAL_MUSIC_STOP_REQUESTED");
    }
}

static void invalidate_media_ui(const char *status)
{
    cancel_picture_decode();
    if (!bsp_display_lock(portMAX_DELAY)) {
        return;
    }

    if (path_is_under_mount(s_current_picture_path,
                            STORAGE_USB_MOUNT_POINT)) {
        tab5_ui_shell_clear_picture();
        tab5_picture_preview_release(&s_picture_preview);
        memset(&s_picture_preview_image, 0, sizeof(s_picture_preview_image));
        s_current_picture_path[0] = '\0';
    }
    s_media_page = 0;
    tab5_ui_shell_set_media_items(TAB5_UI_MODULE_MUSIC, NULL, 0, false, false,
                                  false, status);
    tab5_ui_shell_set_media_items(TAB5_UI_MODULE_PICTURES, NULL, 0, false, false,
                                  false, status);
    bsp_display_unlock();
}

static void usb_storage_event(const storage_usb_event_t *event, void *context)
{
    (void)context;
    if (event == NULL) {
        return;
    }

    switch (event->type) {
    case STORAGE_USB_EVENT_MOUNTED:
        storage_epoch_advance();
        invalidate_media_ui(STATUS_USB_AVAILABLE);
        ESP_LOGI(TAG, "USB_MEDIA_AVAILABLE mount=%s",
                 STORAGE_USB_MOUNT_POINT);
        break;
    case STORAGE_USB_EVENT_REMOVING:
        storage_epoch_advance();
        invalidate_media_ui(STATUS_USB_REMOVED);
        ESP_LOGI(TAG, "USB_MEDIA_REMOVING mount=%s",
                 STORAGE_USB_MOUNT_POINT);
        break;
    case STORAGE_USB_EVENT_REMOVED:
        ESP_LOGI(TAG, "USB_MEDIA_REMOVED mount=%s",
                 STORAGE_USB_MOUNT_POINT);
        break;
    case STORAGE_USB_EVENT_ERROR:
        if (event->error != ESP_OK) {
            invalidate_media_ui(STATUS_USB_FAILED);
            ESP_LOGW(TAG, "USB storage path unavailable: %s",
                     esp_err_to_name(event->error));
        }
        break;
    default:
        break;
    }
}

static void on_module_selected(tab5_ui_module_id_t module, bool opened,
                               void *user_data)
{
    (void)user_data;

    if (!opened) {
        if (module == TAB5_UI_MODULE_VOICE_ASSISTANT) {
            voice_page_set_active(false);
            tab5_media_voice_stop_all();
        }
        if (module == TAB5_UI_MODULE_PICTURES) {
            cancel_picture_decode();
        }
        if (module == TAB5_UI_MODULE_DEVICE_CONTROL) {
            robot_page_set_active(false);
        }
        if (module == TAB5_UI_MODULE_VOICE_ASSISTANT &&
            s_xiaozhi_service_requested) {
            ESP_LOGI(TAG, "XIAOZHI_PAGE_ACTION action=exit_disconnect");
            const esp_err_t err = tab5_xiaozhi_service_disconnect();
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "Could not stop Xiaozhi on page exit: %s",
                         esp_err_to_name(err));
            }
        }
        if (module == TAB5_UI_MODULE_MUSIC && s_media_playback_started) {
            set_media_stop_requested(true);
            (void)media_wav_player_request_stop();
        }
        return;
    }

    ESP_LOGI(TAG, "TOUCH_NAV module=%s", module_name(module));

    if (module == TAB5_UI_MODULE_MUSIC ||
        module == TAB5_UI_MODULE_PICTURES) {
        queue_media_scan(module);
        return;
    }

    if (module == TAB5_UI_MODULE_VOICE_ASSISTANT) {
        voice_page_set_active(true);
        if (ensure_xiaozhi_service_started() != ESP_OK ||
            ensure_network_service_started() != ESP_OK) {
            return;
        }

        const tab5_xiaozhi_state_t xiaozhi_state =
            tab5_xiaozhi_service_get_state();
        if (!xiaozhi_state_owns_voice_status(xiaozhi_state) &&
            xiaozhi_state != TAB5_XIAOZHI_STATE_FAILED) {
            const char *status =
                tab5_network_service_get_state() ==
                        TAB5_NETWORK_STATE_CONNECTED
                    ? STATUS_XIAOZHI_WIFI_READY
                    : STATUS_XIAOZHI_READY;
            tab5_ui_shell_set_module_status(
                TAB5_UI_MODULE_VOICE_ASSISTANT, status);
        }
        start_voice_music_prepare();
        return;
    }

    if (module == TAB5_UI_MODULE_DEVICE_CONTROL) {
        robot_page_set_active(true);
        if (ensure_network_service_started() != ESP_OK) {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                                            STATUS_ROBOT_WIFI_REQUIRED);
            return;
        }

        const tab5_network_state_t network =
            tab5_network_service_get_state();
        if (network == TAB5_NETWORK_STATE_CONNECTED) {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                                            STATUS_ROBOT_PROBING);
            const esp_err_t err = tab5_tonybot_probe_async();
            if (err != ESP_OK) {
                tab5_ui_shell_set_module_status(
                    TAB5_UI_MODULE_DEVICE_CONTROL, STATUS_ROBOT_SEND_FAILED);
                ESP_LOGW(TAG, "Robot page probe queue failed: %s",
                         esp_err_to_name(err));
            }
        } else if (network == TAB5_NETWORK_STATE_STARTING ||
                   network == TAB5_NETWORK_STATE_CONNECTING) {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                                            STATUS_ROBOT_WAITING_WIFI);
        } else {
            tab5_ui_shell_set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                                            STATUS_ROBOT_WIFI_REQUIRED);
        }
        return;
    }

    if (module != TAB5_UI_MODULE_SETTINGS) {
        return;
    }
    if (ensure_network_service_started() != ESP_OK) {
        return;
    }
}

static void system_status_task(void *arg)
{
    (void)arg;

    const bool battery_ready =
        tab5_battery_monitor_init() == ESP_OK;
    bool last_wifi_connected = false;
    bool last_battery_present = false;
    int last_battery_percent = -1;
    int last_battery_pack_mv = -1;
    int last_battery_shunt_uv = 0;

    for (;;) {
        const bool wifi_connected =
            tab5_network_service_get_state() ==
            TAB5_NETWORK_STATE_CONNECTED;
        tab5_battery_status_t battery = {0};
        if (battery_ready) {
            const esp_err_t err = tab5_battery_monitor_read(&battery);
            if (err != ESP_OK) {
                battery.present = false;
                battery.percent = 0;
                battery.pack_mv = 0;
                battery.shunt_uv = 0;
                battery.current_ma = 0;
            }
        }

        if (wifi_connected != last_wifi_connected ||
            battery.present != last_battery_present ||
            battery.percent != last_battery_percent ||
            battery.pack_mv != last_battery_pack_mv ||
            battery.shunt_uv != last_battery_shunt_uv) {
            ESP_LOGI(TAG,
                     "SYSTEM_STATUS wifi=%d battery_present=%d battery_percent=%d pack_mv=%d shunt_uv=%d current_ma=%d",
                     wifi_connected, battery.present, battery.percent,
                     battery.pack_mv, battery.shunt_uv,
                     battery.current_ma);
            last_wifi_connected = wifi_connected;
            last_battery_present = battery.present;
            last_battery_percent = battery.percent;
            last_battery_pack_mv = battery.pack_mv;
            last_battery_shunt_uv = battery.shunt_uv;
        }

        if (bsp_display_lock(portMAX_DELAY)) {
            tab5_ui_shell_set_wifi_connected(wifi_connected);
            tab5_ui_shell_set_battery_status(battery.percent,
                                             battery.present);
            bsp_display_unlock();
        }

        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

void app_main(void)
{
    /* Reserve the small internal DMA buffers before display, USB, and Wi-Fi
     * startup consume or fragment internal memory. The BSP error check is
     * configured to return errors so a failed reservation remains recoverable.
     */
    log_audio_dma_heap("before_i2s_init");
    const esp_err_t audio_bus_result = bsp_audio_init(NULL);
    log_audio_dma_heap("after_i2s_init");
    if (audio_bus_result != ESP_OK) {
        ESP_LOGE(TAG, "Early I2S initialization failed: %s",
                 esp_err_to_name(audio_bus_result));
    } else {
        ESP_LOGI(TAG, "EARLY_I2S_READY");
    }

    /* Route ordinary malloc traffic into PSRAM so internal memory remains
     * available for hardware DMA users, including AES and SDIO. Explicitly
     * internal allocations still use the internal heaps.
     */
    heap_caps_malloc_extmem_enable(0);
    ESP_LOGI(TAG, "PSRAM_MALLOC_POLICY internal_preference_limit=0");
    log_audio_dma_heap("after_psram_preference");

    s_hardware_path_mutex = xSemaphoreCreateMutex();
    if (s_hardware_path_mutex == NULL) {
        ESP_LOGE(TAG, "Could not create hardware path mutex");
    }

    lv_display_t *display = bsp_display_start();
    if (display == NULL) {
        ESP_LOGE(TAG, "BSP display startup failed");
        return;
    }

    if (!bsp_display_lock(1000)) {
        ESP_LOGE(TAG, "Could not lock LVGL after BSP startup");
        return;
    }

#if LV_USE_LOG
    lv_log_register_print_cb(lvgl_log_to_esp_log);
#endif

    bsp_display_rotate(display, LV_DISPLAY_ROTATION_90);
    tab5_ui_shell_create(display);
    tab5_ui_shell_set_module_selected_callback(on_module_selected, NULL);
    tab5_ui_shell_set_voice_action_callback(on_voice_action, NULL);
    tab5_ui_shell_set_robot_action_callback(on_robot_action, NULL);
    tab5_ui_shell_set_brightness_changed_callback(
        on_display_brightness_changed, NULL);
    tab5_ui_shell_set_media_event_callback(on_media_event, NULL);
    tab5_ui_shell_set_wifi_action_callback(on_wifi_action, NULL);
    apply_audio_volume_locked(media_player_get_volume());
    const media_loop_mode_t initial_loop = media_loop_mode_get();
    tab5_ui_shell_set_media_loop_modes(initial_loop == MEDIA_LOOP_SINGLE,
                                       initial_loop == MEDIA_LOOP_LIST);
    tab5_ui_shell_set_module_status(TAB5_UI_MODULE_VOICE_ASSISTANT,
                                    STATUS_XIAOZHI_READY);
    tab5_ui_shell_set_module_status(TAB5_UI_MODULE_MUSIC, STATUS_AUDIO_PENDING);
    tab5_ui_shell_set_module_status(TAB5_UI_MODULE_PICTURES, STATUS_STORAGE_PENDING);
    tab5_ui_shell_set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                                    STATUS_ROBOT_NOT_PROBED);
    tab5_ui_shell_set_module_status(TAB5_UI_MODULE_SETTINGS,
                                    STATUS_DIAGNOSTIC_PENDING);

    const lv_coord_t width = lv_display_get_horizontal_resolution(display);
    const lv_coord_t height = lv_display_get_vertical_resolution(display);
    bsp_display_unlock();

    const esp_err_t robot_start_result =
        tab5_tonybot_service_start(robot_service_event, NULL);
    if (robot_start_result != ESP_OK) {
        ESP_LOGE(TAG, "Could not start robot service: %s",
                 esp_err_to_name(robot_start_result));
        set_module_status(TAB5_UI_MODULE_DEVICE_CONTROL,
                          STATUS_ROBOT_SERVICE_FAILED);
    }

    if (xTaskCreateWithCaps(system_status_task, "tab5_status", 6144, NULL,
                            4, NULL, MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGW(TAG, "Could not start battery and Wi-Fi status task");
    }

    ESP_ERROR_CHECK(bsp_display_backlight_on());
    ESP_LOGI(TAG, "BSP_DISPLAY_STARTED resolution=%dx%d ui_language=%s",
             (int)width, (int)height,
#if CONFIG_TAB5_HMI_LANG_ZH_CN
             "zh-CN"
#else
             "en-US"
#endif
    );

    const esp_err_t usb_result = storage_usb_msc_start(
        s_hardware_path_mutex, usb_storage_event, NULL);
    if (usb_result == ESP_OK) {
        ESP_LOGI(TAG, "USB_STORAGE_SERVICE_STARTED mount=%s",
                 STORAGE_USB_MOUNT_POINT);
    } else {
        ESP_LOGW(TAG, "USB storage service unavailable: %s",
                 esp_err_to_name(usb_result));
    }

    s_keyboard_input_queue =
        xQueueCreate(KEYBOARD_INPUT_QUEUE_LENGTH,
                     sizeof(keyboard_input_event_t));
    if (s_keyboard_input_queue == NULL) {
        ESP_LOGE(TAG,
                 "Could not create keyboard input queue; touchscreen keyboard remains available");
        return;
    }
    if (xTaskCreate(keyboard_input_task, "tab5_kb_ui", 4096, NULL, 5,
                    NULL) != pdPASS) {
        vQueueDelete(s_keyboard_input_queue);
        s_keyboard_input_queue = NULL;
        ESP_LOGE(TAG,
                 "Could not create keyboard input task; touchscreen keyboard remains available");
        return;
    }

    const esp_err_t keyboard_result = tab5_keyboard_input_start(
        on_hardware_keyboard_input, NULL);
    if (keyboard_result != ESP_OK) {
        ESP_LOGW(TAG,
                 "Official Tab5 keyboard unavailable; touchscreen keyboard remains enabled");
    }


}
