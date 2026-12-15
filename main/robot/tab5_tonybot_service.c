#include "tab5_tonybot_service.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "network/tab5_network_probe.h"

#define TAG "TAB5_TONYBOT"

#define TAB5_TONYBOT_ASYNC_STACK 4096U
#define TAB5_TONYBOT_REPLY_BUFFER_SIZE 64U
#define TAB5_TONYBOT_POLL_INTERVAL_MS 10U

static const char s_broadcast_ip[] = "255.255.255.255";

typedef enum {
    TAB5_TONYBOT_ASYNC_ACTION = 0,
    TAB5_TONYBOT_ASYNC_PROBE,
} tab5_tonybot_async_cmd_type_t;

typedef struct {
    tab5_tonybot_async_cmd_type_t type;
    int action_id;
} tab5_tonybot_async_cmd_t;

static SemaphoreHandle_t s_socket_mutex;
static tab5_tonybot_event_cb_t s_event_callback;
static void *s_event_user_data;
static int s_socket = -1;
static struct sockaddr_in s_destination;
static bool s_started;

static const char *action_result_name(tab5_tonybot_action_result_t result)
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

static esp_err_t ensure_socket_locked(void)
{
    if (s_socket >= 0) {
        return ESP_OK;
    }

    if (tab5_network_service_get_state() != TAB5_NETWORK_STATE_CONNECTED ||
        esp_netif_get_handle_from_ifkey("WIFI_STA_DEF") == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGW(TAG, "ROBOT_SOCKET_CREATE_FAILED errno=%d", errno);
        return ESP_FAIL;
    }

    int broadcast = 1;
    if (setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &broadcast,
                   sizeof(broadcast)) != 0) {
        ESP_LOGW(TAG, "ROBOT_SOCKET_BROADCAST_FAILED errno=%d", errno);
        close(sock);
        return ESP_FAIL;
    }

    memset(&s_destination, 0, sizeof(s_destination));
    s_destination.sin_family = AF_INET;
    s_destination.sin_port = htons(TAB5_TONYBOT_UDP_PORT);
    s_destination.sin_addr.s_addr = inet_addr(s_broadcast_ip);
    s_socket = sock;
    ESP_LOGD(TAG, "ROBOT_SOCKET_READY target=%s:%u", s_broadcast_ip,
             (unsigned)TAB5_TONYBOT_UDP_PORT);
    return ESP_OK;
}

static void close_socket_locked(void)
{
    if (s_socket >= 0) {
        close(s_socket);
        s_socket = -1;
    }
}

static void drain_socket_locked(void)
{
    char buffer[TAB5_TONYBOT_REPLY_BUFFER_SIZE];
    for (;;) {
        struct sockaddr_in from;
        socklen_t from_length = sizeof(from);
        const ssize_t received =
            recvfrom(s_socket, buffer, sizeof(buffer), MSG_DONTWAIT,
                     (struct sockaddr *)&from, &from_length);
        if (received <= 0) {
            break;
        }
    }
}

