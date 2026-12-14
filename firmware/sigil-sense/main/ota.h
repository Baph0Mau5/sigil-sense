// Over-the-air updates: a new sigil-sense image is written to the spare app slot (the flash has two,
// partitions.csv), checked against its SHA-256, then booted. A new image that has not run for 30 s
// is rolled back by the bootloader on the next reset, so a bad build cannot strand a board.
//
// Two ways in, both started by Rune:
//   Bluetooth: "ota begin <size> <sha256>", then the image in chunks on the OTA characteristic
//              (ble_ctl.c: 4-byte little-endian offset, then data), then "ota end". "ota begin" with
//              the same size and SHA-256 again resumes: the answer says how much is already there.
//   Wi-Fi:     "ota net <ssid hex> <password hex>" (optional: otherwise the saved upload networks),
//              then "ota wifi <http url> <size> <sha256>": the board leaves Bluetooth and wardriving,
//              joins Wi-Fi, downloads the image from Rune and boots it.
// Status: {"t":"ota","state":"ready|progress|done|error|confirmed",...} lines.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    void (*emit)(const char *line, int len);     // status line out (serial and Bluetooth)
    void (*radio)(bool take);                    // take Wi-Fi from wardriving / give it back (upload.c's hook)
    void (*quiet)(bool on);                      // pause Wi-Fi capture and hopping, keeping Bluetooth (a Bluetooth update)
} ota_hooks_t;

void ota_init(const ota_hooks_t *h);             // at boot: also starts the 30 s check of a new image
void ota_command(const char *args);              // "begin ...", "end", "abort", "status", "net ...", "wifi ..."
int ota_ble_chunk(const uint8_t *data, size_t len);   // one OTA characteristic write; 0 = ok, else an ATT error
bool ota_busy(void);                             // an update is under way (wardriving should not start)
