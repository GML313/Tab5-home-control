/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tab5_battery_monitor.h"

#include <stdint.h>

#include "bsp/esp-bsp.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define INA226_I2C_ADDRESS 0x41U
#define INA226_REG_CONFIG 0x00U
#define INA226_REG_SHUNT_VOLTAGE 0x01U
#define INA226_REG_BUS_VOLTAGE 0x02U
#define INA226_REG_MANUFACTURER_ID 0xFEU
#define INA226_REG_DIE_ID 0xFFU
#define INA226_MANUFACTURER_ID 0x5449U
#define INA226_DIE_ID 0x2260U
/* Average 16 samples, 1.1 ms bus/shunt conversion, shunt+bus continuous. */
#define INA226_CONFIG_VALUE 0x4527U
#define INA226_I2C_TIMEOUT_MS 100

static const char *TAG = "TAB5_BATTERY";
static i2c_master_dev_handle_t s_ina226;

static esp_err_t ina226_read_register(uint8_t reg, uint16_t *value)
{
    if (s_ina226 == NULL || value == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t bytes[2] = {0};
    const esp_err_t err = i2c_master_transmit_receive(
        s_ina226, &reg, 1, bytes, sizeof(bytes), INA226_I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }
    *value = (uint16_t)(((uint16_t)bytes[0] << 8) | bytes[1]);
    return ESP_OK;
}

static esp_err_t ina226_write_register(uint8_t reg, uint16_t value)
{
    if (s_ina226 == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    const uint8_t bytes[3] = {
        reg,
        (uint8_t)(value >> 8),
        (uint8_t)(value & 0xFFU),
    };
    return i2c_master_transmit(s_ina226, bytes, sizeof(bytes),
                               INA226_I2C_TIMEOUT_MS);
}

esp_err_t tab5_battery_monitor_set_charging(bool enable)
{
    esp_io_expander_handle_t expander = bsp_io_expander1_init();
    if (expander == NULL) {
        return ESP_FAIL;
    }

    esp_err_t err = ESP_OK;
    /* P5 is nCHG_QC_EN (active low); drive it high so QC fast charge is off. */
    err |= esp_io_expander_set_dir(expander, IO_EXPANDER_PIN_NUM_5,
                                   IO_EXPANDER_OUTPUT);
    err |= esp_io_expander_set_output_mode(expander, IO_EXPANDER_PIN_NUM_5,
                                           IO_EXPANDER_OUTPUT_MODE_PUSH_PULL);
    err |= esp_io_expander_set_level(expander, IO_EXPANDER_PIN_NUM_5, 1);
    /* P7 is CHG_EN (active high). */
    err |= esp_io_expander_set_dir(expander, IO_EXPANDER_PIN_NUM_7,
                                   IO_EXPANDER_OUTPUT);
    err |= esp_io_expander_set_output_mode(expander, IO_EXPANDER_PIN_NUM_7,
                                           IO_EXPANDER_OUTPUT_MODE_PUSH_PULL);
    err |= esp_io_expander_set_level(expander, IO_EXPANDER_PIN_NUM_7,
                                     enable ? 1 : 0);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "IP2326 charger control failed: %s",
                 esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG,
                 "IP2326 charger control: CHG_EN(P7)=%d QC_FAST_EN(P5)=0",
                 enable ? 1 : 0);
    }
    return err;
}

