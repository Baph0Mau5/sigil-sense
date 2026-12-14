#include "logdedup.h"
#include <math.h>
#include <string.h>

#define ST_BLE   1u
#define ST_ROWS(s) (((s) >> 1) & 3u)

void logdedup_init(logdedup_t *d, logdedup_ent_t *buf, uint32_t cap) {
    memset(d, 0, sizeof *d);
    d->t = buf;
    d->cap = cap;
    memset(buf, 0, (size_t)cap * sizeof *buf);   // gen 0 marks never used
    d->gen = 1;
}

void logdedup_reset(logdedup_t *d) {
    d->used = 0;
    if (++d->gen == 0) {                         // wrapped: old entries could look current again
        memset(d->t, 0, (size_t)d->cap * sizeof *d->t);
        d->gen = 1;
    }
}

void logdedup_add_own(logdedup_t *d, const uint8_t mac[6]) {
    for (int i = 0; i < d->own_n; i++) if (!memcmp(d->own[i], mac, 6)) return;
    if (d->own_n < LOGDEDUP_OWN_MAX) memcpy(d->own[d->own_n++], mac, 6);
}

// Rough ground distance in metres; plenty for "has it moved 20 m".
static double dist_m(int32_t lat1, int32_t lon1, int32_t lat2, int32_t lon2) {
    const double k = 0.111195;                   // metres per 1e-6 degree of latitude
    double dy = (double)(lat2 - lat1) * k;
    double dx = (double)(lon2 - lon1) * k * cos((lat1 / 1e6) * (M_PI / 180.0));
    return sqrt(dx * dx + dy * dy);
}

bool logdedup_admit(logdedup_t *d, bool ble, const uint8_t mac[6], double lat, double lon) {
    for (int i = 0; i < d->own_n; i++) if (!memcmp(d->own[i], mac, 6)) return false;
    if (!d->t || !d->cap) return true;           // no table: log everything rather than nothing
    int32_t la = (int32_t)lrint(lat * 1e6), lo = (int32_t)lrint(lon * 1e6);
    uint32_t h = ble ? 0x9e3779b9u : 0x85ebca6bu;
    for (int i = 0; i < 6; i++) { h ^= mac[i]; h *= 16777619u; }
    h ^= h >> 15;
    uint32_t mask = d->cap - 1;
    for (uint32_t n = 0, i = h & mask; n < d->cap; n++, i = (i + 1) & mask) {
        logdedup_ent_t *e = &d->t[i];
        if (e->gen != d->gen) {                  // empty: a new device this drive
            if (d->used >= d->cap - d->cap / 4) {    // 75% full: start over so lookups stay fast
                d->resets_full++;
                logdedup_reset(d);
                return logdedup_admit(d, ble, mac, lat, lon);
            }
            memcpy(e->mac, mac, 6);
            e->gen = d->gen;
            e->state = (uint8_t)((ble ? ST_BLE : 0) | (1u << 1));
            e->lat_e6 = la; e->lon_e6 = lo;
            d->used++;
            return true;
        }
        if ((e->state & ST_BLE) != (ble ? ST_BLE : 0u) || memcmp(e->mac, mac, 6)) continue;
        if (ble || ST_ROWS(e->state) >= 2) return false;
        if (dist_m(e->lat_e6, e->lon_e6, la, lo) < LOGDEDUP_MOVE_M) return false;
        e->state = (uint8_t)((e->state & ST_BLE) | (2u << 1));
        return true;
    }
    return true;                                 // unreachable while the 75% rule holds
}

static int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool logdedup_parse_mac(const char *s, uint8_t out[6]) {
    if (!s) return false;
    for (int i = 0; i < 6; i++) {
        int a = hexv(s[0]), b = a < 0 ? -1 : hexv(s[1]);
        if (b < 0) return false;
        out[i] = (uint8_t)(a << 4 | b);
        s += 2;
        if (i < 5) { if (*s != ':') return false; s++; }
    }
    return *s == 0;
}
