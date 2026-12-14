/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "storage/usb_storage.h"

#include <stdlib.h>

#include "bsp/m5stack_tab5.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "usb/msc_host.h"
#include "usb/msc_host_vfs.h"

#define USB_STORAGE_QUEUE_LENGTH 4
#define USB_STORAGE_TASK_STACK   6144

static const char *TAG = "usb_storage";

typedef struct {
    bool connected;
    union {
        uint8_t address;
        msc_host_device_handle_t device;
    } data;
} usb_storage_message_t;

static QueueHandle_t s_event_queue;
static TaskHandle_t s_storage_task;
static SemaphoreHandle_t s_filesystem_mutex;
static storage_usb_event_handler_t s_event_handler;
static void *s_event_context;
static msc_host_device_handle_t s_device;
static msc_host_vfs_handle_t s_vfs_handle;
static bool s_started;
static bool s_mounted;
static portMUX_TYPE s_state_mux = portMUX_INITIALIZER_UNLOCKED;

static void notify_application(storage_usb_event_type_t type, esp_err_t error)
{
    if (s_event_handler == NULL) {
        return;
    }
    const storage_usb_event_t event = {
        .type = type,
        .error = error,
    };
    s_event_handler(&event, s_event_context);
}

static void on_msc_event(const msc_host_event_t *event, void *arg)
{
    (void)arg;
    if (event == NULL || s_event_queue == NULL) {
        return;
    }

    usb_storage_message_t message = {0};
    if (event->event == MSC_DEVICE_CONNECTED) {
        message.connected = true;
        message.data.address = event->device.address;
    } else if (event->event == MSC_DEVICE_DISCONNECTED) {
        message.connected = false;
        message.data.device = event->device.handle;
    } else {
        /* Suspend/resume notifications do not change the mounted VFS volume. */
        return;
    }

    if (xQueueSend(s_event_queue, &message, portMAX_DELAY) != pdTRUE) {
        ESP_LOGE(TAG, "USB storage event queue stopped unexpectedly");
    }
}

static void handle_connected(uint8_t address)
{
    if (s_device != NULL) {
        ESP_LOGW(TAG, "Ignoring a second USB MSC device; one drive is supported");
        notify_application(STORAGE_USB_EVENT_ERROR, ESP_ERR_NOT_SUPPORTED);
        return;
    }

    if (s_filesystem_mutex == NULL ||
        xSemaphoreTake(s_filesystem_mutex, portMAX_DELAY) != pdTRUE) {
        notify_application(STORAGE_USB_EVENT_ERROR, ESP_ERR_INVALID_STATE);
        return;
    }

    msc_host_device_handle_t device = NULL;
    esp_err_t err = msc_host_install_device(address, &device);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not initialize USB MSC device: %s",
                 esp_err_to_name(err));
        xSemaphoreGive(s_filesystem_mutex);
        notify_application(STORAGE_USB_EVENT_ERROR, err);
        return;
    }

    const esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024,
    };
    msc_host_vfs_handle_t vfs_handle = NULL;
    err = msc_host_vfs_register(device, STORAGE_USB_MOUNT_POINT,
                                &mount_config, &vfs_handle);
    if (err != ESP_OK) {
        ESP_LOGW(TAG,
                 "USB drive mount failed at %s (format disabled): %s",
                 STORAGE_USB_MOUNT_POINT, esp_err_to_name(err));
        (void)msc_host_uninstall_device(device);
        xSemaphoreGive(s_filesystem_mutex);
        notify_application(STORAGE_USB_EVENT_ERROR, err);
        return;
    }

    s_device = device;
    s_vfs_handle = vfs_handle;
    taskENTER_CRITICAL(&s_state_mux);
    s_mounted = true;
    taskEXIT_CRITICAL(&s_state_mux);
    xSemaphoreGive(s_filesystem_mutex);

    ESP_LOGI(TAG, "FAT USB storage mounted at %s", STORAGE_USB_MOUNT_POINT);
    notify_application(STORAGE_USB_EVENT_MOUNTED, ESP_OK);
}

