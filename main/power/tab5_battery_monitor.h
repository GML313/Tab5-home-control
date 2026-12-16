/*
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef TAB5_BATTERY_MONITOR_H
#define TAB5_BATTERY_MONITOR_H

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* True when a 2S battery voltage is present. */
    bool present;
    /* Estimated state of charge from pack voltage, 0-100. */
    int percent;
    /* INA226 bus-voltage reading across the battery pack, in millivolts. */
    int pack_mv;
    /* Signed INA226 shunt-voltage reading, in microvolts. */
    int shunt_uv;
    /* Signed pack current derived from the 5 mOhm shunt, in milliamps. */
    int current_ma;
} tab5_battery_status_t;

/**
 * Initialize the INA226 battery monitor on the shared BSP I2C bus.
 *
 * The Tab5 battery sense path uses an INA226 at address 0x41 with a 5 mOhm
 * shunt and a 2S Li-Po pack. Call once before tab5_battery_monitor_read().
 */
esp_err_t tab5_battery_monitor_init(void);

/**
 * Enable or disable IP2326 charging through the second Tab5 IO expander.
 *
 * The Tab5 does not expose this pin through the public BSP feature API, so the
 * battery monitor drives expander 0x44 P7 (CHG_EN, active high) directly and
 * keeps P5 (nCHG_QC_EN, active low) high to leave QC fast charging off.
 */
esp_err_t tab5_battery_monitor_set_charging(bool enable);

/**
 * Read the battery pack voltage and estimate state of charge.
 *
 * status->present is false when the measured pack voltage is outside the 2S
 * Li-Po range or when the monitor is not initialized. The returned percentage
 * is an estimate based on pack voltage and is not coulomb-counted.
 */
esp_err_t tab5_battery_monitor_read(tab5_battery_status_t *status);

#ifdef __cplusplus
}
#endif

#endif /* TAB5_BATTERY_MONITOR_H */
