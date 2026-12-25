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
// Holds the bus for an exchange nothing else may interrupt (the LC76G GPS). The I2C driver already
// keeps single transfers apart, so only devices that share a board with such an exchange need to
// take this too: on the Waveshare 3.5, the expander, the touch controller and the power chip.
bool board_i2c_lock(uint32_t ms);                // false if it was not free within ms
void board_i2c_unlock(void);
#endif
