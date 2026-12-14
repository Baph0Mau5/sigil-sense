// WiGLE CSV (WigleWifi-1.6) formatting for the SD card log. Pure string building so it
// can be unit-tested on a PC.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "sigil_proto.h"

// The two header lines every WiGLE CSV file starts with. Returns length or -1.
int wigle_header(char *out, size_t cap, const char *model, const char *fw_version);

// One observation row, newline-terminated. name is the SSID or the BLE device name;
// enc is the label from secparse (ignored for BLE). g must be a valid fix with a date.
// Returns length, or -1 if it does not fit or the fix is unusable.
int wigle_row(char *out, size_t cap, bool ble, const char *mac, const char *name,
              const char *enc, int channel, int rssi, const sigil_gps_t *g);

// Channel number to centre frequency in MHz (0 if unknown).
int wigle_freq(int channel);
