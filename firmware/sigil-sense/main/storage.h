// SD card session log in WiGLE CSV format. Records are queued by the radio callbacks and
// written by a background task. Compiled to stubs when the board has no SD card.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sigil_proto.h"

enum { STORAGE_NONE = 0, STORAGE_READY, STORAGE_LOGGING, STORAGE_ERROR };

// Mounts the card (never formats it) and starts the writer task. model goes into the
// file header. The shared SPI bus must already be initialised.
void storage_start(const char *model, const char *fw_version);

// Queue one observation; never blocks. Dropped silently if the queue is full, the card
// is absent, logging is off, or the fix has no position/date yet.
// Nothing is logged until the GPS has a real lock: a position with a known accuracy (the
// module's GGA has arrived, so hdop > 0) held for STORAGE_LOCK_SETTLE_S seconds without a
// break. Right after a cold start the first fixes come before the accuracy and can be off.
#define STORAGE_LOCK_SETTLE_S 5
void storage_log(bool ble, const char *mac, const char *name, const char *enc,
                 int channel, int rssi, const sigil_gps_t *g);

void storage_set_enabled(bool on);
bool storage_enabled(void);
// The board is (or is no longer) a cluster node. A file written while it is one gets a
// "sigil_NNNN.csv.node" marker beside it: its rows also went to the core, so the Logs screen
// shows it with an asterisk as a duplicate of the core's log. The CSV itself is unchanged.
void storage_set_node(bool node);
void storage_new_file(void);                 // close the current file and start a new drive (see below)
// Repeats: each drive logs a Wi-Fi BSSID at most twice (the second time only from a position
// LOGDEDUP_MOVE_M away) and a BLE address once; the board's own addresses never. A drive starts
// at boot, at storage_new_file() and after 30 minutes without a usable sighting.
unsigned storage_repeats_skipped(void);      // sightings left out as repeats this drive
void storage_status(int *state, int *file_no, unsigned *rows);
// Copies the most recent row written to the card (without its newline); empty if none.
void storage_last_row(char *out, size_t cap);

bool storage_present(void);                  // a card is mounted
int storage_fat_drive(void);                 // FatFs drive number of the card ("<n>:/..."), for directory listings
// Waits for queued rows to reach the card, then closes the current file. Call with
// scanning stopped; used before the log files are read back for upload.
void storage_close_wait(void);
// Closes the current file without waiting for the queue to drain (scanning may go on; the
// next row opens a new file). Used before deleting the file that is being written.
void storage_close_now(void);
// LoRa packets (T-Deck): one CSV row (with its newline) appended to sigil/lora/lora_NNNN.csv,
// a file per session in its own folder so uploads never pick it up. Never blocks.
void storage_lora(const char *row);
// Anti-surveillance detections: rows go to sigil/detect/detect_NNNN.csv the same way.
void storage_detect(const char *row);
