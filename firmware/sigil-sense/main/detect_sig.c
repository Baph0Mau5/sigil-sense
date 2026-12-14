#include "detect_sig.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

static const char *const NAMES[DT_COUNT] = {
    "NONE", "FLOCK", "ALPR", "BODYCAM", "SHOTSPOTTER", "GLASSES", "DRONE", "CAMERA", "RING",
    "AIRTAG", "TILE", "SMARTTAG", "FIND HUB", "TRACKER",
    "SKIMMER", "FLIPPER", "PINEAPPLE", "PWNAGOTCHI", "DEAUTH", "EVIL TWIN", "WATCH", "MESH NODE" };
const char *ds_type_name(int t) { return t >= 0 && t < DT_COUNT ? NAMES[t] : "?"; }
bool ds_is_tracker(int t) { return t >= DT_AIRTAG && t <= DT_TRACKER; }
bool ds_alerts(int t) { return t != DT_NONE && t != DT_CAMERA && t != DT_RING && t != DT_MESH && !ds_is_tracker(t); }

static void hit(ds_hit_t *h, int type, int conf, const char *label, const char *why) {
    memset(h, 0, sizeof *h);
    h->type = (uint8_t)type; h->conf = (uint8_t)conf;
    snprintf(h->label, sizeof h->label, "%s", label);
    snprintf(h->why, sizeof h->why, "%s", why);
}

// ---- Wi-Fi MAC prefixes (IEEE OUI registry; sorted for binary search) ----
typedef struct { uint32_t oui; uint8_t type, conf; const char *label; } oui_t;
static const oui_t OUIS[] = {
    { 0x00047D, DT_ALPR, DS_MED, "Motorola Sol." },
    { 0x001337, DT_PINEAPPLE, DS_HIGH, "Hak5" },
    { 0x001885, DT_ALPR, DS_MED, "Motorola Sol." },
    { 0x001D96, DT_AXON, DS_MED, "WatchGuard" },
    { 0x001F92, DT_ALPR, DS_MED, "Motorola Sol." },
    { 0x0023BD, DT_AXON, DS_MED, "Digital Ally" },
    { 0x0025DF, DT_AXON, DS_HIGH, "Axon" },
    { 0x00408C, DT_CAMERA, DS_HIGH, "Axis" },
    { 0x00B463, DT_RING, DS_HIGH, "Ring" },
    { 0x021337, DT_PINEAPPLE, DS_MED, "Hak5 (local)" },
    { 0x04A85A, DT_DRONE, DS_MED, "DJI" },
    { 0x0C9AE6, DT_DRONE, DS_MED, "DJI" },
    { 0x187F88, DT_RING, DS_HIGH, "Ring" },
    { 0x242BD6, DT_RING, DS_HIGH, "Ring" },
    { 0x2857BE, DT_CAMERA, DS_HIGH, "Hikvision" },
    { 0x2CAA8E, DT_CAMERA, DS_HIGH, "Wyze" },
    { 0x343EA4, DT_RING, DS_HIGH, "Ring" },
    { 0x34D262, DT_DRONE, DS_MED, "DJI" },
    { 0x381D14, DT_DRONE, DS_HIGH, "Skydio" },
    { 0x4419B6, DT_CAMERA, DS_HIGH, "Hikvision" },
    { 0x481CB9, DT_DRONE, DS_MED, "DJI" },
    { 0x486264, DT_CAMERA, DS_HIGH, "Arlo" },
    { 0x4C43F6, DT_DRONE, DS_MED, "DJI" },
    { 0x4CCC34, DT_ALPR, DS_MED, "Motorola Sol." },
    { 0x50E467, DT_RING, DS_HIGH, "Ring" },
    { 0x54E019, DT_RING, DS_HIGH, "Ring" },
    { 0x58B858, DT_DRONE, DS_MED, "DJI" },
    { 0x5C475E, DT_RING, DS_HIGH, "Ring" },
    { 0x60601F, DT_DRONE, DS_MED, "DJI" },
    { 0x649A63, DT_RING, DS_HIGH, "Ring" },
    { 0x701AD5, DT_CAMERA, DS_HIGH, "Avigilon" },
    { 0x7C78B2, DT_CAMERA, DS_HIGH, "Wyze" },
    { 0x882985, DT_DRONE, DS_MED, "DJI" },
    { 0x8C5823, DT_DRONE, DS_MED, "DJI" },
    { 0x9003B7, DT_DRONE, DS_MED, "Parrot" },
    { 0x903AE6, DT_DRONE, DS_MED, "Parrot" },
    { 0x90486C, DT_RING, DS_HIGH, "Ring" },
    { 0x985949, DT_GLASSES, DS_MED, "Luxottica" },
    { 0x9C7613, DT_RING, DS_HIGH, "Ring" },
    { 0xA0143D, DT_DRONE, DS_MED, "Parrot" },
    { 0xA41162, DT_CAMERA, DS_HIGH, "Arlo" },
    { 0xAC9FC3, DT_RING, DS_HIGH, "Ring" },
    { 0xB41E52, DT_FLOCK, DS_HIGH, "Flock Safety" },
    { 0xB8A44F, DT_CAMERA, DS_HIGH, "Axis" },
    { 0xB8E28C, DT_ALPR, DS_MED, "Motorola Sol." },
    { 0xC056E3, DT_CAMERA, DS_HIGH, "Hikvision" },
    { 0xC4DBAD, DT_RING, DS_HIGH, "Ring" },
    { 0xCC3BFB, DT_RING, DS_HIGH, "Ring" },
    { 0xD03F27, DT_CAMERA, DS_HIGH, "Wyze" },
    { 0xD411D6, DT_RAVEN, DS_HIGH, "ShotSpotter" },
    { 0xD42DC5, DT_CAMERA, DS_HIGH, "i-PRO" },
    { 0xE0A700, DT_CAMERA, DS_HIGH, "Verkada" },
    { 0xE47A2C, DT_DRONE, DS_MED, "DJI" },
    { 0xFC9C98, DT_CAMERA, DS_HIGH, "Arlo" },
};
#define NOUI (int)(sizeof OUIS / sizeof OUIS[0])

