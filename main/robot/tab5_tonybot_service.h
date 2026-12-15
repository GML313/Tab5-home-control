#ifndef TAB5_TONYBOT_SERVICE_H
#define TAB5_TONYBOT_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TAB5_TONYBOT_UDP_PORT 5005U
#define TAB5_TONYBOT_ACTION_MIN 0
#define TAB5_TONYBOT_ACTION_MAX 158
#define TAB5_TONYBOT_ACTION_DEFAULT 150
#define TAB5_TONYBOT_ACK_TIMEOUT_MS 800U
#define TAB5_TONYBOT_ROBOT_IP_LEN 16U

typedef enum {
    TAB5_TONYBOT_ACTION_OK = 0,
    TAB5_TONYBOT_ACTION_ERR,
    TAB5_TONYBOT_ACTION_NO_REPLY,
    TAB5_TONYBOT_ACTION_NOT_READY,
    TAB5_TONYBOT_ACTION_SEND_FAILED,
    TAB5_TONYBOT_ACTION_INVALID_ARGUMENT,
} tab5_tonybot_action_result_t;

typedef enum {
    TAB5_TONYBOT_EVENT_ACTION_SENT = 0,
    TAB5_TONYBOT_EVENT_ACTION_FAILED,
    TAB5_TONYBOT_EVENT_PROBE_DONE,
} tab5_tonybot_event_type_t;

typedef struct {
    tab5_tonybot_event_type_t type;
    int action_id;
    esp_err_t error;
    bool found;
    char robot_ip[TAB5_TONYBOT_ROBOT_IP_LEN];
} tab5_tonybot_event_t;

/**
 * Asynchronous events are emitted from a short-lived helper task. Keep the
 * callback short and do not call the synchronous APIs from it.
 */
typedef void (*tab5_tonybot_event_cb_t)(const tab5_tonybot_event_t *event,
                                        void *user_data);

/** Start the single UDP sender used by both the UI and the MCP tools. */
esp_err_t tab5_tonybot_service_start(tab5_tonybot_event_cb_t callback,
                                     void *user_data);

/** Queue an action without waiting for the robot acknowledgement. */
esp_err_t tab5_tonybot_send_action_async(int action_id);

/** Queue a robot probe. The result arrives as TAB5_TONYBOT_EVENT_PROBE_DONE. */
esp_err_t tab5_tonybot_probe_async(void);

/**
 * Send an action from an MCP tool task and wait up to timeout_ms for OK/ERR.
 * Long actions commonly return TAB5_TONYBOT_ACTION_NO_REPLY.
 */
tab5_tonybot_action_result_t
tab5_tonybot_send_action_and_wait(int action_id, uint32_t timeout_ms);

/**
 * Probe the robot from an MCP tool task. Returns ESP_OK with *found set when
 * the probe completed (found false means no reply); ESP_ERR_INVALID_STATE
 * means the service or Wi-Fi is not ready; ESP_FAIL means send failure.
 */
esp_err_t tab5_tonybot_probe_and_wait(uint32_t timeout_ms, char *robot_ip,
                                      size_t robot_ip_len, bool *found);

#ifdef __cplusplus
}
#endif

#endif /* TAB5_TONYBOT_SERVICE_H */