esp_err_t tab5_battery_monitor_init(void)
{
    if (s_ina226 != NULL) {
        return ESP_OK;
    }

    i2c_master_bus_handle_t bus = bsp_i2c_get_handle();
    if (bus == NULL) {
        ESP_LOGW(TAG, "BSP I2C bus is unavailable");
        return ESP_FAIL;
    }

    const i2c_device_config_t device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = INA226_I2C_ADDRESS,
        .scl_speed_hz = 100000,
    };
    i2c_master_dev_handle_t device = NULL;
    esp_err_t err = i2c_master_bus_add_device(bus, &device_config, &device);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Could not attach INA226 at 0x%02X: %s",
                 (unsigned)INA226_I2C_ADDRESS, esp_err_to_name(err));
        return err;
    }
    s_ina226 = device;

    uint16_t manufacturer_id = 0;
    uint16_t die_id = 0;
    err = ina226_read_register(INA226_REG_MANUFACTURER_ID,
                               &manufacturer_id);
    if (err == ESP_OK) {
        err = ina226_read_register(INA226_REG_DIE_ID, &die_id);
    }
    if (err != ESP_OK || manufacturer_id != INA226_MANUFACTURER_ID ||
        die_id != INA226_DIE_ID) {
        ESP_LOGW(TAG,
                 "INA226 not detected at 0x%02X (read=%s manufacturer=0x%04X die=0x%04X)",
                 (unsigned)INA226_I2C_ADDRESS, esp_err_to_name(err),
                 (unsigned)manufacturer_id, (unsigned)die_id);
        (void)i2c_master_bus_rm_device(s_ina226);
        s_ina226 = NULL;
        return err != ESP_OK ? err : ESP_ERR_NOT_FOUND;
    }

    err = ina226_write_register(INA226_REG_CONFIG, INA226_CONFIG_VALUE);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "INA226 configuration failed: %s",
                 esp_err_to_name(err));
        (void)i2c_master_bus_rm_device(s_ina226);
        s_ina226 = NULL;
        return err;
    }

    /* Let the first averaged conversion complete before the first read. */
    vTaskDelay(pdMS_TO_TICKS(20));

    uint16_t config_readback = 0;
    if (ina226_read_register(INA226_REG_CONFIG, &config_readback) == ESP_OK) {
        ESP_LOGI(TAG, "INA226 config=0x%04X", (unsigned)config_readback);
    }
    ESP_LOGI(TAG, "INA226 ready at 0x%02X (2S pack monitor)",
             (unsigned)INA226_I2C_ADDRESS);

    /* Enable the IP2326 charger so a protected or low 2S pack can recover. */
    const esp_err_t charge_err = tab5_battery_monitor_set_charging(true);
    if (charge_err != ESP_OK) {
        ESP_LOGW(TAG, "IP2326 charging not enabled: %s",
                 esp_err_to_name(charge_err));
    }

    return ESP_OK;
}

esp_err_t tab5_battery_monitor_read(tab5_battery_status_t *status)
{
    if (status == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    status->present = false;
    status->percent = 0;
    status->pack_mv = 0;
    status->shunt_uv = 0;
    status->current_ma = 0;

    if (s_ina226 == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    uint16_t raw_voltage = 0;
    const esp_err_t err =
        ina226_read_register(INA226_REG_BUS_VOLTAGE, &raw_voltage);
    if (err != ESP_OK) {
        return err;
    }

    /* INA226 bus voltage LSB is 1.25 mV. */
    const int pack_mv = (int)(((uint32_t)raw_voltage * 5U) / 4U);
    status->pack_mv = pack_mv;

    uint16_t raw_shunt = 0;
    if (ina226_read_register(INA226_REG_SHUNT_VOLTAGE, &raw_shunt) == ESP_OK) {
        /* Shunt voltage LSB is 2.5 uV; Tab5 shunt is 5 mOhm. */
        const int16_t signed_shunt = (int16_t)raw_shunt;
        status->shunt_uv = ((int)signed_shunt * 5) / 2;
        status->current_ma = status->shunt_uv / 5;
    }

    if (pack_mv < 5500 || pack_mv > 9000) {
        return ESP_OK;
    }
    status->present = true;

    /* Tab5 uses a 2S Li-Po pack. Map per-cell 3.30-4.15 V to 0-100%. */
    const int cell_mv = (pack_mv + 1) / 2;
    int percent = ((cell_mv - 3300) * 100) / 850;
    if (percent < 0) {
        percent = 0;
    } else if (percent > 100) {
        percent = 100;
    }
    status->percent = percent;
    return ESP_OK;
}
