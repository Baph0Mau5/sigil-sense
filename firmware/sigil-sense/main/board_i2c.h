// The board's one I2C bus (boards.conf periph "i2c=<sda>:<scl>"), shared by everything on it:
// I/O expander, touch controller, fuel gauge. Created on first use.
#pragma once
#include <stdbool.h>

#if defined(SIGIL_I2C_SDA) && defined(SIGIL_I2C_SCL)
#include "driver/i2c_master.h"
// The bus handle, or NULL if it could not be set up.
i2c_master_bus_handle_t board_i2c_bus(void);
// Adds a device at a 7-bit address on the bus; NULL if the bus is missing or the add fails.
i2c_master_dev_handle_t board_i2c_device(uint8_t addr, uint32_t hz);
#endif
