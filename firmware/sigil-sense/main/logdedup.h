// Decides which sightings become rows in the SD log, following the Biscuit's rule (worked out
// from its CSVs, 2026-11-22). Per drive:
//   Wi-Fi: at most 2 rows per BSSID. The first sighting is logged; one more row is logged on a
//          later sighting at least LOGDEDUP_MOVE_M from the first row's position; then never again.
//   BLE:   1 row per address.
//   The board's own addresses are never logged.
// Pure C (no ESP-IDF) so it is unit tested on the host. The caller provides the table memory
// and any locking.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifndef LOGDEDUP_MOVE_M
#define LOGDEDUP_MOVE_M 20        // GPS jitter while standing still stays under this
#endif
#define LOGDEDUP_OWN_MAX 6

typedef struct {
    uint8_t mac[6];
    uint8_t gen;                  // drive this entry belongs to; any other value = empty slot
    uint8_t state;                // bit 0: BLE; bits 1-2: rows written
    int32_t lat_e6, lon_e6;       // position of the first row
} logdedup_ent_t;                 // 16 bytes

typedef struct {
    logdedup_ent_t *t;
    uint32_t cap;                 // power of two
    uint32_t used;                // entries in the current drive
    uint8_t gen;
    uint8_t own[LOGDEDUP_OWN_MAX][6];
    int own_n;
    uint32_t resets_full;         // times the table filled up and was started over
} logdedup_t;

// buf holds cap entries; cap must be a power of two (>= 16).
void logdedup_init(logdedup_t *d, logdedup_ent_t *buf, uint32_t cap);
// A new drive: forget every device (O(1) except once every 255 drives).
void logdedup_reset(logdedup_t *d);
// An address of this board itself, never logged.
void logdedup_add_own(logdedup_t *d, const uint8_t mac[6]);
// One sighting; true if it should be written to the log.
bool logdedup_admit(logdedup_t *d, bool ble, const uint8_t mac[6], double lat, double lon);
// Parses "AA:BB:CC:DD:EE:FF" (either case); false if malformed.
bool logdedup_parse_mac(const char *s, uint8_t out[6]);