bool ds_wifi_mac(const uint8_t m[6], ds_hit_t *h) {
    uint32_t o = (uint32_t)m[0] << 16 | m[1] << 8 | m[2];
    int lo = 0, hi = NOUI - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (OUIS[mid].oui == o) {
            char why[24];
            snprintf(why, sizeof why, "MAC %02X:%02X:%02X", m[0], m[1], m[2]);
            hit(h, OUIS[mid].type, OUIS[mid].conf, OUIS[mid].label, why);
            return true;
        }
        if (OUIS[mid].oui < o) lo = mid + 1; else hi = mid - 1;
    }
    return false;
}

static bool iprefix(const char *s, const char *p) {
    for (; *p; s++, p++) if (tolower((unsigned char)*s) != tolower((unsigned char)*p)) return false;
    return true;
}
static bool icontains(const char *s, const char *p) {
    for (; *s; s++) if (iprefix(s, p)) return true;
    return false;
}

bool ds_ssid(const char *s, ds_hit_t *h) {
    if (!s || !*s) return false;
    if (!strcasecmp(s, "Flock") || iprefix(s, "flock-") || iprefix(s, "Flock Camera")) { hit(h, DT_FLOCK, DS_HIGH, "Flock Safety", "SSID"); return true; }
    if (iprefix(s, "AB2-") || iprefix(s, "AB3-") || iprefix(s, "AB4-") || iprefix(s, "AXON-")) { hit(h, DT_AXON, DS_HIGH, "Axon body cam", "SSID"); return true; }
    if (iprefix(s, "Pineapple_")) { hit(h, DT_PINEAPPLE, DS_MED, "WiFi Pineapple", "SSID"); return true; }
    if (iprefix(s, "pwned")) { hit(h, DT_PINEAPPLE, DS_MED, "ESP deauther", "SSID"); return true; }
    return false;
}

