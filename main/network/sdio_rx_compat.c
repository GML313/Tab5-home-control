/*
 * Compatibility workaround for ESP-Hosted host 3.1.0 with coprocessor
 * firmware older than 2.12.0.
 *
 * The coprocessor sends multi-frame SDIO reads but does not advertise its
 * SDIO mode. ESP-Hosted 3.1.0 therefore fixes the host RX staging buffers at
 * one frame (1536 bytes) and rejects larger reads. Skipping that one-frame
 * target keeps the staging buffers growing on demand, which is the path used
 * by older ESP-Hosted host releases. This is the same workaround validated on
 * an M5Stack Tab5 (ESP32-P4 + ESP32-C6) in the ESPHome esp32_hosted component.
 * It can be removed once the coprocessor firmware reports its SDIO mode or
 * ESP-Hosted ships an upstream fix.
 */

#include <stddef.h>
#include <stdint.h>

#include "sdkconfig.h"

#if CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SDIO

#define TAB5_SDIO_FRAME_SIZE 1536U

extern void __real_eh_host_bus_sdio_set_rx_staging_target(uint32_t target_size)
    __attribute__((weak));

void __wrap_eh_host_bus_sdio_set_rx_staging_target(uint32_t target_size)
{
    if (target_size <= TAB5_SDIO_FRAME_SIZE) {
        return;
    }
    if (__real_eh_host_bus_sdio_set_rx_staging_target != NULL) {
        __real_eh_host_bus_sdio_set_rx_staging_target(target_size);
    }
}

#endif /* CONFIG_ESP_HOSTED_HOST_TRANSPORT_BUS_SDIO */
