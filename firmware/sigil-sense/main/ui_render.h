// On-device status screen for sigil-sense: pure drawing code, no hardware access.
// Renders into a UI_W x UI_H RGB565 framebuffer so it can be previewed on a PC
// (tools/ui_preview.c) as well as pushed to the panel (display.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Logical screen size. The display driver may enlarge it: a 240x320 panel uses 120x160
// drawn at 2x. Set per board by the build (SIGIL_UI_W / SIGIL_UI_H).
#ifdef SIGIL_UI_W
#define UI_W SIGIL_UI_W
#define UI_H SIGIL_UI_H
#else
#define UI_W 128
#define UI_H 128
#endif
#define UI_HIST 16          // activity history bars per radio (one bar per second)
#define UI_LOG_ROWS ((UI_H - 43) / 11)   // files listed at once on the Logs screen
#define UI_CL_LIST 16       // nodes the core lists (CL_MAX_NODES)

// ---- Detect screen (anti-surveillance) ----
#define UI_DET_ROWS 8
#define UI_DET_KV 16
enum { UI_DET_LIST, UI_DET_ITEM, UI_DET_HUNT };
typedef struct {
    int view;                        // UI_DET_*
    int sel, top, total, n;          // list
    struct { char tag[12]; char name[30]; char right[8]; uint8_t tag_c; bool alert; } row[UI_DET_ROWS];
    char title[20];                  // item / hunt
    int kv_n, kv_top;
    struct { char k[8]; char v[30]; uint8_t c; } kv[UI_DET_KV];
    char hunt_name[30];
    int hunt_rssi, hunt_best, hunt_trend;   // trend: -1 further, 0 steady, 1 closer
    bool hunt_live;                  // heard in the last few seconds
} ui_det_t;

// ---- LoRa screen (boards with an SX1262) ----
// A hub of rows (two chats, nodes, packets, spectrum, radio) leading to lists, details, the
// chats and a band view. The caller fills only what the current view draws.
#define UI_LORA_ROWS 8      // list rows on screen at once
#define UI_LORA_KV 40       // detail lines (scrolled UI_LORA_KV_VIS at a time)
#define UI_LORA_KV_VIS 9
// What actually fits between the 15 px header and the 12 px hint bar: list rows are 11 px,
// detail lines 10 px. Tall panels keep the full counts; 160x80 gets 4 rows and 5 lines.
#define UI_FIT_(pitch) ((UI_H - 15 - 3 - 12) / (pitch))
#define UI_LIST_VIS (UI_FIT_(11) < UI_LORA_ROWS ? UI_FIT_(11) : UI_LORA_ROWS)
#define UI_KV_VIS (UI_FIT_(10) < UI_LORA_KV_VIS ? UI_FIT_(10) : UI_LORA_KV_VIS)
// Narrow screens (120 px) put a detection's long values on their own line, so how many
// entries fit varies; they scroll one entry at a time up to the last.
#define UI_KV_WRAP (UI_W < 140)
#define UI_LORA_CHAT 12     // chat messages handed to the renderer (newest first)
#define UI_LORA_BINS 104    // spectrum bins, 250 kHz from 902 MHz
enum { UI_LORA_HUB, UI_LORA_NODES, UI_LORA_NODE, UI_LORA_PKTS, UI_LORA_PKT, UI_LORA_CHAT_VIEW, UI_LORA_SPECTRUM };
enum { UI_LORA_HUB_MT, UI_LORA_HUB_MC, UI_LORA_HUB_NODES, UI_LORA_HUB_PKTS, UI_LORA_HUB_SPEC, UI_LORA_HUB_RADIO, UI_LORA_HUB_ROWS };
enum { UI_LNET_MT, UI_LNET_MC, UI_LNET_LW, UI_LNET_SWEEP };   // same order as LP_NET_*
enum { UI_LC_WHITE, UI_LC_VOLT, UI_LC_PINK, UI_LC_GREY, UI_LC_BLUE };
typedef struct {
    int view;                        // UI_LORA_*
    bool present;                    // the board has a working LoRa radio
    int sel, top, total;             // hub row / list: highlighted entry, first shown, count
    // hub
    char tuned[28];                  // what the radio is on now: "LONGFAST 906.875"
    int tuned_net;                   // UI_LNET_* of it
    bool held;                       // survey paused by a chat, a lock or the spectrum view
    char radio[14];                  // RADIO row: "SURVEY" or the locked preset
    unsigned nodes, pkts, mt_msgs, mc_msgs;
    int last_rssi;
    // lists (nodes or packets)
    int n;
    struct { uint8_t net; char name[34]; char right[10]; uint8_t right_c; } row[UI_LORA_ROWS];
    // details
    char title[24];
    int kv_n, kv_top;
    struct { char k[8]; char v[30]; uint8_t c; } kv[UI_LORA_KV];
    // chat
    int chat_net, chat_n, chat_scroll;   // scroll: lines up from the newest
    char chat_preset[12];
    struct { char who[24]; char text[200]; bool mine, sent; } chat[UI_LORA_CHAT];   // newest first
    char compose[160];
    // spectrum
    int8_t spec[UI_LORA_BINS];       // dBm, -128 = none yet
    double mark_mhz[8]; uint8_t mark_net[8]; int marks;   // preset frequencies to tick
} ui_lora_t;

