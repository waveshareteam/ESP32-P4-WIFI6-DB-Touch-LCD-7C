/*
 * SPDX-FileCopyrightText: 2015-2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stddef.h>
#include "esp_check.h"
#include "driver/i2c_master.h"
#include "esp_board_manager_includes.h"
#include "board_camera.h"

static const char *TAG = "board_camera";

static dev_camera_handle_t *s_camera = NULL;

#if CONFIG_CAMERA_OV5647
static esp_err_t ov5647_read_reg(i2c_master_dev_handle_t dev, uint16_t reg, uint8_t *value)
{
    const uint8_t addr[] = {reg >> 8, reg & 0xff};
    return i2c_master_transmit_receive(dev, addr, sizeof(addr), value, 1, 100);
}

static esp_err_t ov5647_force_50hz(i2c_master_dev_handle_t dev)
{
    uint8_t high, low;
    ESP_RETURN_ON_ERROR(ov5647_read_reg(dev, 0x300a, &high), TAG, "Read PID high");
    ESP_RETURN_ON_ERROR(ov5647_read_reg(dev, 0x300b, &low), TAG, "Read PID low");
    ESP_RETURN_ON_FALSE(high == 0x56 && low == 0x47, ESP_ERR_INVALID_RESPONSE, TAG, "Unexpected camera PID");

    // Preserve the driver's timing-dependent band steps and unrelated control bits.
    static const struct {
        uint16_t reg;
        uint8_t mask;
    } controls[] = {
        {0x3c00, 0x04}, // 50 Hz
        {0x3c01, 0x80}, // manual frequency selection
        {0x3a00, 0x20}, // AEC band filter
    };
    uint8_t readback[3];
    for (size_t i = 0; i < sizeof(controls) / sizeof(controls[0]); ++i) {
        const uint16_t reg = controls[i].reg;
        uint8_t value;
        ESP_RETURN_ON_ERROR(ov5647_read_reg(dev, reg, &value), TAG, "Read 0x%04x", reg);
        const uint8_t data[] = {reg >> 8, reg & 0xff, value | controls[i].mask};
        ESP_RETURN_ON_ERROR(i2c_master_transmit(dev, data, sizeof(data), 100), TAG, "Write 0x%04x", reg);
        ESP_RETURN_ON_ERROR(ov5647_read_reg(dev, reg, &readback[i]), TAG, "Verify 0x%04x", reg);
        ESP_RETURN_ON_FALSE(readback[i] & controls[i].mask, ESP_ERR_INVALID_RESPONSE, TAG,
                            "OV5647 0x%04x readback=0x%02x", reg, readback[i]);
    }
    ESP_RETURN_ON_ERROR(ov5647_read_reg(dev, 0x3a08, &high), TAG, "Read band step high");
    ESP_RETURN_ON_ERROR(ov5647_read_reg(dev, 0x3a09, &low), TAG, "Read band step low");
    ESP_RETURN_ON_FALSE(high || low, ESP_ERR_INVALID_RESPONSE, TAG, "Zero 50 Hz band step");
    ESP_LOGI(TAG, "OV5647 manual 50 Hz: 3c00=%02x 3c01=%02x 3a00=%02x step=%d lines",
             readback[0], readback[1], readback[2], (high << 8) | low);
    return ESP_OK;
}

static esp_err_t camera_configure_banding(void)
{
    // The camera owns a reference to the shared bus throughout initialization.
    void *bus = NULL;
    ESP_RETURN_ON_ERROR(esp_board_periph_get_handle(ESP_BOARD_PERIPH_NAME_I2C_MASTER, &bus), TAG, "Get camera bus");
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = 0x36,
        .scl_speed_hz = 100000,
    };
    i2c_master_dev_handle_t dev = NULL;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &cfg, &dev), TAG, "Attach OV5647");
    esp_err_t ret = ov5647_force_50hz(dev);
    esp_err_t cleanup = i2c_master_bus_rm_device(dev);
    return ret == ESP_OK ? cleanup : ret;
}
#endif

esp_err_t board_camera_init(const char **dev_path)
{
    if (!s_camera) {
        ESP_RETURN_ON_ERROR(esp_board_manager_init_device_by_name(ESP_BOARD_DEVICE_NAME_CAMERA), TAG, "Initialize camera failed");
        dev_camera_handle_t *camera = NULL;
        esp_err_t ret = esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_CAMERA, (void **)&camera);
        if (ret != ESP_OK || !camera || !camera->dev_path) {
            ESP_LOGE(TAG, "Get camera handle failed");
            esp_board_manager_deinit_device_by_name(ESP_BOARD_DEVICE_NAME_CAMERA);
            return ret != ESP_OK ? ret : ESP_ERR_INVALID_STATE;
        }
#if CONFIG_CAMERA_OV5647
        ret = camera_configure_banding();
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "OV5647 manual 50 Hz not verified: %s", esp_err_to_name(ret));
        }
#endif
        s_camera = camera;
    }
    if (dev_path) {
        *dev_path = s_camera->dev_path;
    }
    return ESP_OK;
}

esp_err_t board_camera_deinit(void)
{
    if (!s_camera) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(esp_board_manager_deinit_device_by_name(ESP_BOARD_DEVICE_NAME_CAMERA), TAG, "Deinitialize camera failed");
    s_camera = NULL;
    return ESP_OK;
}
