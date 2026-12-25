// Sends the SD card's log files to WiGLE, WDGWars and Wardrift over Wi-Fi. Scanning stops
// while an upload runs, because the same radio has to join a network, and resumes after.
// Compiled to stubs when the board has no SD card.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "upload_fmt.h"

#define UPLOAD_TEST 0x100
#define UPLOAD_RETRY 0x200   // only the files a service failed on last time, and only to that service
enum { UPLOAD_IDLE, UPLOAD_WIFI, UPLOAD_SENDING, UPLOAD_DONE, UPLOAD_FAILED };
enum { UPSVC_NOKEY, UPSVC_READY, UPSVC_SENDING, UPSVC_DONE, UPSVC_FAILED };

typedef struct {
    int state;                          // UPLOAD_*
    bool wifi_set;
    char ssid[33];
    uint8_t svc[UP_SVC_COUNT];          // UPSVC_* per service
    uint16_t sent[UP_SVC_COUNT];        // files accepted in the last run
    uint16_t failed[UP_SVC_COUNT];
    int pending;                        // log files not yet sent to every service with a key
    int failed_files;                   // log files with a failed upload still outstanding
    char msg[20];                       // short line for the screen
} upload_status_t;

typedef struct {
    void (*emit)(const char *line, int len);    // queue one protocol line for the host
    void (*radio)(bool take);                   // true: stop scanning, hand the radio over; false: resume
    void (*now)(char *out, size_t cap);         // UTC date and time from the GPS, or "" if unknown
} upload_hooks_t;

// Reads the settings file /sigil/upload.txt from the card. Call after storage_start().
void upload_init(const upload_hooks_t *hooks);
// Saved Wi-Fi network i (0..3) from the card's upload settings; false if none (OTA over Wi-Fi uses them).
bool upload_saved_net(int i, char *ssid, size_t scap, char *pass, size_t pcap);

// Starts a run in the background. mask has one bit per service (1 << UP_WIGLE, ...);
// 0 means every service that has a key. Add UPLOAD_RETRY to resend only the files whose
// last attempt failed, each only to the service that failed it. Add UPLOAD_TEST to only check the network and
// the keys, sending nothing. Returns false if a run is already going or
// nothing can be sent; the reason is in the status message.
bool upload_start(unsigned mask);
// Like upload_start, but sends only log file `no` (to the services in mask).
bool upload_start_file(unsigned mask, int no);

void upload_status(upload_status_t *out);       // cheap; safe to call from the display task
void upload_emit_status(void);                  // rescans the card, then sends the status to the host

// Stores one setting in the card's settings file: wifi_ssid, wifi_pass (and wifi_ssid2..4,
// wifi_pass2..4 for more networks, tried in that order), wigle_name,
// wigle_token, wdg_key, wardrift_key. An empty value clears it. Returns 1 stored, 0 unknown key, -1 refused.
int upload_set(const char *key, const char *value);

// ---- looking through the saved logs ----
// What happened to one log file at one service.
enum { UPLOG_WAITING,       // not sent yet
       UPLOG_SENT,          // the service accepted it
       UPLOG_ERROR,         // the last attempt failed; it is tried again on the next run
       UPLOG_NOKEY,         // not sent, and no key is set for the service
       UPLOG_EMPTY };       // the file has no rows: nothing to send

typedef struct { int no; uint32_t bytes; uint8_t st[UP_SVC_COUNT]; bool node; } upload_log_t;   // node: written as a cluster node
// Counted per file: sent = every service with a key has it; errors = at least one failed
// attempt outstanding; waiting = something still to send and no error.
typedef struct { int total, sent, errors, waiting; } upload_logs_sum_t;

typedef struct {
    int no;
    uint32_t bytes;
    bool loaded;                        // false while the card is still being read
    long rows;                          // -1 = not counted
    bool partial;                       // the file ends in the middle of a row
    char first[20], last[20];           // time of the first and last row
    struct {
        uint8_t state;                  // UPLOG_*
        int http;                       // for an error: the HTTP status, 0 if there was no answer
        char result[14];                // for an error: bad_key, too_big, failed, rate_limited
        char when[20];                  // UTC time of the upload or the failed attempt, if known
        char msg[100];                  // for an error: what the service or the connection said
    } svc[UP_SVC_COUNT];
} upload_log_detail_t;

// The list is kept in memory (the newest 200 files). upload_logs_refresh() re-reads the
// card in the background; an upload run keeps the list up to date by itself.
void upload_logs_refresh(void);
// Copies up to cap entries starting at index first, newest file first; returns how many.
// sum may be NULL. Cheap; safe to call from the display task.
int upload_logs(int first, upload_log_t *out, int cap, upload_logs_sum_t *sum);
// Picks the file whose details upload_log_detail() returns; they load in the background.
void upload_log_open(int no);
void upload_log_detail(upload_log_detail_t *out);
// Host commands `logs` (one record per file, then a summary) and `log <n>` (one file with
// its row count and each service's result). Call from the command task only.
void upload_emit_logs(void);
// Deletes one saved session: its log file and every upload marker next to it. If the file is
// the one being written, it is closed first (the next capture starts a new file). Refused
// while an upload is running. Returns UPDEL_*.
enum { UPDEL_OK = 0, UPDEL_BUSY, UPDEL_NOCARD, UPDEL_MISSING, UPDEL_FAILED };
int upload_log_delete(int no);
// Host command `logdel <n>`: deletes, then reports {"t":"logdel","no":n,"ok":..,"why":..}.
void upload_emit_log_delete(int no);
void upload_emit_log(int no);
void upload_emit_log_get(int no, long off);   // `logget`: a log's bytes, a window at a time
