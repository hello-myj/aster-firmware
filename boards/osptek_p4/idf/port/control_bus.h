/* SPDX-License-Identifier: MIT */
#pragma once
#include "driver/i2c_master.h"

/* Board-owned I2C bus. The touch controller and codec have independent
 * device handles and clocks. Neither driver may destroy the shared bus. */
esp_err_t osptek_control_bus(i2c_master_bus_handle_t *out);