// ---- Remote ID (ASTM F3411): 25-byte messages ----
static int32_t le32s(const uint8_t *p) { return (int32_t)((uint32_t)p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24); }
static void rid_one(const uint8_t *m, ds_hit_t *h) {
    int type = m[0] >> 4;
    if (type == 0) {                                          // Basic ID: UAS serial / registration
        char id[21];
        int k = 0;
        for (int i = 0; i < 20 && m[2 + i]; i++) id[k++] = (m[2 + i] >= 32 && m[2 + i] < 127) ? (char)m[2 + i] : '?';
        id[k] = 0;
        if (k && !h->serial[0]) snprintf(h->serial, sizeof h->serial, "%s", id);
    } else if (type == 1) {                                   // Location
        int32_t la = le32s(m + 5), lo = le32s(m + 9);
        if ((la || lo) && la >= -900000000 && la <= 900000000 && lo >= -1800000000 && lo <= 1800000000) {
            h->has_pos = true; h->lat = la / 1e7; h->lon = lo / 1e7;
        }
    }
}
bool ds_remote_id(const uint8_t *msg, size_t n, ds_hit_t *h) {
    if (n < 25) return false;
    hit(h, DT_DRONE, DS_HIGH, "Remote ID", "REMOTE ID");
    if ((msg[0] >> 4) == 0xF) {                               // message pack
        int size = msg[1], count = msg[2];
        if (size != 25) return true;
        for (int i = 0; i < count && 3 + (size_t)(i + 1) * 25 <= n; i++) rid_one(msg + 3 + i * 25, h);
    } else rid_one(msg, h);
    if (h->serial[0]) snprintf(h->label, sizeof h->label, "RID %.19s", h->serial);
    return true;
}

bool ds_wifi_ies(const uint8_t *ies, size_t n, ds_hit_t *h) {
    for (size_t i = 0; i + 2 <= n;) {
        uint8_t id = ies[i], len = ies[i + 1];
        if (i + 2 + len > n) break;
        const uint8_t *v = ies + i + 2;
        if (id == 221 && len >= 5 && v[0] == 0xFA && v[1] == 0x0B && v[2] == 0xBC && v[3] == 0x0D)   // Remote ID beacon
            return ds_remote_id(v + 5, (size_t)len - 5, h);
        i += 2 + len;
    }
    // Pwnagotchi: its beacons carry JSON with "pwnd_tot" and "name":"...".
    for (size_t i = 0; i + 8 <= n; i++) {
        if (memcmp(ies + i, "pwnd_tot", 8)) continue;
        hit(h, DT_PWNAGOTCHI, DS_HIGH, "Pwnagotchi", "BEACON JSON");
        for (size_t k = 0; k + 7 < n; k++) {
            if (memcmp(ies + k, "\"name\"", 6)) continue;
            size_t a = k + 6;
            while (a < n && (ies[a] == ' ' || ies[a] == ':')) a++;
            if (a < n && ies[a] == '"') {
                char nm[20]; size_t o = 0;
                for (a++; a < n && ies[a] != '"' && o + 1 < sizeof nm; a++) if (ies[a] >= 32 && ies[a] < 127) nm[o++] = (char)ies[a];
                nm[o] = 0;
                if (o) snprintf(h->label, sizeof h->label, "Pwnagotchi %.12s", nm);
            }
            break;
        }
        return true;
    }
    return false;
}

