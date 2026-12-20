#ifndef TAB5_UI_SHELL_H
#define TAB5_UI_SHELL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lvgl.h"

typedef enum {
    TAB5_UI_MODULE_VOICE_ASSISTANT = 0,
    TAB5_UI_MODULE_MUSIC,
    TAB5_UI_MODULE_PICTURES,
    TAB5_UI_MODULE_DEVICE_CONTROL,
    TAB5_UI_MODULE_SETTINGS,
} tab5_ui_module_id_t;

/** App notification when a module page opens or returns home. */
typedef void (*tab5_ui_module_selected_cb_t)(tab5_ui_module_id_t module,
                                             bool opened,
                                             void *user_data);

typedef enum {
    TAB5_UI_VOICE_ACTION_REACTIVATE = 0,
    TAB5_UI_VOICE_ACTION_START_LISTENING,
    TAB5_UI_VOICE_ACTION_STOP_LISTENING,
} tab5_ui_voice_action_t;

typedef void (*tab5_ui_voice_action_cb_t)(tab5_ui_voice_action_t action,
                                           void *user_data);

typedef enum {
    TAB5_UI_ROBOT_ACTION_SEND = 0,
    TAB5_UI_ROBOT_ACTION_PROBE,
} tab5_ui_robot_action_t;

typedef void (*tab5_ui_robot_action_cb_t)(tab5_ui_robot_action_t action,
                                          int action_id,
                                          void *user_data);
typedef void (*tab5_ui_brightness_changed_cb_t)(int percent,
                                                 void *user_data);

typedef enum {
    TAB5_UI_MEDIA_ACTION_REFRESH = 0,
    TAB5_UI_MEDIA_ACTION_STOP,
    TAB5_UI_MEDIA_ACTION_SELECT_ITEM,
    TAB5_UI_MEDIA_ACTION_PAGE_PREV,
    TAB5_UI_MEDIA_ACTION_PAGE_NEXT,
    TAB5_UI_MEDIA_ACTION_VOLUME_DOWN,
    TAB5_UI_MEDIA_ACTION_VOLUME_UP,
    TAB5_UI_MEDIA_ACTION_LOOP_SINGLE,
    TAB5_UI_MEDIA_ACTION_LOOP_LIST,
} tab5_ui_media_action_t;

/* The catalog can be large, but only one small page of LVGL rows is built. */
#define TAB5_UI_MEDIA_PAGE_SIZE 6U

typedef struct {
    const char *label;
    size_t token;
} tab5_ui_media_item_t;

#define TAB5_UI_WIFI_MAX_ACCESS_POINTS 16U

typedef struct {
    const char *ssid;
    int8_t rssi;
    bool secured;
} tab5_ui_wifi_access_point_t;

typedef enum {
    TAB5_UI_WIFI_ACTION_SCAN = 0,
    TAB5_UI_WIFI_ACTION_CONNECT,
    TAB5_UI_WIFI_ACTION_DISCONNECT,
    TAB5_UI_WIFI_ACTION_CONNECT_SAVED,
    TAB5_UI_WIFI_ACTION_CLEAR_SAVED,
    TAB5_UI_WIFI_ACTION_DIAGNOSTICS,
} tab5_ui_wifi_action_t;

typedef void (*tab5_ui_media_event_cb_t)(tab5_ui_module_id_t module,
                                         tab5_ui_media_action_t action,
                                         size_t token,
                                         void *user_data);

typedef void (*tab5_ui_wifi_action_cb_t)(tab5_ui_wifi_action_t action,
                                         const char *ssid,
                                         const char *password,
                                         bool remember_credentials,
                                         void *user_data);

/**
 * Build the interactive Tab5 home screen on the display's active screen.
 *
 * Call once after BSP display startup and rotation, while holding the BSP
 * LVGL lock. The function clears any existing children on the active screen.
 */
void tab5_ui_shell_create(lv_display_t *display);

