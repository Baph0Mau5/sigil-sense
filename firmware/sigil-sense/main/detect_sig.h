// Anti-surveillance signatures: matching Wi-Fi and Bluetooth sightings against known
// surveillance gear, trackers and attack tools, plus the pure state machines behind
// "deauth flood" and "this tracker is following you". No ESP-IDF dependencies, so it is
// tested on the PC (test/test_firmware.c).
//
// The signature values (MAC prefixes, Bluetooth company IDs, service UUIDs, names) are
// public facts gathered from vendor registries and community research (flock-you,
// SquachWatch's DETECTIONS.md, AirGuard, ASTM F3411); the matching code is Sigil's own.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    DT_NONE,
    // surveillance gear
    DT_FLOCK, DT_ALPR, DT_AXON, DT_RAVEN, DT_GLASSES, DT_DRONE, DT_CAMERA, DT_RING,
    // trackers
    DT_AIRTAG, DT_TILE, DT_SMARTTAG, DT_FINDHUB, DT_TRACKER,
    // attacks and pentest tools
    DT_SKIMMER, DT_FLIPPER, DT_PINEAPPLE, DT_PWNAGOTCHI, DT_DEAUTH, DT_EVILTWIN,
    // the user's own watch list
    DT_WATCH,
    // LoRa mesh nodes heard over Bluetooth (Meshtastic, MeshCore): informational, never alerts.
    // Added last so the numbers of the types above stay the same.
    DT_MESH,
    DT_COUNT
} ds_type_t;
enum { DS_LOW, DS_MED, DS_HIGH };

typedef struct {
    uint8_t type, conf;          // ds_type_t, DS_*
    char label[24];              // vendor or product, e.g. "Axon", "Flock battery"
    char why[24];                // what matched, e.g. "OUI 00:25:DF", "NAME", "UUID FD5A"
    bool has_pos;                // drones (Remote ID): where it says it is
    double lat, lon;
    char serial[24];             // drones: Remote ID serial / session ID
} ds_hit_t;

const char *ds_type_name(int t);     // "FLOCK", "AIRTAG", ...
bool ds_is_tracker(int t);           // AirTag, Tile, SmartTag, Find Hub, generic tracker
// Whether a type raises the header eye by itself. Cameras, doorbells and trackers that are
// not following are only logged.
bool ds_alerts(int t);

// Wi-Fi: a transmitter's MAC (any frame), a network name (beacon / probe), the tagged
// elements of a beacon (Remote ID vendor element, Pwnagotchi's JSON).
bool ds_wifi_mac(const uint8_t mac[6], ds_hit_t *h);
bool ds_ssid(const char *ssid, ds_hit_t *h);
bool ds_wifi_ies(const uint8_t *ies, size_t n, ds_hit_t *h);
// Bluetooth LE: the raw advertising data and the device name (may be empty).
bool ds_ble(const uint8_t *adv, size_t n, const char *name, ds_hit_t *h);
// One ASTM F3411 Remote ID message or message pack (25 bytes each); fills serial/position.
bool ds_remote_id(const uint8_t *msg, size_t n, ds_hit_t *h);

// Deauth / disassociation flood: 12 frames in 3 s from one sender, 6 of them to broadcast,
// or 24 broadcast frames from anyone. Returns true once when a flood starts (then quiet for
// 60 s).
#define DS_DEAUTH_SLOTS 8
typedef struct {
    struct { uint8_t mac[6]; uint16_t n, bcast; uint32_t t0; } s[DS_DEAUTH_SLOTS];
    uint16_t bcast_any; uint32_t bcast_t0, quiet_until;
} ds_deauth_t;
bool ds_deauth_feed(ds_deauth_t *d, const uint8_t tx[6], bool broadcast, uint32_t now_ms);

// Following: a tracker that keeps turning up while we move. Sightings are fed with our
// position; it is "following" once it has been seen at 3 or more places at least 500 m
// apart, over at least 10 minutes, spanning at least 1 km.
#define DS_FOLLOW_PLACE_M 500.0
#define DS_FOLLOW_SPAN_M 1000.0
#define DS_FOLLOW_MIN_S 600
typedef struct {
    double lat0, lon0, plat, plon;    // first place, last counted place
    uint32_t t0;                      // first sighting (s)
    uint16_t places;
    float span_m;                     // farthest from the first place
    bool started, following;
} ds_follow_t;
bool ds_follow_feed(ds_follow_t *f, double lat, double lon, uint32_t now_s);

// Watch list patterns: "AA:BB:CC" (MAC prefix) or a case-insensitive glob (* and ?) matched
// against network and device names. Patterns need at least two fixed characters.
bool ds_watch_valid(const char *pat);
bool ds_watch_match(const char *pat, const uint8_t mac[6], const char *name);