static esp_err_t send_text_locked(const char *text)
{
    if (s_socket < 0) {
        return ESP_ERR_INVALID_STATE;
    }

    const size_t length = strlen(text);
    const ssize_t sent =
        sendto(s_socket, text, length, 0,
               (struct sockaddr *)&s_destination, sizeof(s_destination));
    if (sent < 0 || (size_t)sent != length) {
        ESP_LOGW(TAG, "ROBOT_SEND_FAILED command=%s errno=%d", text, errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t send_action_locked(int action_id)
{
    if (action_id < TAB5_TONYBOT_ACTION_MIN ||
        action_id > TAB5_TONYBOT_ACTION_MAX) {
        return ESP_ERR_INVALID_ARG;
    }

    const esp_err_t socket_result = ensure_socket_locked();
    if (socket_result != ESP_OK) {
        return socket_result;
    }

    char command[16];
    (void)snprintf(command, sizeof(command), "A%d", action_id);
    drain_socket_locked();
    const esp_err_t send_result = send_text_locked(command);
    if (send_result == ESP_OK) {
        ESP_LOGI(TAG, "ROBOT_ACTION_SENT action=%d", action_id);
    }
    return send_result;
}

static char *trim_reply(char *text)
{
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') {
        ++text;
    }
    char *end = text + strlen(text);
    while (end > text &&
           (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' ||
            end[-1] == '\n')) {
        --end;
    }
    *end = '\0';
    return text;
}

static bool wait_for_ack_locked(uint32_t timeout_ms, bool *robot_error)
{
    const TickType_t start = xTaskGetTickCount();
    const TickType_t timeout_ticks = pdMS_TO_TICKS(timeout_ms);
    char buffer[TAB5_TONYBOT_REPLY_BUFFER_SIZE];

    for (;;) {
        struct sockaddr_in from;
        socklen_t from_length = sizeof(from);
        const ssize_t received =
            recvfrom(s_socket, buffer, sizeof(buffer) - 1U, MSG_DONTWAIT,
                     (struct sockaddr *)&from, &from_length);
        if (received > 0) {
            buffer[received] = '\0';
            const char *reply = trim_reply(buffer);
            if (strcmp(reply, "OK") == 0) {
                if (robot_error != NULL) {
                    *robot_error = false;
                }
                return true;
            }
            if (strcmp(reply, "ERR") == 0) {
                if (robot_error != NULL) {
                    *robot_error = true;
                }
                return true;
            }
        }

        if ((TickType_t)(xTaskGetTickCount() - start) >= timeout_ticks) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(TAB5_TONYBOT_POLL_INTERVAL_MS));
    }
}

static bool wait_for_probe_locked(uint32_t timeout_ms, char *robot_ip,
                                  size_t robot_ip_len)
{
    const TickType_t start = xTaskGetTickCount();
    const TickType_t timeout_ticks = pdMS_TO_TICKS(timeout_ms);
    char buffer[TAB5_TONYBOT_REPLY_BUFFER_SIZE];

    for (;;) {
        struct sockaddr_in from;
        socklen_t from_length = sizeof(from);
        const ssize_t received =
            recvfrom(s_socket, buffer, sizeof(buffer) - 1U, MSG_DONTWAIT,
                     (struct sockaddr *)&from, &from_length);
        if (received > 0) {
            buffer[received] = '\0';
            const char *reply = trim_reply(buffer);
            if (strncmp(reply, "TONYBOT|", 8) == 0 && reply[8] != '\0') {
                (void)snprintf(robot_ip, robot_ip_len, "%s", reply + 8);
                return true;
            }
        }

        if ((TickType_t)(xTaskGetTickCount() - start) >= timeout_ticks) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(TAB5_TONYBOT_POLL_INTERVAL_MS));
    }
}

static esp_err_t probe_locked(uint32_t timeout_ms, char *robot_ip,
                              size_t robot_ip_len, bool *found)
{
    if (robot_ip != NULL && robot_ip_len > 0) {
        robot_ip[0] = '\0';
    }
    if (found != NULL) {
        *found = false;
    }

    const esp_err_t socket_result = ensure_socket_locked();
    if (socket_result != ESP_OK) {
        return socket_result;
    }

    drain_socket_locked();
    const esp_err_t send_result = send_text_locked("P");
    if (send_result != ESP_OK) {
        return send_result;
    }

    if (robot_ip != NULL && robot_ip_len > 0) {
        *found = wait_for_probe_locked(timeout_ms, robot_ip, robot_ip_len);
    }
    return ESP_OK;
}

static void async_task(void *arg)
{
    tab5_tonybot_async_cmd_t *command = (tab5_tonybot_async_cmd_t *)arg;
    tab5_tonybot_event_t event;
    memset(&event, 0, sizeof(event));
    event.action_id = -1;

    xSemaphoreTake(s_socket_mutex, portMAX_DELAY);
    if (command->type == TAB5_TONYBOT_ASYNC_ACTION) {
        event.action_id = command->action_id;
        const esp_err_t result = send_action_locked(command->action_id);
        event.type = result == ESP_OK ? TAB5_TONYBOT_EVENT_ACTION_SENT
                                      : TAB5_TONYBOT_EVENT_ACTION_FAILED;
        event.error = result;
    } else {
        char robot_ip[TAB5_TONYBOT_ROBOT_IP_LEN];
        bool found = false;
        const esp_err_t result = probe_locked(
            TAB5_TONYBOT_ACK_TIMEOUT_MS, robot_ip, sizeof(robot_ip), &found);
        event.type = TAB5_TONYBOT_EVENT_PROBE_DONE;
        event.error = result;
        event.found = found;
        if (found) {
            (void)snprintf(event.robot_ip, sizeof(event.robot_ip), "%s",
                           robot_ip);
        }
        if (result == ESP_OK) {
            ESP_LOGI(TAG, "ROBOT_PROBE_RESULT found=%d ip=%s", found,
                     found ? event.robot_ip : "-");
        } else {
            ESP_LOGW(TAG, "ROBOT_PROBE_FAILED error=%s",
                     esp_err_to_name(result));
        }
    }
    close_socket_locked();
    xSemaphoreGive(s_socket_mutex);

    if (s_event_callback != NULL) {
        s_event_callback(&event, s_event_user_data);
    }
    free(command);
    vTaskDeleteWithCaps(NULL);
}