static void handle_disconnected(msc_host_device_handle_t device)
{
    if (device == NULL || device != s_device) {
        return;
    }

    if (s_filesystem_mutex == NULL ||
        xSemaphoreTake(s_filesystem_mutex, portMAX_DELAY) != pdTRUE) {
        notify_application(STORAGE_USB_EVENT_ERROR, ESP_ERR_INVALID_STATE);
        return;
    }

    /* Clear LVGL image sources while the USB volume is still registered. */
    taskENTER_CRITICAL(&s_state_mux);
    s_mounted = false;
    taskEXIT_CRITICAL(&s_state_mux);
    notify_application(STORAGE_USB_EVENT_REMOVING, ESP_OK);

    esp_err_t err = ESP_OK;
    if (s_vfs_handle != NULL) {
        err = msc_host_vfs_unregister(s_vfs_handle);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "USB VFS unmount returned %s", esp_err_to_name(err));
        }
    }
    const esp_err_t uninstall_err = msc_host_uninstall_device(device);
    if (err == ESP_OK) {
        err = uninstall_err;
    }

    s_device = NULL;
    s_vfs_handle = NULL;
    taskENTER_CRITICAL(&s_state_mux);
    s_mounted = false;
    taskEXIT_CRITICAL(&s_state_mux);
    xSemaphoreGive(s_filesystem_mutex);

    ESP_LOGI(TAG, "USB storage removed from %s", STORAGE_USB_MOUNT_POINT);
    notify_application(err == ESP_OK ? STORAGE_USB_EVENT_REMOVED
                                     : STORAGE_USB_EVENT_ERROR,
                       err);
}

static void cleanup_failed_start(bool usb_host_started)
{
    if (usb_host_started) {
        (void)bsp_usb_host_stop();
        (void)bsp_feature_enable(BSP_FEATURE_USB, false);
    }
    if (s_storage_task != NULL) {
        vTaskDelete(s_storage_task);
        s_storage_task = NULL;
    }
    if (s_event_queue != NULL) {
        vQueueDelete(s_event_queue);
        s_event_queue = NULL;
    }
    s_filesystem_mutex = NULL;
    s_device = NULL;
    s_vfs_handle = NULL;
    taskENTER_CRITICAL(&s_state_mux);
    s_mounted = false;
    taskEXIT_CRITICAL(&s_state_mux);
    s_started = false;
}

static void usb_storage_task(void *arg)
{
    (void)arg;
    usb_storage_message_t message;
    for (;;) {
        if (xQueueReceive(s_event_queue, &message, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (message.connected) {
            handle_connected(message.data.address);
        } else {
            handle_disconnected(message.data.device);
        }
    }
}

esp_err_t storage_usb_msc_start(SemaphoreHandle_t filesystem_mutex,
                                storage_usb_event_handler_t event_handler,
                                void *event_context)
{
    if (filesystem_mutex == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_started) {
        return ESP_OK;
    }

    s_filesystem_mutex = filesystem_mutex;
    s_event_handler = event_handler;
    s_event_context = event_context;
    s_event_queue = xQueueCreate(USB_STORAGE_QUEUE_LENGTH,
                                 sizeof(usb_storage_message_t));
    if (s_event_queue == NULL) {
        notify_application(STORAGE_USB_EVENT_ERROR, ESP_ERR_NO_MEM);
        return ESP_ERR_NO_MEM;
    }

    if (xTaskCreate(usb_storage_task, "usb_storage", USB_STORAGE_TASK_STACK,
                    NULL, 5, &s_storage_task) != pdPASS) {
        notify_application(STORAGE_USB_EVENT_ERROR, ESP_ERR_NO_MEM);
        cleanup_failed_start(false);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = bsp_usb_host_start(BSP_USB_HOST_POWER_MODE_USB_DEV, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Tab5 USB host startup failed: %s", esp_err_to_name(err));
        notify_application(STORAGE_USB_EVENT_ERROR, err);
        cleanup_failed_start(false);
        return err;
    }

    const msc_host_driver_config_t msc_config = {
        .create_backround_task = true,
        .task_priority = 5,
        .stack_size = 4096,
        .core_id = tskNO_AFFINITY,
        .callback = on_msc_event,
        .callback_arg = NULL,
    };
    err = msc_host_install(&msc_config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "USB MSC driver startup failed: %s", esp_err_to_name(err));
        notify_application(STORAGE_USB_EVENT_ERROR, err);
        cleanup_failed_start(true);
        return err;
    }

    s_started = true;
    ESP_LOGI(TAG, "USB-A MSC host is ready; insert one FAT-formatted drive");
    return ESP_OK;
}

bool storage_usb_msc_is_mounted(void)
{
    bool mounted;
    taskENTER_CRITICAL(&s_state_mux);
    mounted = s_mounted;
    taskEXIT_CRITICAL(&s_state_mux);
    return mounted;
}