typedef struct {
    unsigned wifi_uniq, wifi_pkts;   // access points seen / beacon+probe-response frames
    unsigned ble_uniq, ble_pkts;     // BLE devices seen / advertisements
    unsigned uptime_s;
    int channel;                     // current Wi-Fi channel
    int band;                        // SIGIL_BAND_* (0 = 2.4 GHz, 1 = 5 GHz, 2 = dual)
    bool scanning;                   // false after a "stop" command
    bool gps_present, gps_fix;
    bool gps_data;                   // well-formed NMEA is arriving from the module
    int gps_view;                    // satellites in view (while searching)
    bool gps_phone;                  // the position comes from the phone (Bluetooth), not a GPS module
    uint8_t wifi_hist[UI_HIST];      // frames per second, newest last, already scaled 0..255
    uint8_t ble_hist[UI_HIST];

    int screen;                      // UI_SCREEN_*
    int menu_sel;                    // highlighted row on the menu screen
    int menu_anim;                   // highlight bar building in from the right edge: 0..256 (256 = full)
    bool wifi_on, ble_on;            // radio switches (independent of pause)
    int sats; double lat, lon;       // GPS detail
    int hour, min, sec;              // UTC, valid when gps_time is true
    bool gps_time;
    int sd_state;                    // 0 no card, 1 ready, 2 logging, 3 error (STORAGE_*)
    bool sd_enabled;
    int sd_file; unsigned sd_rows;   // current log file number and rows written
    unsigned dropped;                // serial lines dropped because nothing read them fast enough

    // Upload screen
    bool up_wifi; char up_ssid[11];  // network to join (name cut to fit)
    uint8_t up_svc[3];               // per service (WiGLE, WDGWars, Wardrift): UI_UP_*
    uint16_t up_sent[3];             // files accepted in the last run
    int up_pending;                  // log files waiting to be sent
    int up_retry;                    // log files with a failed upload
    bool up_busy, up_failed;
    int up_sel;                      // highlighted row: 0..2 = one service, UI_UP_ALL = every one with a key, UI_UP_RETRY = failed files only
    char up_msg[20];                 // status line

    // Logs screen: the saved log files, newest first, and what each service did with them
    int log_total, log_sel, log_top; // files on the card, highlighted one, first one listed
    int log_err, log_wait;           // files with a failed upload / with something still to send
    int log_n;                       // entries filled in log_row
    struct { int no; uint32_t bytes; uint8_t st[3]; bool node; } log_row[UI_LOG_ROWS];   // st: UI_LOG_* per service; node: written as a cluster node (shown with *)
    bool log_detail;                 // showing one file instead of the list
    int log_d_no; uint32_t log_d_bytes;
    bool log_d_node;                 // the opened file was written as a node (duplicate of the core's log)
    long log_d_rows;                 // -1 = not known
    bool log_d_loading;              // the card is still being read
    char log_d_date[12];             // "11-15 00:12" of the first row, or empty
    uint8_t log_d_st[3];
    int log_act;                     // opened file's bar: 0 BACK / 1 DELETE (NO / YES while confirming)
    bool log_confirm;                // asking "DELETE?"
    char log_note[20];
    bool locked;                     // touch screen locked (double tap in the centre)
    int unlock_n;                    // taps counted toward unlocking (of 5)
    int lock_msg;                    // UI_LOCK_*: the panel shown just after locking, a tap, or unlocking
    bool pair_confirm;               // pair_code is a number to compare: the person confirms it on Rune
    uint32_t pair_code;              // Bluetooth pairing code to type on the phone, or 0               // brief message on the list bar, e.g. "DELETED 0020"
    char log_d_note[3][16];          // per service: when it was sent, or why it failed

    // Cluster screen
    int cl_role;                     // 0 off, 1 core, 2 node (CLUSTER_*)
    bool cl_linked;                  // core: a node is present / node: paired to a core
    int cl_nodes;                    // core: nodes currently linked
    int cl_home;                     // home channel the cluster meets on
    unsigned cl_rx, cl_tx, cl_drop;  // records received (core) / sent, dropped (node)
    char cl_id[5];                   // this board's short ID ("A1B0"), shown in the header
    char cl_core_id[5];              // node: the core it is paired to, or ""
    int cl_list_n;                   // core: nodes in cl_list
    struct { char id[5]; unsigned rx; unsigned age; } cl_list[UI_CL_LIST];   // core: linked nodes, join order

    const ui_lora_t *lora;           // LoRa screen data; NULL on boards without LoRa
    int det_unseen;                  // serious detections not looked at: draws the header eye
    bool det_high;                   // one of them is high confidence (the eye blinks)
    const ui_det_t *det;             // Detect screen data (filled only while it is shown)
    bool batt_present;               // a battery gauge reports a real cell: header battery icon
    int batt_pct;                    // 0..100
    bool batt_charging;
    int batt_mv;                     // cell voltage from the battery reader, 0 = none (Status screen)
    bool stopped;                    // wardrive stopped: Live shows a STOPPED banner
    bool auto_core;                  // starts itself on pairing with a core; the device cannot stop it
} ui_stats_t;