// ---- Bluetooth LE ----
typedef struct { uint16_t uuid; uint8_t type, conf; const char *label; } uuid_t;
static const uuid_t UUIDS[] = {
    { 0xFD5A, DT_SMARTTAG, DS_HIGH, "Samsung SmartTag" },
    { 0xFEED, DT_TILE, DS_HIGH, "Tile" }, { 0xFEEC, DT_TILE, DS_HIGH, "Tile" }, { 0xFD84, DT_TILE, DS_HIGH, "Tile" },
    { 0xFCB2, DT_TRACKER, DS_MED, "Tracker (DULT)" },
    { 0xFE33, DT_TRACKER, DS_MED, "Chipolo" }, { 0xFE65, DT_TRACKER, DS_MED, "Chipolo" },
    { 0xFD5F, DT_GLASSES, DS_HIGH, "Ray-Ban Meta" }, { 0xFEB7, DT_GLASSES, DS_MED, "Meta" }, { 0xFEB8, DT_GLASSES, DS_MED, "Meta" },
    { 0xFE45, DT_GLASSES, DS_MED, "Snap Spectacles" },
    { 0x3081, DT_FLIPPER, DS_HIGH, "Flipper Zero" }, { 0x3082, DT_FLIPPER, DS_HIGH, "Flipper Zero" }, { 0x3083, DT_FLIPPER, DS_HIGH, "Flipper Zero" },
    { 0xFC81, DT_AXON, DS_MED, "Axon" }, { 0xFE6B, DT_AXON, DS_MED, "Axon" }, { 0xFE6C, DT_AXON, DS_MED, "Axon" },
    { 0x3100, DT_RAVEN, DS_MED, "Raven" }, { 0x3200, DT_RAVEN, DS_MED, "Raven" }, { 0x3300, DT_RAVEN, DS_MED, "Raven" },
    { 0x3400, DT_RAVEN, DS_MED, "Raven" }, { 0x3500, DT_RAVEN, DS_MED, "Raven" },
};
typedef struct { uint16_t id; uint8_t type, conf; const char *label; } company_t;
static const company_t COMPANIES[] = {
    { 0x09C8, DT_FLOCK, DS_MED, "Flock battery" },
    { 0x01AB, DT_GLASSES, DS_MED, "Meta" }, { 0x0D53, DT_GLASSES, DS_HIGH, "Luxottica" },
    { 0x03C2, DT_GLASSES, DS_MED, "Snap" }, { 0x060C, DT_GLASSES, DS_MED, "Vuzix" },
    { 0x034D, DT_AXON, DS_MED, "Axon" },
    { 0x08C3, DT_TRACKER, DS_MED, "Chipolo" },
};
// Flock's GATT service e8ccbb38-9532-46a8-9fe5-1814df172e6f, as it appears in an advert (LSB first).
// Meshtastic's BLE service 6ba1b218-15a8-461f-9fa8-5dcae273eafd, in advertising (little-endian) order.
static const uint8_t MESHTASTIC_UUID128[16] = { 0xfd, 0xea, 0x73, 0xe2, 0xca, 0x5d, 0xa8, 0x9f, 0x1f, 0x46, 0xa8, 0x15, 0x18, 0xb2, 0xa1, 0x6b };
static const uint8_t FLOCK_UUID128[16] = { 0x6f, 0x2e, 0x17, 0xdf, 0x14, 0x18, 0xe5, 0x9f, 0xa8, 0x46, 0x32, 0x95, 0x38, 0xbb, 0xcc, 0xe8 };

static bool uuid16(uint16_t u, const uint8_t *data, size_t dn, ds_hit_t *h) {
    char why[24];
    if (u == 0xFFFA) return data && dn >= 2 && ds_remote_id(data + 2, dn - 2, h);   // app code, counter, message
    if (u == 0xFEAA) {                                                           // Eddystone, unless it is Find Hub
        if (!data || dn < 1 || (data[0] != 0x40 && data[0] != 0x41)) return false;
        hit(h, DT_FINDHUB, DS_MED, "Google Find Hub", "UUID FEAA");
        return true;
    }
    for (size_t i = 0; i < sizeof UUIDS / sizeof UUIDS[0]; i++)
        if (UUIDS[i].uuid == u) {
            snprintf(why, sizeof why, "UUID %04X", u);
            hit(h, UUIDS[i].type, UUIDS[i].conf, UUIDS[i].label, why);
            return true;
        }
    return false;
}
static bool name_rules(const char *nm, ds_hit_t *h) {
    if (!nm || !*nm) return false;
    static const char *const SKIM[] = { "HC-03", "HC-05", "HC-06", "RN42", "BT04-A" };
    for (size_t i = 0; i < sizeof SKIM / sizeof SKIM[0]; i++)
        if (!strcasecmp(nm, SKIM[i])) { hit(h, DT_SKIMMER, DS_MED, "BT serial module", "NAME"); return true; }
    if (!strcasecmp(nm, "Flock_Setup") || !strcasecmp(nm, "FS Ext Battery") || iprefix(nm, "Flock") || icontains(nm, "Pigvision")) {
        hit(h, DT_FLOCK, DS_MED, "Flock Safety", "NAME"); return true;
    }
    if (iprefix(nm, "FS-")) {                                  // FS- and 4..12 hex digits
        size_t k = 0;
        while (isxdigit((unsigned char)nm[3 + k])) k++;
        if (k >= 4 && k <= 12 && !nm[3 + k]) { hit(h, DT_FLOCK, DS_MED, "Flock Safety", "NAME"); return true; }
    }
    if (iprefix(nm, "Axon") || icontains(nm, "BodyWorn")) { hit(h, DT_AXON, DS_MED, "Axon", "NAME"); return true; }
    if (icontains(nm, "Flipper")) { hit(h, DT_FLIPPER, DS_MED, "Flipper Zero", "NAME"); return true; }
    // LoRa mesh nodes advertise for their phone apps. MeshCore uses the generic Nordic UART
    // service, so only its name says what it is.
    if (iprefix(nm, "Meshtastic")) { hit(h, DT_MESH, DS_MED, "Meshtastic", "NAME"); return true; }
    if (iprefix(nm, "MeshCore")) { hit(h, DT_MESH, DS_MED, "MeshCore", "NAME"); return true; }
    return false;
}

