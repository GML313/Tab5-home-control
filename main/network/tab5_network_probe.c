#include "tab5_network_probe.h"

#include <string.h>

#include "bsp/esp-bsp.h"
#include "eh_host_event.h"
#include "esp_event.h"
#include "esp_hosted.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#define CP_READY_BIT                    BIT0
#define CP_READY_TIMEOUT_MS             12000
#define NETWORK_SERVICE_TASK_STACK      8192
#define NETWORK_SERVICE_TASK_PRIORITY   5
#define NETWORK_COMMAND_QUEUE_LENGTH    16
#define WIFI_CREDENTIALS_NAMESPACE      "tab5_wifi"
#define WIFI_CREDENTIALS_SSID_KEY       "ssid"
#define WIFI_CREDENTIALS_PASSWORD_KEY   "password"

static const char *TAG = "TAB5_NETWORK";

typedef enum {
    COMMAND_INITIALIZE = 0,
    COMMAND_SCAN,
    COMMAND_CONNECT,
    COMMAND_CONNECT_SAVED,
    COMMAND_DISCONNECT,
    COMMAND_CLEAR_CREDENTIALS,
    COMMAND_WIFI_SCAN_DONE,
    COMMAND_WIFI_DISCONNECTED,
    COMMAND_IP_GOT,
} network_command_type_t;

typedef struct {
    network_command_type_t type;
    union {
        struct {
            char ssid[TAB5_NETWORK_SSID_MAX_LEN + 1U];
            char password[TAB5_NETWORK_PASSWORD_MAX_LEN + 1U];
            bool remember_credentials;
        } credentials;
        int32_t disconnect_reason;
        esp_netif_ip_info_t ip_info;
    } data;
} network_command_t;

static EventGroupHandle_t s_cp_events;
static QueueHandle_t s_command_queue;
static TaskHandle_t s_service_task;
static esp_netif_t *s_wifi_netif;

static bool s_service_starting;
static bool s_service_started;
static bool s_hosted_started;
static bool s_wifi_handlers_registered;
static bool s_remember_active_credentials;
static char s_active_ssid[TAB5_NETWORK_SSID_MAX_LEN + 1U];
static char s_active_password[TAB5_NETWORK_PASSWORD_MAX_LEN + 1U];
static tab5_network_access_point_t s_access_points[TAB5_NETWORK_MAX_ACCESS_POINTS];
static size_t s_access_point_count;
static bool s_access_points_truncated;
static tab5_network_state_t s_state = TAB5_NETWORK_STATE_STOPPED;
static tab5_network_state_t s_scan_return_state = TAB5_NETWORK_STATE_READY;
static tab5_network_event_handler_t s_event_handler;
static void *s_event_context;

static portMUX_TYPE s_lifecycle_mux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_state_mux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_event_handler_mux = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE s_access_points_mux = portMUX_INITIALIZER_UNLOCKED;

static void network_service_task(void *arg);

static tab5_network_state_t get_state(void)
{
    tab5_network_state_t state;

    taskENTER_CRITICAL(&s_state_mux);
    state = s_state;
    taskEXIT_CRITICAL(&s_state_mux);
    return state;
}

static void set_state(tab5_network_state_t state)
{
    taskENTER_CRITICAL(&s_state_mux);
    s_state = state;
    taskEXIT_CRITICAL(&s_state_mux);
}

static void emit_event(const tab5_network_event_t *event)
{
    tab5_network_event_handler_t handler;
    void *context;

    taskENTER_CRITICAL(&s_event_handler_mux);
    handler = s_event_handler;
    context = s_event_context;
    taskEXIT_CRITICAL(&s_event_handler_mux);

    if (handler != NULL) {
        handler(event, context);
    }
}

static void emit_simple_event(tab5_network_event_type_t type,
                              tab5_network_operation_t operation,
                              esp_err_t error)
{
    const tab5_network_event_t event = {
        .type = type,
        .operation = operation,
        .error = error,
    };
    emit_event(&event);
}

