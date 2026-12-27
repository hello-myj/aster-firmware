/* SPDX-License-Identifier: MIT */
#include "control_bus.h"
#include "sdkconfig.h"
#include <stdatomic.h>

esp_err_t osptek_control_bus(i2c_master_bus_handle_t *out)
{
    static i2c_master_bus_handle_t bus;
    static atomic_flag opening = ATOMIC_FLAG_INIT;
    if (!out)
        return ESP_ERR_INVALID_ARG;
    *out = NULL;
    /* Startup probes are sequential. A reentrant probe may retry, but must
     * neither wait inside the driver nor create a second controller. */
    if (atomic_flag_test_and_set(&opening))
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_OK;
    if (!bus) {
        const i2c_master_bus_config_t cfg = {
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .i2c_port = 1,
            .scl_io_num = CONFIG_ASTER_P4_TOUCH_SCL_GPIO,
            .sda_io_num = CONFIG_ASTER_P4_TOUCH_SDA_GPIO,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        i2c_master_bus_handle_t created = NULL;
        err = i2c_new_master_bus(&cfg, &created);
        if (err == ESP_OK)
            bus = created;
    }
    *out = bus;
    atomic_flag_clear(&opening);
    return err;
}