bool ds_ble(const uint8_t *adv, size_t n, const char *name, ds_hit_t *h) {
    // "BWCDEVICE" anywhere in the advert: Axon body cameras.
    for (size_t i = 0; i + 9 <= n; i++) if (!memcmp(adv + i, "BWCDEVICE", 9)) { hit(h, DT_AXON, DS_HIGH, "Axon body cam", "BWCDEVICE"); return true; }
    for (size_t i = 0; i + 1 < n;) {
        uint8_t len = adv[i];
        if (!len || i + 1 + len > n) break;
        uint8_t t = adv[i + 1];
        const uint8_t *d = adv + i + 2;
        size_t dn = (size_t)len - 1;
        if (t == 0xFF && dn >= 2) {                           // manufacturer data
            uint16_t c = (uint16_t)(d[0] | d[1] << 8);
            if (c == 0x004C) {
                // Apple Find My, "separated from its owner" state (type 0x12, length 0x19): the
                // one that matters for tracking. Near-owner Find My and AirPods are ignored.
                if (dn >= 4 && d[2] == 0x12 && d[3] == 0x19) { hit(h, DT_AIRTAG, DS_HIGH, "Find My (away)", "APPLE 12 19"); return true; }
            } else {
                for (size_t k = 0; k < sizeof COMPANIES / sizeof COMPANIES[0]; k++)
                    if (COMPANIES[k].id == c) {
                        char why[24];
                        snprintf(why, sizeof why, "COMPANY %04X", c);
                        hit(h, COMPANIES[k].type, COMPANIES[k].conf, COMPANIES[k].label, why);
                        return true;
                    }
            }
        } else if (t == 0x16 && dn >= 2) {                    // 16-bit service data
            if (uuid16((uint16_t)(d[0] | d[1] << 8), d + 2, dn - 2, h)) return true;
        } else if ((t == 0x02 || t == 0x03) && dn >= 2) {     // 16-bit service UUID list
            for (size_t k = 0; k + 1 < dn; k += 2) {
                uint16_t u = (uint16_t)(d[k] | d[k + 1] << 8);
                if (u != 0xFEAA && u != 0xFFFA && uuid16(u, NULL, 0, h)) return true;
            }
        } else if ((t == 0x06 || t == 0x07) && dn >= 16) {    // 128-bit service UUIDs
            for (size_t k = 0; k + 16 <= dn; k += 16)
                if (!memcmp(d + k, FLOCK_UUID128, 16)) { hit(h, DT_FLOCK, DS_HIGH, "Flock Safety", "GATT UUID"); return true; }
                else if (!memcmp(d + k, MESHTASTIC_UUID128, 16)) { hit(h, DT_MESH, DS_HIGH, "Meshtastic", "SVC UUID"); return true; }
        }
        i += 1 + len;
    }
    return name_rules(name, h);
}