static void emit_operation_failure(tab5_network_operation_t operation,
                                   esp_err_t error)
{
    tab5_network_event_t event = {
        .type = TAB5_NETWORK_EVENT_OPERATION_FAILED,
        .operation = operation,
        .error = error,
    };
    emit_event(&event);
}

static esp_err_t enqueue_command(const network_command_t *command)
{
    QueueHandle_t queue;
    bool started;

    taskENTER_CRITICAL(&s_lifecycle_mux);
    queue = s_command_queue;
    started = s_service_started;
    taskEXIT_CRITICAL(&s_lifecycle_mux);

    if (!started || queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xQueueSend(queue, command, 0) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

static void on_hosted_event(void *arg, esp_event_base_t event_base,
                            int32_t event_id, void *event_data)
{
    (void)arg;
    (void)event_data;

    if (event_base == EH_HOST_EVENT && event_id == EH_HOST_EVENT_CP_INIT &&
        s_cp_events != NULL) {
        xEventGroupSetBits(s_cp_events, CP_READY_BIT);
    }
}

static void on_wifi_event(void *arg, esp_event_base_t event_base,
                          int32_t event_id, void *event_data)
{
    (void)arg;

    network_command_t command = {0};
    bool enqueue = false;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_SCAN_DONE) {
        command.type = COMMAND_WIFI_SCAN_DONE;
        enqueue = true;
    } else if (event_base == WIFI_EVENT &&
               event_id == WIFI_EVENT_STA_DISCONNECTED && event_data != NULL) {
        const wifi_event_sta_disconnected_t *disconnected = event_data;
        command.type = COMMAND_WIFI_DISCONNECTED;
        command.data.disconnect_reason = disconnected->reason;
        enqueue = true;
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP &&
               event_data != NULL) {
        const ip_event_got_ip_t *got_ip = event_data;
        command.type = COMMAND_IP_GOT;
        command.data.ip_info = got_ip->ip_info;
        enqueue = true;
    }

    if (enqueue && s_command_queue != NULL &&
        xQueueSend(s_command_queue, &command, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Wi-Fi event queue is full; event %ld was not queued",
                 (long)event_id);
    }
}

static esp_err_t init_nvs_without_erasing(void)
{
    const esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGE(TAG, "NVS maintenance is required; existing settings were not erased");
        return err;
    }
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "NVS init failed: %s (0x%x)", esp_err_to_name(err),
                 (unsigned)err);
        return err;
    }
    return ESP_OK;
}

