// Anti-surveillance detection at run time (all boards): the radio callbacks hand every
// sighting to detect_wifi_frame / detect_ble_adv, which match it against detect_sig.c and
// queue hits for a small task. The task keeps a list of detected devices, works out which
// trackers are following (GPS), logs to the SD card (sigil/detect/) and tells the host.
//
// Alerts are deliberately quiet: nothing pops up. A serious detection (surveillance gear,
// attack tools, a watch-list hit, a tracker that is following) only sets the "unseen" count
// that draws a small eye in the screen header; looking at the Detect screen clears it.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "detect_sig.h"
#include "sigil_proto.h"

typedef struct {
    void (*emit)(const char *line, int len);
    bool (*fix)(sigil_gps_t *out);
} detect_hooks_t;

typedef struct {
    uint8_t mac[6];
    bool ble;
    uint8_t type, conf;               // ds_type_t, DS_*
    char label[24], why[24];
    char name[33];                    // network or device name heard with it
    int8_t rssi, best;
    uint8_t ch;                       // Wi-Fi channel (0 for Bluetooth)
    uint32_t first_s, last_s;         // uptime seconds
    uint16_t count;
    bool alert;                       // raised the eye
    bool following;                   // a tracker seen across several places
    uint16_t places; float span_m;
    bool has_pos; double lat, lon;    // drones: where Remote ID says it is
    bool heard_fix; double my_lat, my_lon;   // where we were when we last heard it
    ds_follow_t fol;
} det_t;

void detect_start(const detect_hooks_t *hooks);
// From the radio callbacks (fast; never block).
void detect_wifi_frame(const uint8_t *frame, int len, int rssi, int channel);
void detect_ble_adv(const uint8_t mac[6], const uint8_t *adv, int len, int rssi);
// Header eye: serious detections not looked at yet; high = one of them is high confidence.
void detect_unseen(int *count, bool *high);
void detect_mark_seen(void);
// The list, most recently heard first.
int detect_count(void);
bool detect_at(int i, det_t *out);
bool detect_find(const uint8_t mac[6], uint8_t type, det_t *out);
// Hunt: follow one device's signal live.
void detect_hunt(const uint8_t mac[6], bool ble);      // NULL stops
bool detect_hunt_read(int *rssi, uint32_t *age_ms, int *best);
// Serial: "detect", "detect clear", "watch", "watch add <pattern>", "watch del <n>".
void detect_command(const char *line);