static esp_err_t start_async_command(tab5_tonybot_async_cmd_type_t type,
                                     int action_id)
{
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }

    tab5_tonybot_async_cmd_t *command = calloc(1, sizeof(*command));
    if (command == NULL) {
        return ESP_ERR_NO_MEM;
    }
    command->type = type;
    command->action_id = action_id;
    if (xTaskCreateWithCaps(async_task, "tab5_tonybot",
                            TAB5_TONYBOT_ASYNC_STACK, command, 4, NULL,
                            MALLOC_CAP_SPIRAM) != pdPASS) {
        free(command);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t tab5_tonybot_service_start(tab5_tonybot_event_cb_t callback,
                                     void *user_data)
{
    if (s_started) {
        s_event_callback = callback;
        s_event_user_data = user_data;
        return ESP_OK;
    }

    s_socket_mutex = xSemaphoreCreateMutex();
    if (s_socket_mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }

    s_event_callback = callback;
    s_event_user_data = user_data;
    s_started = true;
    ESP_LOGI(TAG, "ROBOT_SERVICE_READY target=%s:%u", s_broadcast_ip,
             (unsigned)TAB5_TONYBOT_UDP_PORT);
    return ESP_OK;
}

esp_err_t tab5_tonybot_send_action_async(int action_id)
{
    if (action_id < TAB5_TONYBOT_ACTION_MIN ||
        action_id > TAB5_TONYBOT_ACTION_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    return start_async_command(TAB5_TONYBOT_ASYNC_ACTION, action_id);
}

esp_err_t tab5_tonybot_probe_async(void)
{
    return start_async_command(TAB5_TONYBOT_ASYNC_PROBE, -1);
}

tab5_tonybot_action_result_t
tab5_tonybot_send_action_and_wait(int action_id, uint32_t timeout_ms)
{
    if (action_id < TAB5_TONYBOT_ACTION_MIN ||
        action_id > TAB5_TONYBOT_ACTION_MAX) {
        return TAB5_TONYBOT_ACTION_INVALID_ARGUMENT;
    }
    if (!s_started) {
        return TAB5_TONYBOT_ACTION_NOT_READY;
    }

    xSemaphoreTake(s_socket_mutex, portMAX_DELAY);
    const esp_err_t socket_result = ensure_socket_locked();
    tab5_tonybot_action_result_t result;
    if (socket_result != ESP_OK) {
        result = socket_result == ESP_ERR_INVALID_STATE
                     ? TAB5_TONYBOT_ACTION_NOT_READY
                     : TAB5_TONYBOT_ACTION_SEND_FAILED;
    } else {
        char command[16];
        (void)snprintf(command, sizeof(command), "A%d", action_id);
        drain_socket_locked();
        const esp_err_t send_result = send_text_locked(command);
        if (send_result != ESP_OK) {
            result = TAB5_TONYBOT_ACTION_SEND_FAILED;
        } else {
            bool robot_error = false;
            if (!wait_for_ack_locked(timeout_ms, &robot_error)) {
                result = TAB5_TONYBOT_ACTION_NO_REPLY;
            } else {
                result = robot_error ? TAB5_TONYBOT_ACTION_ERR
                                     : TAB5_TONYBOT_ACTION_OK;
            }
        }
    }
    close_socket_locked();
    xSemaphoreGive(s_socket_mutex);

    ESP_LOGI(TAG, "ROBOT_ACTION_WAIT action=%d result=%s", action_id,
             action_result_name(result));
    return result;
}

esp_err_t tab5_tonybot_probe_and_wait(uint32_t timeout_ms, char *robot_ip,
                                      size_t robot_ip_len, bool *found)
{
    if (robot_ip == NULL || robot_ip_len == 0 || found == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    robot_ip[0] = '\0';
    *found = false;
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }

    xSemaphoreTake(s_socket_mutex, portMAX_DELAY);
    const esp_err_t result =
        probe_locked(timeout_ms, robot_ip, robot_ip_len, found);
    close_socket_locked();
    xSemaphoreGive(s_socket_mutex);

    if (result == ESP_OK) {
        ESP_LOGI(TAG, "ROBOT_PROBE_WAIT found=%d ip=%s", *found,
                 *found ? robot_ip : "-");
    } else {
        ESP_LOGW(TAG, "ROBOT_PROBE_WAIT error=%s", esp_err_to_name(result));
    }
    return result;
}
