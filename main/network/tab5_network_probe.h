#ifndef TAB5_NETWORK_PROBE_H
#define TAB5_NETWORK_PROBE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

#define TAB5_NETWORK_SSID_MAX_LEN     32U
#define TAB5_NETWORK_PASSWORD_MAX_LEN 64U
#define TAB5_NETWORK_MAX_ACCESS_POINTS 16U

typedef struct {
    char ssid[TAB5_NETWORK_SSID_MAX_LEN + 1U];
    int8_t rssi;
    bool secured;
} tab5_network_access_point_t;

typedef enum {
    TAB5_NETWORK_STATE_STOPPED = 0,
    TAB5_NETWORK_STATE_STARTING,
    TAB5_NETWORK_STATE_READY,
    TAB5_NETWORK_STATE_SCANNING,
    TAB5_NETWORK_STATE_CONNECTING,
    TAB5_NETWORK_STATE_CONNECTED,
    TAB5_NETWORK_STATE_DISCONNECTING,
    TAB5_NETWORK_STATE_DISCONNECTED,
    TAB5_NETWORK_STATE_FAILED,
} tab5_network_state_t;

typedef enum {
    TAB5_NETWORK_OPERATION_NONE = 0,
    TAB5_NETWORK_OPERATION_START,
    TAB5_NETWORK_OPERATION_SCAN,
    TAB5_NETWORK_OPERATION_CONNECT,
    TAB5_NETWORK_OPERATION_DISCONNECT,
    TAB5_NETWORK_OPERATION_LOAD_CREDENTIALS,
    TAB5_NETWORK_OPERATION_SAVE_CREDENTIALS,
    TAB5_NETWORK_OPERATION_CLEAR_CREDENTIALS,
} tab5_network_operation_t;

typedef enum {
    TAB5_NETWORK_EVENT_SERVICE_READY = 0,
    TAB5_NETWORK_EVENT_SERVICE_FAILED,
    TAB5_NETWORK_EVENT_SCAN_COMPLETE,
    TAB5_NETWORK_EVENT_CONNECTING,
    TAB5_NETWORK_EVENT_GOT_IP,
    TAB5_NETWORK_EVENT_DISCONNECTED,
    TAB5_NETWORK_EVENT_CONNECT_FAILED,
    TAB5_NETWORK_EVENT_OPERATION_FAILED,
    TAB5_NETWORK_EVENT_CREDENTIALS_SAVED,
    TAB5_NETWORK_EVENT_CREDENTIALS_SAVE_FAILED,
    TAB5_NETWORK_EVENT_CREDENTIALS_CLEARED,
} tab5_network_event_type_t;

/**
 * Event data is valid only for the duration of the callback. Passwords are
 * never included. `storage_error` is set on GOT_IP if a requested save failed.
 */
typedef struct {
    tab5_network_event_type_t type;
    tab5_network_operation_t operation;
    esp_err_t error;
    esp_err_t storage_error;
    int32_t disconnect_reason;
    uint16_t access_point_count;
    esp_netif_ip_info_t ip_info;
    char ssid[TAB5_NETWORK_SSID_MAX_LEN + 1U];
} tab5_network_event_t;

/**
 * The event handler runs on the network service task, not the LVGL task.
 * Keep it short; queue UI work or use the BSP display lock when updating LVGL.
 */
typedef void (*tab5_network_event_handler_t)(
    const tab5_network_event_t *event, void *context);

/**
 * Start the singleton ESP-Hosted STA service. Initialization and coprocessor
 * readiness waits run asynchronously. Calls after startup or while startup
 * is in progress are idempotent and may replace the event handler. Inspect
 * the service state or wait for the service event before queueing operations.
 */
esp_err_t tab5_network_service_start(tab5_network_event_handler_t event_handler,
                                     void *event_context);

/** Replace or clear the callback without restarting the service. */
void tab5_network_service_set_event_handler(
    tab5_network_event_handler_t event_handler, void *event_context);

/** Return the most recently published service state. */
tab5_network_state_t tab5_network_service_get_state(void);

/** Queue an asynchronous scan. Results arrive as SCAN_COMPLETE or failure. */
esp_err_t tab5_network_scan(void);

/** Copy the most recently completed scan results into caller-owned storage. */
esp_err_t tab5_network_get_access_points(
    tab5_network_access_point_t *access_points, size_t capacity,
    size_t *count, bool *truncated);

/**
 * Queue a station connection request. SSID/password are copied before return.
 * Set `remember_credentials` explicitly to save them after IP is obtained;
 * otherwise no credential NVS read or write is performed. NVS encryption is
 * not enabled by this project's default configuration.
 */
esp_err_t tab5_network_connect(const char *ssid, const char *password,
                               bool remember_credentials);

/** Explicitly load saved credentials from the `tab5_wifi` NVS namespace and connect. */
esp_err_t tab5_network_connect_saved(void);

/** Queue a station disconnect. */
esp_err_t tab5_network_disconnect(void);

/** Explicitly erase only the saved Wi-Fi keys in the `tab5_wifi` namespace. */
esp_err_t tab5_network_clear_saved_credentials(void);

#ifdef __cplusplus
}
#endif

#endif /* TAB5_NETWORK_PROBE_H */