static esp_err_t init_event_and_netif(void)
{
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "default event loop init failed: %s", esp_err_to_name(err));
        return err;
    }

    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "network interface init failed: %s", esp_err_to_name(err));
        return err;
    }

    if (s_wifi_netif == NULL) {
        s_wifi_netif = esp_netif_create_default_wifi_sta();
        if (s_wifi_netif == NULL) {
            ESP_LOGE(TAG, "could not create the default Wi-Fi station interface");
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

static esp_err_t start_hosted_link(void)
{
    if (s_hosted_started) {
        return ESP_OK;
    }

    if (s_cp_events == NULL) {
        s_cp_events = xEventGroupCreate();
        if (s_cp_events == NULL) {
            ESP_LOGE(TAG, "could not create coprocessor event group");
            return ESP_ERR_NO_MEM;
        }
    }
    xEventGroupClearBits(s_cp_events, CP_READY_BIT);

    esp_err_t err = esp_event_handler_register(EH_HOST_EVENT,
                                               EH_HOST_EVENT_CP_INIT,
                                               on_hosted_event, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "could not register Hosted event handler: %s",
                 esp_err_to_name(err));
        return err;
    }

    const int init_result = esp_hosted_init();
    if (init_result != 0) {
        ESP_LOGE(TAG, "ESP-Hosted init failed: %d", init_result);
        (void)esp_event_handler_unregister(EH_HOST_EVENT, EH_HOST_EVENT_CP_INIT,
                                           on_hosted_event);
        return ESP_FAIL;
    }

    const int connect_result = esp_hosted_connect_to_slave();
    if (connect_result != 0) {
        ESP_LOGE(TAG, "ESP-Hosted connect failed: %d", connect_result);
        (void)esp_hosted_deinit();
        (void)esp_event_handler_unregister(EH_HOST_EVENT, EH_HOST_EVENT_CP_INIT,
                                           on_hosted_event);
        return ESP_FAIL;
    }

    const EventBits_t bits = xEventGroupWaitBits(s_cp_events, CP_READY_BIT,
                                                 pdTRUE, pdFALSE,
                                                 pdMS_TO_TICKS(CP_READY_TIMEOUT_MS));
    if ((bits & CP_READY_BIT) == 0) {
        ESP_LOGE(TAG, "ESP32-C6 did not initialize within %u ms",
                 (unsigned)CP_READY_TIMEOUT_MS);
        (void)esp_hosted_deinit();
        (void)esp_event_handler_unregister(EH_HOST_EVENT, EH_HOST_EVENT_CP_INIT,
                                           on_hosted_event);
        return ESP_ERR_TIMEOUT;
    }

    s_hosted_started = true;
    return ESP_OK;
}

static esp_err_t register_wifi_handlers(void)
{
    if (s_wifi_handlers_registered) {
        return ESP_OK;
    }

    esp_err_t err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                               on_wifi_event, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "could not register Wi-Fi event handler: %s",
                 esp_err_to_name(err));
        return err;
    }

    err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                     on_wifi_event, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "could not register IP event handler: %s",
                 esp_err_to_name(err));
        (void)esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                           on_wifi_event);
        return err;
    }

    s_wifi_handlers_registered = true;
    return ESP_OK;
}

static esp_err_t initialize_service(void)
{
    esp_err_t err = init_nvs_without_erasing();
    if (err != ESP_OK) {
        return err;
    }

    err = init_event_and_netif();
    if (err != ESP_OK) {
        return err;
    }

    err = bsp_feature_enable(BSP_FEATURE_WIFI, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "could not enable Tab5 Wi-Fi power: %s", esp_err_to_name(err));
        return err;
    }
    vTaskDelay(pdMS_TO_TICKS(100));

    err = start_hosted_link();
    if (err != ESP_OK) {
        (void)bsp_feature_enable(BSP_FEATURE_WIFI, false);
        return err;
    }

    const wifi_init_config_t wifi_init_config = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&wifi_init_config);
    if (err != ESP_OK && err != ESP_ERR_WIFI_INIT_STATE) {
        ESP_LOGE(TAG, "remote Wi-Fi init failed: %s (0x%x)",
                 esp_err_to_name(err), (unsigned)err);
        return err;
    }

    /* Keep credentials in RAM unless this API explicitly saves them to NVS. */
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "could not keep Wi-Fi configuration in RAM: %s",
                 esp_err_to_name(err));
        return err;
    }

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "station mode setup failed: %s", esp_err_to_name(err));
        return err;
    }

    err = register_wifi_handlers();
    if (err != ESP_OK) {
        return err;
    }

    err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "remote Wi-Fi start failed: %s (0x%x)",
                 esp_err_to_name(err), (unsigned)err);
        return err;
    }

    return ESP_OK;
}

static bool copy_bounded_string(char *destination, size_t destination_size,
                                const char *source, size_t maximum_length,
                                bool allow_empty)
{
    size_t length = 0;

    if (destination == NULL || source == NULL || destination_size == 0) {
        return false;
    }
    while (length <= maximum_length && source[length] != '\0') {
        ++length;
    }
    if (length > maximum_length || (!allow_empty && length == 0) ||
        length >= destination_size) {
        return false;
    }

    memcpy(destination, source, length);
    destination[length] = '\0';
    return true;
}