enum { UI_SCREEN_LIVE, UI_SCREEN_STATUS, UI_SCREEN_MENU, UI_SCREEN_UPLOAD, UI_SCREEN_LOGS, UI_SCREEN_CLUSTER, UI_SCREEN_DETECT, UI_SCREEN_LORA, UI_SCREEN_COUNT };
enum { UI_CL_OFF, UI_CL_CORE, UI_CL_NODE };
enum { UI_LOCK_NONE, UI_LOCK_LOCKED, UI_LOCK_UNLOCKED };
#define UI_UNLOCK_TAPS 5     // cl_role values (match CLUSTER_* in cluster.h)
enum { UI_LOG_WAITING, UI_LOG_SENT, UI_LOG_ERROR, UI_LOG_NOKEY, UI_LOG_EMPTY };   // same order as UPLOG_*
#define UI_UP_ALL 3
#define UI_UP_RETRY 4         // resend only the failed files
#define UI_UP_ROWS 5
enum { UI_UP_NOKEY, UI_UP_READY, UI_UP_SENDING, UI_UP_DONE, UI_UP_FAILED };
enum { UI_MENU_DRIVE, UI_MENU_WIFI, UI_MENU_BLE, UI_MENU_BAND, UI_MENU_SDLOG, UI_MENU_NEWFILE, UI_MENU_COUNT };

// Pixels are RGB565. When swap_bytes is true each pixel is stored high byte first,
// which is the order an SPI panel wants when the buffer is sent as raw bytes.
void ui_render(uint16_t *fb, const ui_stats_t *s, unsigned frame, bool swap_bytes);

// One frame of the block wipe between two screens: solid green blocks cover the old
// screen cell by cell, hold for a frame, then uncover the new screen cell by cell.
// step runs 0 .. UI_WIPE_STEPS-1.
#define UI_WIPE_STEPS 7
#define UI_WIPE_SWAP 3          // first step drawn over the new screen (everything covered)
// Which of the six wipe cells are solid at a step (bit n = cell n), and where a cell is
// (cell -1 = the header strip). Lets a slow panel resend only what changed between steps.
uint8_t ui_wipe_mask(int step);
void ui_wipe_cell(int c, int *x, int *y, int *w, int *h);
void ui_render_wipe(uint16_t *fb, const ui_stats_t *s, unsigned frame, bool swap_bytes,
                    int from_screen, int to_screen, int step);

// Menu geometry, for touch screens: top y of a row, and the row at a y (or -1).
int ui_menu_row_y(int row);
int ui_menu_row_at(int y);

// Logs list geometry, for touch screens: the list row at a y (0 = first listed), or -1.
int ui_log_row_at(int y);

// Upload screen row at a y (0..UI_UP_ROWS-1), or -1 if the tap is outside a row or in the
// guard band between rows.
int ui_upload_row_at(int y);

// LoRa screen geometry, for touch screens: hub row / list row at a y, or -1.
int ui_lora_hub_row_at(int y);
int ui_lora_list_row_at(int y);
// Detect screen list row at a y, or -1; and whether a tap is on the header eye.
int ui_det_row_at(int y);
bool ui_eye_at(int x, int y);
// Width in pixels of s in the LoRa views' proportional text, for wrapping.
int ui_ptext_w(const char *s);
#define UI_LORA_KV_X 44     // detail values start here when there is a key
