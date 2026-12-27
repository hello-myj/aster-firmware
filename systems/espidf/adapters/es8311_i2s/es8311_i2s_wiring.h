/* SPDX-License-Identifier: MIT */
#pragma once
#include "driver/i2s_std.h"
#include "driver/i2c_master.h"

typedef struct {
    esp_err_t (*control_bus)(i2c_master_bus_handle_t *out);
    uint8_t codec_address;
    uint32_t codec_hz;
    int i2s_port;
    i2s_std_gpio_config_t pins;
} aster_es8311_i2s_wiring_t;

extern const aster_es8311_i2s_wiring_t aster_es8311_wiring;
