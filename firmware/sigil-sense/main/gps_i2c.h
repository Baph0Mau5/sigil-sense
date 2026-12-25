// An LC76G GPS on the board's shared I2C bus (boards.conf periph "gps=lc76g"). The protocol is in
// lc76g.c; this is the bus underneath it. Used only from the GPS task.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// See lc76g_poll: bytes of NMEA text, 0 for none yet, LC76G_SKIPPED when old text was dropped.
int gps_i2c_read(uint8_t *buf, size_t cap);
bool gps_i2c_present(void);       // a receiver is answering (it plugs into a header, so it may not be there)
void gps_i2c_rescan(void);        // look again now instead of at the next recheck
