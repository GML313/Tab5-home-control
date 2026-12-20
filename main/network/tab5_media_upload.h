/*
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TAB5_MEDIA_UPLOAD_H
#define TAB5_MEDIA_UPLOAD_H

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start the local Wi-Fi upload server on the first call and update its URL on
 * later calls. The server binds port 80 and is reachable only on the current
 * station IPv4 address. A random token is generated once and is required by
 * the upload endpoint; the URL returned by
 * tab5_media_upload_service_url() contains it.
 *
 * filesystem_mutex is the application-owned SD/filesystem mutex and must be
 * supplied on the first successful call. Uploads temporarily take this mutex
 * and stop local media playback so SD access stays serialized.
 */
esp_err_t tab5_media_upload_service_start(
    const char *ipv4, SemaphoreHandle_t filesystem_mutex);

/**
 * Return the complete local URL for the upload page, or NULL when the service
 * has not started successfully.
 */
const char *tab5_media_upload_service_url(void);

#ifdef __cplusplus
}
#endif

#endif /* TAB5_MEDIA_UPLOAD_H */
