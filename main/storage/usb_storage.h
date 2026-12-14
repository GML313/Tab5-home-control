/*
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TAB5_USB_STORAGE_H
#define TAB5_USB_STORAGE_H

#include <stdbool.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STORAGE_USB_MOUNT_POINT "/usb0"

typedef enum {
    STORAGE_USB_EVENT_MOUNTED = 0,
    /** Clear open UI sources before the VFS volume is unmounted. */
    STORAGE_USB_EVENT_REMOVING,
    STORAGE_USB_EVENT_REMOVED,
    STORAGE_USB_EVENT_ERROR,
} storage_usb_event_type_t;

typedef struct {
    storage_usb_event_type_t type;
    esp_err_t error;
} storage_usb_event_t;

typedef void (*storage_usb_event_handler_t)(
    const storage_usb_event_t *event, void *context);

/** Start the Tab5 USB-A host and mount one FAT-formatted MSC drive at /usb0. */
esp_err_t storage_usb_msc_start(SemaphoreHandle_t filesystem_mutex,
                                storage_usb_event_handler_t event_handler,
                                void *event_context);

/** Return whether the USB MSC volume is currently mounted at /usb0. */
bool storage_usb_msc_is_mounted(void);

#ifdef __cplusplus
}
#endif

#endif /* TAB5_USB_STORAGE_H */