static esp_err_t save_credentials(const char *ssid, const char *password)
{
    esp_err_t err = init_nvs_without_erasing();
    if (err != ESP_OK) {
        return err;
    }

    nvs_handle_t handle;
    err = nvs_open(WIFI_CREDENTIALS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    err = nvs_set_str(handle, WIFI_CREDENTIALS_SSID_KEY, ssid);
    if (err == ESP_OK) {
        err = nvs_set_str(handle, WIFI_CREDENTIALS_PASSWORD_KEY, password);
    }
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static esp_err_t load_credentials(char *ssid, size_t ssid_size,
                                  char *password, size_t password_size)
{
    esp_err_t err = init_nvs_without_erasing();
    if (err != ESP_OK) {
        return err;
    }

    nvs_handle_t handle;
    err = nvs_open(WIFI_CREDENTIALS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err;
    }

    size_t stored_ssid_size = ssid_size;
    size_t stored_password_size = password_size;
    err = nvs_get_str(handle, WIFI_CREDENTIALS_SSID_KEY, ssid,
                      &stored_ssid_size);
    if (err == ESP_OK) {
        err = nvs_get_str(handle, WIFI_CREDENTIALS_PASSWORD_KEY, password,
                          &stored_password_size);
    }
    nvs_close(handle);

    if (err == ESP_OK &&
        (stored_ssid_size < 2U ||
         stored_ssid_size > TAB5_NETWORK_SSID_MAX_LEN + 1U ||
         stored_password_size == 0U ||
         stored_password_size > TAB5_NETWORK_PASSWORD_MAX_LEN + 1U ||
         ssid[stored_ssid_size - 1U] != '\0' ||
         password[stored_password_size - 1U] != '\0')) {
        err = ESP_ERR_INVALID_SIZE;
    }
    return err;
}

static esp_err_t clear_credentials(void)
{
    esp_err_t err = init_nvs_without_erasing();
    if (err != ESP_OK) {
        return err;
    }

    nvs_handle_t handle;
    err = nvs_open(WIFI_CREDENTIALS_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }

    bool changed = false;
    esp_err_t ssid_err = nvs_erase_key(handle, WIFI_CREDENTIALS_SSID_KEY);
    if (ssid_err == ESP_OK) {
        changed = true;
    } else if (ssid_err != ESP_ERR_NVS_NOT_FOUND) {
        err = ssid_err;
    }

    esp_err_t password_err = nvs_erase_key(handle, WIFI_CREDENTIALS_PASSWORD_KEY);
    if (err == ESP_OK && password_err == ESP_OK) {
        changed = true;
    } else if (err == ESP_OK && password_err != ESP_ERR_NVS_NOT_FOUND) {
        err = password_err;
    }

    if (err == ESP_OK && changed) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static void fail_operation(tab5_network_operation_t operation, esp_err_t error)
{
    emit_operation_failure(operation, error);
}

static void handle_scan_request(void)
{
    const tab5_network_state_t state = get_state();
    if (state != TAB5_NETWORK_STATE_READY &&
        state != TAB5_NETWORK_STATE_DISCONNECTED) {
        fail_operation(TAB5_NETWORK_OPERATION_SCAN, ESP_ERR_INVALID_STATE);
        return;
    }

    const wifi_scan_config_t scan_config = {0};
    const esp_err_t err = esp_wifi_scan_start(&scan_config, false);
    if (err != ESP_OK) {
        fail_operation(TAB5_NETWORK_OPERATION_SCAN, err);
        return;
    }

    s_scan_return_state = state;
    set_state(TAB5_NETWORK_STATE_SCANNING);
}

static void handle_connect_request(const char *ssid, const char *password,
                                  bool remember_credentials)
{
    const tab5_network_state_t state = get_state();
    if (state != TAB5_NETWORK_STATE_READY &&
        state != TAB5_NETWORK_STATE_DISCONNECTED) {
        fail_operation(TAB5_NETWORK_OPERATION_CONNECT, ESP_ERR_INVALID_STATE);
        return;
    }

    wifi_config_t wifi_config = {0};
    const size_t ssid_length = strlen(ssid);
    const size_t password_length = strlen(password);
    memcpy(wifi_config.sta.ssid, ssid, ssid_length);
    memcpy(wifi_config.sta.password, password, password_length);

    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    memset(&wifi_config, 0, sizeof(wifi_config));
    if (err == ESP_OK) {
        err = esp_wifi_connect();
    }
    if (err != ESP_OK) {
        memset(s_active_password, 0, sizeof(s_active_password));
        s_active_ssid[0] = '\0';
        s_remember_active_credentials = false;
        fail_operation(TAB5_NETWORK_OPERATION_CONNECT, err);
        return;
    }

    memcpy(s_active_ssid, ssid, ssid_length + 1U);
    if (remember_credentials) {
        memcpy(s_active_password, password, password_length + 1U);
    } else {
        memset(s_active_password, 0, sizeof(s_active_password));
    }
    s_remember_active_credentials = remember_credentials;
    set_state(TAB5_NETWORK_STATE_CONNECTING);

    tab5_network_event_t event = {
        .type = TAB5_NETWORK_EVENT_CONNECTING,
        .operation = TAB5_NETWORK_OPERATION_CONNECT,
    };
    memcpy(event.ssid, ssid, ssid_length + 1U);
    emit_event(&event);
}

static void handle_scan_done(void)
{
    if (get_state() != TAB5_NETWORK_STATE_SCANNING) {
        return;
    }

    uint16_t access_point_count = 0;
    esp_err_t err = esp_wifi_scan_get_ap_num(&access_point_count);
    set_state(s_scan_return_state);
    if (err != ESP_OK) {
        fail_operation(TAB5_NETWORK_OPERATION_SCAN, err);
        return;
    }

    wifi_ap_record_t records[TAB5_NETWORK_MAX_ACCESS_POINTS] = {0};
    uint16_t records_to_read = access_point_count;
    if (records_to_read > TAB5_NETWORK_MAX_ACCESS_POINTS) {
        records_to_read = TAB5_NETWORK_MAX_ACCESS_POINTS;
    }
    if (records_to_read > 0) {
        err = esp_wifi_scan_get_ap_records(&records_to_read, records);
        if (err != ESP_OK) {
            fail_operation(TAB5_NETWORK_OPERATION_SCAN, err);
            return;
        }
    }

    tab5_network_access_point_t access_points[TAB5_NETWORK_MAX_ACCESS_POINTS] = {0};
    for (size_t i = 0; i < records_to_read; ++i) {
        size_t ssid_length = strnlen((const char *)records[i].ssid,
                                     sizeof(records[i].ssid));
        if (ssid_length > TAB5_NETWORK_SSID_MAX_LEN) {
            ssid_length = TAB5_NETWORK_SSID_MAX_LEN;
        }
        memcpy(access_points[i].ssid, records[i].ssid, ssid_length);
        access_points[i].ssid[ssid_length] = '\0';
        access_points[i].rssi = records[i].rssi;
        access_points[i].secured = records[i].authmode != WIFI_AUTH_OPEN;
    }

    taskENTER_CRITICAL(&s_access_points_mux);
    memcpy(s_access_points, access_points, sizeof(s_access_points));
    s_access_point_count = records_to_read;
    s_access_points_truncated = access_point_count > records_to_read;
    taskEXIT_CRITICAL(&s_access_points_mux);

    tab5_network_event_t event = {
        .type = TAB5_NETWORK_EVENT_SCAN_COMPLETE,
        .operation = TAB5_NETWORK_OPERATION_SCAN,
        .access_point_count = access_point_count,
    };
    emit_event(&event);
    ESP_LOGI(TAG, "WIFI_SCAN_COMPLETE access_points=%u",
             (unsigned)access_point_count);
}

static void handle_disconnected(int32_t reason)
{
    const tab5_network_state_t previous_state = get_state();
    if (previous_state == TAB5_NETWORK_STATE_SCANNING) {
        return;
    }

    set_state(TAB5_NETWORK_STATE_DISCONNECTED);
    const bool was_connecting = previous_state == TAB5_NETWORK_STATE_CONNECTING;
    const bool was_disconnecting = previous_state == TAB5_NETWORK_STATE_DISCONNECTING;

    if (was_connecting) {
        tab5_network_event_t event = {
            .type = TAB5_NETWORK_EVENT_CONNECT_FAILED,
            .operation = TAB5_NETWORK_OPERATION_CONNECT,
            .error = ESP_FAIL,
            .disconnect_reason = reason,
        };
        memcpy(event.ssid, s_active_ssid, sizeof(event.ssid));
        emit_event(&event);
    }

    memset(s_active_password, 0, sizeof(s_active_password));
    s_remember_active_credentials = false;

    tab5_network_event_t event = {
        .type = TAB5_NETWORK_EVENT_DISCONNECTED,
        .operation = was_disconnecting ? TAB5_NETWORK_OPERATION_DISCONNECT
                                       : TAB5_NETWORK_OPERATION_NONE,
        .disconnect_reason = reason,
    };
    memcpy(event.ssid, s_active_ssid, sizeof(event.ssid));
    emit_event(&event);
}

static void handle_got_ip(const esp_netif_ip_info_t *ip_info)
{
    const tab5_network_state_t previous_state = get_state();
    if (previous_state != TAB5_NETWORK_STATE_CONNECTING &&
        previous_state != TAB5_NETWORK_STATE_CONNECTED) {
        return;
    }

    set_state(TAB5_NETWORK_STATE_CONNECTED);
    esp_err_t storage_error = ESP_OK;
    if (s_remember_active_credentials) {
        storage_error = save_credentials(s_active_ssid, s_active_password);
        if (storage_error == ESP_OK) {
            emit_simple_event(TAB5_NETWORK_EVENT_CREDENTIALS_SAVED,
                              TAB5_NETWORK_OPERATION_SAVE_CREDENTIALS, ESP_OK);
        } else {
            ESP_LOGW(TAG, "connected, but saved credentials could not be stored: %s",
                     esp_err_to_name(storage_error));
            emit_simple_event(TAB5_NETWORK_EVENT_CREDENTIALS_SAVE_FAILED,
                              TAB5_NETWORK_OPERATION_SAVE_CREDENTIALS,
                              storage_error);
        }
    }
    memset(s_active_password, 0, sizeof(s_active_password));
    s_remember_active_credentials = false;

    tab5_network_event_t event = {
        .type = TAB5_NETWORK_EVENT_GOT_IP,
        .operation = TAB5_NETWORK_OPERATION_CONNECT,
        .storage_error = storage_error,
    };
    if (ip_info != NULL) {
        event.ip_info = *ip_info;
    }
    memcpy(event.ssid, s_active_ssid, sizeof(event.ssid));
    emit_event(&event);
    ESP_LOGI(TAG, "Wi-Fi station obtained an IP address");
}

static void handle_disconnect_request(void)
{
    const tab5_network_state_t state = get_state();
    if (state != TAB5_NETWORK_STATE_CONNECTED &&
        state != TAB5_NETWORK_STATE_CONNECTING) {
        fail_operation(TAB5_NETWORK_OPERATION_DISCONNECT,
                       ESP_ERR_INVALID_STATE);
        return;
    }

    set_state(TAB5_NETWORK_STATE_DISCONNECTING);
    const esp_err_t err = esp_wifi_disconnect();
    if (err != ESP_OK) {
        set_state(state);
        fail_operation(TAB5_NETWORK_OPERATION_DISCONNECT, err);
    }
}

static void handle_clear_credentials(void)
{
    const esp_err_t err = clear_credentials();
    if (err == ESP_OK) {
        emit_simple_event(TAB5_NETWORK_EVENT_CREDENTIALS_CLEARED,
                          TAB5_NETWORK_OPERATION_CLEAR_CREDENTIALS, ESP_OK);
    } else {
        fail_operation(TAB5_NETWORK_OPERATION_CLEAR_CREDENTIALS, err);
    }
}

static void handle_connect_saved(void)
{
    char ssid[TAB5_NETWORK_SSID_MAX_LEN + 1U] = {0};
    char password[TAB5_NETWORK_PASSWORD_MAX_LEN + 1U] = {0};
    const esp_err_t err = load_credentials(ssid, sizeof(ssid), password,
                                           sizeof(password));
    if (err != ESP_OK) {
        memset(password, 0, sizeof(password));
        fail_operation(TAB5_NETWORK_OPERATION_LOAD_CREDENTIALS, err);
        return;
    }

    handle_connect_request(ssid, password, false);
    memset(password, 0, sizeof(password));
}

static void handle_command(network_command_t *command)
{
    switch (command->type) {
    case COMMAND_INITIALIZE: {
        set_state(TAB5_NETWORK_STATE_STARTING);
        const esp_err_t err = initialize_service();
        if (err == ESP_OK) {
            set_state(TAB5_NETWORK_STATE_READY);
            ESP_LOGI(TAG, "ESP-Hosted Wi-Fi service is ready");
            emit_simple_event(TAB5_NETWORK_EVENT_SERVICE_READY,
                              TAB5_NETWORK_OPERATION_START, ESP_OK);
        } else {
            set_state(TAB5_NETWORK_STATE_FAILED);
            emit_simple_event(TAB5_NETWORK_EVENT_SERVICE_FAILED,
                              TAB5_NETWORK_OPERATION_START, err);
        }
        break;
    }
    case COMMAND_SCAN:
        handle_scan_request();
        break;
    case COMMAND_CONNECT:
        handle_connect_request(command->data.credentials.ssid,
                               command->data.credentials.password,
                               command->data.credentials.remember_credentials);
        memset(command->data.credentials.password, 0,
               sizeof(command->data.credentials.password));
        break;
    case COMMAND_CONNECT_SAVED:
        handle_connect_saved();
        break;
    case COMMAND_DISCONNECT:
        handle_disconnect_request();
        break;
    case COMMAND_CLEAR_CREDENTIALS:
        handle_clear_credentials();
        break;
    case COMMAND_WIFI_SCAN_DONE:
        handle_scan_done();
        break;
    case COMMAND_WIFI_DISCONNECTED:
        handle_disconnected(command->data.disconnect_reason);
        break;
    case COMMAND_IP_GOT:
        handle_got_ip(&command->data.ip_info);
        break;
    default:
        ESP_LOGW(TAG, "ignoring unknown network command %d", (int)command->type);
        break;
    }
}

static void network_service_task(void *arg)
{
    (void)arg;
    network_command_t command;

    for (;;) {
        if (xQueueReceive(s_command_queue, &command, portMAX_DELAY) == pdTRUE) {
            handle_command(&command);
            memset(&command, 0, sizeof(command));
        }
    }
}

esp_err_t tab5_network_service_start(tab5_network_event_handler_t event_handler,
                                     void *event_context)
{
    if (event_handler != NULL || event_context != NULL) {
        tab5_network_service_set_event_handler(event_handler, event_context);
    }

    taskENTER_CRITICAL(&s_lifecycle_mux);
    if (s_service_started || s_service_starting) {
        taskEXIT_CRITICAL(&s_lifecycle_mux);
        return ESP_OK;
    }
    s_service_starting = true;
    taskEXIT_CRITICAL(&s_lifecycle_mux);

    QueueHandle_t queue = xQueueCreate(NETWORK_COMMAND_QUEUE_LENGTH,
                                       sizeof(network_command_t));
    if (queue == NULL) {
        taskENTER_CRITICAL(&s_lifecycle_mux);
        s_service_starting = false;
        taskEXIT_CRITICAL(&s_lifecycle_mux);
        set_state(TAB5_NETWORK_STATE_FAILED);
        return ESP_ERR_NO_MEM;
    }

    taskENTER_CRITICAL(&s_lifecycle_mux);
    s_command_queue = queue;
    taskEXIT_CRITICAL(&s_lifecycle_mux);
    set_state(TAB5_NETWORK_STATE_STARTING);

    const BaseType_t task_result = xTaskCreate(network_service_task,
                                               "tab5_wifi_svc",
                                               NETWORK_SERVICE_TASK_STACK,
                                               NULL,
                                               NETWORK_SERVICE_TASK_PRIORITY,
                                               &s_service_task);
    if (task_result != pdPASS) {
        taskENTER_CRITICAL(&s_lifecycle_mux);
        s_command_queue = NULL;
        s_service_starting = false;
        taskEXIT_CRITICAL(&s_lifecycle_mux);
        vQueueDelete(queue);
        set_state(TAB5_NETWORK_STATE_FAILED);
        return ESP_ERR_NO_MEM;
    }

    network_command_t initialize_command = {
        .type = COMMAND_INITIALIZE,
    };
    if (xQueueSend(queue, &initialize_command, 0) != pdTRUE) {
        vTaskDelete(s_service_task);
        taskENTER_CRITICAL(&s_lifecycle_mux);
        s_command_queue = NULL;
        s_service_task = NULL;
        s_service_starting = false;
        taskEXIT_CRITICAL(&s_lifecycle_mux);
        vQueueDelete(queue);
        set_state(TAB5_NETWORK_STATE_FAILED);
        return ESP_FAIL;
    }

    taskENTER_CRITICAL(&s_lifecycle_mux);
    s_service_started = true;
    s_service_starting = false;
    taskEXIT_CRITICAL(&s_lifecycle_mux);
    return ESP_OK;
}

void tab5_network_service_set_event_handler(
    tab5_network_event_handler_t event_handler, void *event_context)
{
    taskENTER_CRITICAL(&s_event_handler_mux);
    s_event_handler = event_handler;
    s_event_context = event_context;
    taskEXIT_CRITICAL(&s_event_handler_mux);
}

tab5_network_state_t tab5_network_service_get_state(void)
{
    return get_state();
}

esp_err_t tab5_network_get_access_points(
    tab5_network_access_point_t *access_points, size_t capacity,
    size_t *count, bool *truncated)
{
    if (count == NULL || truncated == NULL ||
        (capacity > 0 && access_points == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }

    taskENTER_CRITICAL(&s_access_points_mux);
    const size_t copied = s_access_point_count < capacity
                              ? s_access_point_count
                              : capacity;
    if (copied > 0) {
        memcpy(access_points, s_access_points,
               copied * sizeof(s_access_points[0]));
    }
    *count = copied;
    *truncated = s_access_points_truncated || copied < s_access_point_count;
    taskEXIT_CRITICAL(&s_access_points_mux);
    return ESP_OK;
}

esp_err_t tab5_network_scan(void)
{
    const network_command_t command = {
        .type = COMMAND_SCAN,
    };
    return enqueue_command(&command);
}

esp_err_t tab5_network_connect(const char *ssid, const char *password,
                               bool remember_credentials)
{
    if (ssid == NULL || password == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    network_command_t command = {
        .type = COMMAND_CONNECT,
    };
    if (!copy_bounded_string(command.data.credentials.ssid,
                             sizeof(command.data.credentials.ssid), ssid,
                             TAB5_NETWORK_SSID_MAX_LEN, false) ||
        !copy_bounded_string(command.data.credentials.password,
                             sizeof(command.data.credentials.password), password,
                             TAB5_NETWORK_PASSWORD_MAX_LEN, true)) {
        memset(command.data.credentials.password, 0,
               sizeof(command.data.credentials.password));
        return ESP_ERR_INVALID_ARG;
    }
    command.data.credentials.remember_credentials = remember_credentials;
    const esp_err_t err = enqueue_command(&command);
    memset(command.data.credentials.password, 0,
           sizeof(command.data.credentials.password));
    return err;
}

esp_err_t tab5_network_connect_saved(void)
{
    const network_command_t command = {
        .type = COMMAND_CONNECT_SAVED,
    };
    return enqueue_command(&command);
}

esp_err_t tab5_network_disconnect(void)
{
    const network_command_t command = {
        .type = COMMAND_DISCONNECT,
    };
    return enqueue_command(&command);
}

esp_err_t tab5_network_clear_saved_credentials(void)
{
    const network_command_t command = {
        .type = COMMAND_CLEAR_CREDENTIALS,
    };
    return enqueue_command(&command);
}