/**
 * Register the app's module selection callback. Call while holding the BSP
 * LVGL lock, before users can tap the home entries. The callback runs in the
 * LVGL event context with that lock held; defer long-running work to a task.
 * Pass NULL to clear the callback.
 */
void tab5_ui_shell_set_module_selected_callback(
    tab5_ui_module_selected_cb_t callback, void *user_data);

/** Register actions from the Xiaozhi voice-assistant page. */
void tab5_ui_shell_set_voice_action_callback(
    tab5_ui_voice_action_cb_t callback, void *user_data);

/** Register actions from the Device Control robot page. */
void tab5_ui_shell_set_robot_action_callback(
    tab5_ui_robot_action_cb_t callback, void *user_data);

/** Register local LCD brightness changes from the Settings page. */
void tab5_ui_shell_set_brightness_changed_callback(
    tab5_ui_brightness_changed_cb_t callback, void *user_data);

/** Synchronize the Settings brightness slider and label while holding the LVGL lock. */
void tab5_ui_shell_set_display_brightness(int percent);

/** Register media-page events. Call while holding the BSP LVGL lock. */
void tab5_ui_shell_set_media_event_callback(
    tab5_ui_media_event_cb_t callback, void *user_data);

/** Synchronize the Settings and Music volume labels (0-100), holding LVGL. */
void tab5_ui_shell_set_audio_volume(int percent);

/** Highlight the active Music loop mode; both false means play once. */
void tab5_ui_shell_set_media_loop_modes(bool single_loop, bool list_loop);

/** Register Wi-Fi and diagnostics actions from the Settings page. */
void tab5_ui_shell_set_wifi_action_callback(
    tab5_ui_wifi_action_cb_t callback, void *user_data);

/** Route official Tab5 keyboard text to the active Wi-Fi input field.
 * Call while holding the BSP LVGL lock.
 */
void tab5_ui_shell_wifi_keyboard_hid_key(uint8_t key_code,
                                         uint8_t modifier);

/** Update the Wi-Fi settings status and visible access point list. */
void tab5_ui_shell_set_wifi_access_points(
    const tab5_ui_wifi_access_point_t *access_points, size_t count,
    bool truncated);

/**
 * Update a module page's hardware or probe status label. Call after shell
 * creation while holding the BSP LVGL lock. A NULL text clears the label.
 */
void tab5_ui_shell_set_module_status(tab5_ui_module_id_t module,
                                     const char *text);

/** Clear the transient Wi-Fi password after a successful connection. */
void tab5_ui_shell_clear_wifi_password(void);

/**
 * Update the Settings-page upload address. Pass NULL when no Wi-Fi address is
 * available. Call while holding the BSP LVGL lock.
 */
void tab5_ui_shell_set_upload_address(const char *url);

/**
 * Replace the current page of file rows on the Music or Pictures page.
 * Labels are copied before this function returns. has_previous/has_next
 * control the page-navigation buttons. Call while holding the BSP LVGL lock.
 */
void tab5_ui_shell_set_media_items(tab5_ui_module_id_t module,
                                   const tab5_ui_media_item_t *items,
                                   size_t count, bool truncated,
                                   bool has_previous, bool has_next,
                                   const char *status);

/** Show a decoded full-image preview from an absolute VFS path. */
bool tab5_ui_shell_show_picture(const lv_image_dsc_t *preview,
                                const char *absolute_path);

/** Clear the current picture preview. Call while holding the BSP LVGL lock. */
void tab5_ui_shell_clear_picture(void);

/**
 * Update the top-right Wi-Fi connection icon. Call while holding the BSP LVGL
 * lock. The disconnected state draws a gray icon with a small red cross.
 */
void tab5_ui_shell_set_wifi_connected(bool connected);

/**
 * Update the top-right battery icon and percentage. Call while holding the BSP
 * LVGL lock. When present is false, the icon shows "--".
 */
void tab5_ui_shell_set_battery_status(int percent, bool present);

#endif /* TAB5_UI_SHELL_H */
