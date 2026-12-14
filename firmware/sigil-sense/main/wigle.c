#include "wigle.h"
#include <stdio.h>
#include <string.h>

int wigle_freq(int ch) {
    if (ch >= 1 && ch <= 13) return 2407 + 5 * ch;
    if (ch == 14) return 2484;
    if (ch >= 32 && ch <= 177) return 5000 + 5 * ch;
    return 0;
}

int wigle_header(char *out, size_t cap, const char *model, const char *fw) {
    int n = snprintf(out, cap,
        "WigleWifi-1.6,appRelease=%s,model=%s,release=%s,device=sigil-sense,display=,board=%s,brand=Sigil,star=Sol,body=3,subBody=0\n"
        "MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,CurrentLongitude,AltitudeMeters,AccuracyMeters,RCOIs,MfgrId,Type\n",
        fw, model, fw, model);
    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}

// The CSV has no quoting convention that every consumer agrees on, so commas, quotes and
// control characters in names become '_' (the same choice stock Marauder makes).
static void clean(char *dst, size_t cap, const char *src) {
    size_t o = 0;
    for (; src && *src && o + 1 < cap; src++) {
        unsigned char c = (unsigned char)*src;
        dst[o++] = (c < 0x20 || c == 0x7f || c == ',' || c == '"') ? '_' : (char)c;
    }
    dst[o] = 0;
}

static const char *auth(const char *enc) {
    if (!enc || !*enc || !strcmp(enc, "OPEN")) return "[ESS]";
    if (!strcmp(enc, "WEP"))       return "[WEP][ESS]";
    if (!strcmp(enc, "WPA"))       return "[WPA-PSK][ESS]";
    if (!strcmp(enc, "WPA2"))      return "[WPA2-PSK][ESS]";
    if (!strcmp(enc, "WPA3"))      return "[WPA3-SAE][ESS]";
    if (!strcmp(enc, "WPA2/WPA3")) return "[WPA2-PSK][WPA3-SAE][ESS]";
    return "[ESS]";
}

int wigle_row(char *out, size_t cap, bool ble, const char *mac, const char *name,
              const char *enc, int ch, int rssi, const sigil_gps_t *g) {
    if (!g || !g->valid || g->year < 2020) return -1;
    char nm[80];
    clean(nm, sizeof nm, name);
    double acc = g->hdop > 0 ? g->hdop * 5.0 : 0.0;      // rough: HDOP x 5 m
    char when[80];
    snprintf(when, sizeof when, "%04d-%02d-%02d %02d:%02d:%02d", g->year, g->mon, g->day, g->hour, g->min, g->sec);
    int n;
    if (ble)
        n = snprintf(out, cap, "%s,%s,[BLE],%s,0,,%d,%.6f,%.6f,%.1f,%.1f,,,BLE\n",
                     mac, nm, when, rssi, g->lat, g->lon, g->alt, acc);
    else
        n = snprintf(out, cap, "%s,%s,%s,%s,%d,%d,%d,%.6f,%.6f,%.1f,%.1f,,,WIFI\n",
                     mac, nm, auth(enc), when, ch, wigle_freq(ch), rssi, g->lat, g->lon, g->alt, acc);
    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}
