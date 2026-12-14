#pragma once
#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <bt/bt_service/bt.h>

#define LINE_MAX 512

typedef enum {
    ScreenWifi,
    ScreenSubGhz,
} Screen;

typedef struct {
    uint32_t heard_at; // tick of the last @SIGIL line, 0 = never
    char id[8], board[20], role[8];
    bool run, info_sd;
    uint32_t wifi, ble;
    int ch;
    int fix, sats;
    float lat, lon, alt;
    uint32_t gps_at; // tick of the last gps line
    char sd_state[12];
    uint32_t sd_rows;
    int nodes;
    bool linked;
    char detect[22];
    uint32_t detect_at;
    BtStatus bt;
    bool bt_ours;
    uint32_t to_host;
    uint32_t tx_drops; // lines the host never confirmed
} Model;

typedef struct SubGhzScan SubGhzScan;

typedef struct App App;

// Send one JSON line to the host over the Bluetooth bridge (no-op when nobody is linked).
void host_send(App* app, const char* json);
// The board's current GPS fix, if it has a fresh one (< 5 s old).
bool app_fix(App* app, float* lat, float* lon, float* alt);
// Ask the GUI to redraw.
void app_redraw(App* app);

// ---- Sub-GHz survey (subghz.c) ----
SubGhzScan* subghz_scan_alloc(App* app);
void subghz_scan_free(SubGhzScan* s);
void subghz_scan_toggle(SubGhzScan* s);
bool subghz_scan_running(SubGhzScan* s);
void subghz_scan_band(SubGhzScan* s, int dir);
// 0 = 433 path, 1 = 900 path, 2 = both on one radio, 3 = dual: the board's CC1101 on 433 and
// the Flipper's own on 900 at the same time (one radio, all bands, if the board's does not answer).
void subghz_scan_set_band(SubGhzScan* s, int band);
// {"t":"subghzstat",...} for the host: run state, radio ("ext" | "int" | "dual"), band, current
// channel (dual adds mhz2/mod2/rssi2 for the Flipper's own radio), counts.
void subghz_scan_status(SubGhzScan* s, char* out, size_t cap);
void subghz_scan_draw(SubGhzScan* s, Canvas* c);