// ---- deauth flood ----
bool ds_deauth_feed(ds_deauth_t *d, const uint8_t tx[6], bool bcast, uint32_t now) {
    if ((int32_t)(now - d->quiet_until) < 0) return false;
    if (bcast) {
        if (now - d->bcast_t0 > 3000) { d->bcast_t0 = now; d->bcast_any = 0; }
        if (++d->bcast_any >= 24) { d->quiet_until = now + 60000; d->bcast_any = 0; return true; }
    }
    int slot = -1, old = 0;
    for (int i = 0; i < DS_DEAUTH_SLOTS; i++) {
        if (!memcmp(d->s[i].mac, tx, 6) && d->s[i].t0) { slot = i; break; }
        if (d->s[i].t0 < d->s[old].t0) old = i;
    }
    if (slot < 0 || now - d->s[slot].t0 > 3000) {
        if (slot < 0) slot = old;
        memcpy(d->s[slot].mac, tx, 6); d->s[slot].t0 = now ? now : 1; d->s[slot].n = 0; d->s[slot].bcast = 0;
    }
    d->s[slot].n++;
    if (bcast) d->s[slot].bcast++;
    if (d->s[slot].n >= 12 || d->s[slot].bcast >= 6) {
        d->quiet_until = now + 60000; d->s[slot].n = 0; d->s[slot].bcast = 0;
        return true;
    }
    return false;
}

// ---- following ----
static double dist_m(double la1, double lo1, double la2, double lo2) {
    const double k = M_PI / 180.0;
    double dl = (la2 - la1) * k, dn = (lo2 - lo1) * k;
    double a = sin(dl / 2) * sin(dl / 2) + cos(la1 * k) * cos(la2 * k) * sin(dn / 2) * sin(dn / 2);
    return 2 * 6371000.0 * atan2(sqrt(a), sqrt(1 - a));
}
bool ds_follow_feed(ds_follow_t *f, double lat, double lon, uint32_t now) {
    if (!f->started) {
        f->started = true; f->lat0 = f->plat = lat; f->lon0 = f->plon = lon; f->t0 = now; f->places = 1;
        return false;
    }
    if (dist_m(f->plat, f->plon, lat, lon) >= DS_FOLLOW_PLACE_M) { f->places++; f->plat = lat; f->plon = lon; }
    double s = dist_m(f->lat0, f->lon0, lat, lon);
    if (s > f->span_m) f->span_m = (float)s;
    bool was = f->following;
    f->following = f->places >= 3 && f->span_m >= DS_FOLLOW_SPAN_M && now - f->t0 >= DS_FOLLOW_MIN_S;
    return f->following && !was;
}

// ---- watch list ----
bool ds_watch_valid(const char *p) {
    int fixed = 0;
    for (; *p; p++) if (*p != '*' && *p != '?') fixed++;
    return fixed >= 2;
}
static int mac_prefix(const char *p, uint8_t out[6]) {      // "AA:BB:CC" -> 3 bytes, 0 if not a MAC prefix
    int n = 0;
    while (n < 6) {
        if (!isxdigit((unsigned char)p[0]) || !isxdigit((unsigned char)p[1])) return 0;
        unsigned v; sscanf(p, "%2x", &v); out[n++] = (uint8_t)v;
        p += 2;
        if (!*p) return n;
        if (*p != ':' && *p != '-') return 0;
        p++;
    }
    return *p ? 0 : n;
}
static bool glob(const char *p, const char *s) {
    if (!*p) return !*s;
    if (*p == '*') return glob(p + 1, s) || (*s && glob(p, s + 1));
    if (!*s) return false;
    if (*p == '?' || tolower((unsigned char)*p) == tolower((unsigned char)*s)) return glob(p + 1, s + 1);
    return false;
}
bool ds_watch_match(const char *pat, const uint8_t mac[6], const char *name) {
    uint8_t pre[6];
    int n = mac_prefix(pat, pre);
    if (n >= 2) return mac && !memcmp(pre, mac, (size_t)n);
    if (!name || !*name) return false;
    if (!strchr(pat, '*') && !strchr(pat, '?')) return iprefix(name, pat);   // plain text: a prefix
    return glob(pat, name);
}
