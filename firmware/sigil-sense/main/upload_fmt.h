// Request building and response reading for the three upload services (WiGLE, WDGWars,
// Wardrift). Pure string code with no hardware access, so it is unit-tested on a PC.
#pragma once
#include <stdbool.h>
#include <stddef.h>

enum { UP_WIGLE, UP_WDG, UP_WARDRIFT, UP_SVC_COUNT };

#define UP_BOUNDARY "----SigilSenseBoundaryQ7x2Lm9"
#define UP_WARDRIFT_MAX_BYTES 10485760L        // Wardrift refuses files over 10 MiB
// Log files are split so every one fits every service. Wardrift's 10 MiB is the smallest
// known limit (WiGLE and WDGWars publish none), so a file is closed at 9 MiB (user's choice,
// 2026-11-15): about 95,000 rows. That is close to the ~100k-line cap some WiGLE users
// report; if WiGLE rejects a part, lower this first. The next row starts a new numbered
// file with its own header, so each part uploads on its own.
#define SIGIL_LOG_SPLIT_BYTES (9L * 1024 * 1024)

typedef enum {
    UP_R_OK,        // accepted
    UP_R_DUP,       // the service already has this file: treat as sent
    UP_R_AUTH,      // key refused: no point trying more files
    UP_R_TOOBIG,    // file over the service's size limit
    UP_R_FAIL,      // anything else; try again on a later run
    UP_R_WAIT,      // rate limited: wait up_retry_after() seconds and send the same file again
} up_result_t;

// Opening of a multipart/form-data body carrying one CSV file in the field "file", and
// the closing boundary. Each returns the length written, or -1 if it does not fit.
int up_multipart_head(char *out, size_t cap, const char *filename);
int up_multipart_tail(char *out, size_t cap);

// "Basic <base64(name:token)>" for WiGLE. Returns length or -1.
int up_basic_auth(char *out, size_t cap, const char *name, const char *token);

// What an HTTP status and response body mean for a given service.
up_result_t up_classify(int svc, int http_status, const char *body);

// Seconds a rate-limited reply asks us to wait: a "retry_after" number, or the figure in
// a message such as "Cooldown - wait 53s before uploading again". 10 if neither is there;
// never more than 120.
int up_retry_after(const char *body);

// Copies the "message" (or "error") string out of a JSON response body, for display.
// Leaves out empty if there is none.
void up_body_message(const char *body, char *out, size_t cap);

// True if the start of a log file holds at least one row after the two header lines.
bool up_csv_has_rows(const char *buf, size_t len);

// Splits a "key=value" settings line in place. Leading/trailing blanks and the line end
// are removed; blank lines and lines starting with '#' return false.
bool up_parse_kv(char *line, const char **key, const char **val);

// ---- log files and their upload markers ----
// A log is sigil_<n>.csv. Upload receipts live in sigil/uploads.json (upload_db.h); the
// marker files used before it (sigil_<n>.csv.<svc>, sigil_<n>.csv.<svc>.err) are still
// recognised so they can be moved into it.
const char *up_svc_ext(int svc);                 // ".wigle", ".wdg", ".wardrift"

enum { UP_NAME_NONE = -1, UP_NAME_LOG = 0, UP_NAME_SENT = 1, UP_NAME_ERR = 1 + UP_SVC_COUNT,
       UP_NAME_NODE = 1 + 2 * UP_SVC_COUNT };   // ".node": written while the board was a cluster node
// What a file name in the log folder is: UP_NAME_LOG, UP_NAME_SENT + svc, UP_NAME_ERR + svc, UP_NAME_NODE,
// or UP_NAME_NONE. *no gets the log number.
int up_log_name(const char *name, int *no);

// Counts the rows of a log file fed in pieces, and keeps the FirstSeen time of the first
// and last row. partial is set by up_scan_end() when the file stops in the middle of a row.
typedef struct {
    long rows;
    bool partial;
    char first[20], last[20];
    int line, field, len, clen;                  // parser position
    char cur[20];
} up_scan_t;
void up_scan_init(up_scan_t *s);
void up_scan_feed(up_scan_t *s, const char *buf, size_t n);
void up_scan_end(up_scan_t *s);
