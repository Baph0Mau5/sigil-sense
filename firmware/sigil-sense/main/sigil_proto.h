// sigil-sense line protocol: NDJSON-ish records, one per line, each prefixed "@SIGIL ".
// Pure string building + command parsing so it can be unit-tested on a host with gcc.
#ifndef SIGIL_PROTO_H
#define SIGIL_PROTO_H
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#define SIGIL_PREFIX "@SIGIL "
#define SIGIL_BAND_2G4 0
#define SIGIL_BAND_5G  1
#define SIGIL_BAND_DUAL 2

// ---- recognising our own boards on the air ----
// Every board advertises the Sigil control service (ble_ctl.h). Its UUID as the 16 bytes that
// appear in an advertisement (little-endian).
extern const uint8_t SIGIL_SVC_UUID_LE[16];
// True if raw BLE advertising data lists that service: the advertiser is a Sigil board, which
// is never logged, passed to the core or watched as a possible tracker.
bool sigil_adv_is_board(const uint8_t *adv, int len);
// True if mac is base, base+1, base+2 or base+3: a board's Wi-Fi station, soft-AP, Bluetooth
// and base MACs are all derived from its base MAC that way.
bool sigil_mac_near(const uint8_t base[6], const uint8_t mac[6]);

typedef struct {
    double lat, lon, alt, speed_mps;
    int fix;          // 0 none, 2 2D, 3 3D
    int sats;
    bool valid;       // true if lat/lon are usable
    double hdop;      // horizontal dilution of precision, 0 if unknown
    int year, mon, day, hour, min, sec;   // UTC from the last RMC; year 0 = no date yet
    uint16_t held_s;  // seconds this fix has been held without a break (0 = just acquired)
} sigil_gps_t;

// A GPS fix included on a detection record (NULL -> no position fields emitted).
// Each builder writes a full line incl. trailing '\n' into out[0..cap-1], NUL-terminated,
// and returns the string length (excluding NUL), or -1 if it would not fit.

int sigil_fmt_hello(char *out, size_t cap, const char *fw, const char *chip, int band, bool gps);
int sigil_fmt_wifi(char *out, size_t cap, const char *mac, const char *ssid, int channel,
                  int rssi, const char *enc, const sigil_gps_t *g);
int sigil_fmt_ble(char *out, size_t cap, const char *mac, const char *name, int rssi,
                 const char *addr_type, const sigil_gps_t *g);
int sigil_fmt_gps(char *out, size_t cap, const sigil_gps_t *g);
int sigil_fmt_nmea(char *out, size_t cap, const char *sentence);
int sigil_fmt_stat(char *out, size_t cap, unsigned wifi_count, unsigned ble_count,
                  unsigned uptime_s, int channel, bool run);

// JSON string escaper (used for SSID / BLE names, which are attacker-controlled).
// Writes a quoted, escaped copy of src into out; returns bytes written (excl NUL) or -1.
int sigil_json_quote(char *out, size_t cap, const char *src);

// ---- command parsing (host -> device), one JSON object or bare word per line ----
typedef enum { SIGIL_CMD_NONE, SIGIL_CMD_SCAN, SIGIL_CMD_STOP, SIGIL_CMD_BAND,
               SIGIL_CMD_HOP, SIGIL_CMD_GPSBAUD, SIGIL_CMD_ID, SIGIL_CMD_NMEA_PASS } sigil_cmd_kind;

typedef struct {
    sigil_cmd_kind kind;
    bool wifi, ble;     // for SCAN
    int band;           // for BAND
    int hop_ms;         // for HOP
    int gps_baud;       // for GPSBAUD
    bool on;            // for NMEA_PASS
} sigil_cmd_t;

// Parse one received line. Returns true if a known command was recognised.
bool sigil_parse_cmd(const char *line, sigil_cmd_t *out);

#endif
