#include "sigil_proto.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

int sigil_json_quote(char *out, size_t cap, const char *src) {
    if (cap < 3) return -1;
    size_t o = 0;
    out[o++] = '"';
    for (const unsigned char *p = (const unsigned char *)(src ? src : ""); *p; p++) {
        char esc[7];
        const char *s = esc;
        size_t n;
        switch (*p) {
            case '"':  s = "\\\""; n = 2; break;
            case '\\': s = "\\\\"; n = 2; break;
            case '\n': s = "\\n";  n = 2; break;
            case '\r': s = "\\r";  n = 2; break;
            case '\t': s = "\\t";  n = 2; break;
            default:
                if (*p < 0x20) { snprintf(esc, sizeof esc, "\\u%04x", *p); n = 6; }
                else { esc[0] = (char)*p; n = 1; }
        }
        if (o + n + 2 > cap) return -1;   // leave room for closing quote + NUL
        memcpy(out + o, s, n);
        o += n;
    }
    out[o++] = '"';
    out[o] = '\0';
    return (int)o;
}

// Append `,"lat":..,"lon":..` etc. for a fix; returns new offset or -1 on overflow.
static int append_gps(char *out, size_t cap, size_t o, const sigil_gps_t *g) {
    if (o >= cap) return -1;                     // the line is already too long: cap - o would wrap
    if (!g || !g->valid) return (int)o;
    int n = snprintf(out + o, cap - o, ",\"lat\":%.6f,\"lon\":%.6f,\"alt\":%.1f,\"gps\":%d",
                     g->lat, g->lon, g->alt, g->fix);
    if (n < 0 || (size_t)n >= cap - o) return -1;
    return (int)o + n;
}

static int finish(char *out, size_t cap, int o) {
    if (o < 0 || (size_t)o + 2 > cap) return -1;
    out[o++] = '\n';
    out[o] = '\0';
    return o;
}

int sigil_fmt_hello(char *out, size_t cap, const char *fw, const char *chip, int band, bool gps) {
    const char *b = band == SIGIL_BAND_5G ? "5g" : band == SIGIL_BAND_DUAL ? "dual" : "2g4";
    int o = snprintf(out, cap, SIGIL_PREFIX "{\"t\":\"hello\",\"fw\":\"%s\",\"chip\":\"%s\",\"band\":\"%s\",\"gps\":%s}",
                     fw, chip, b, gps ? "true" : "false");
    if (o < 0 || (size_t)o >= cap) return -1;
    return finish(out, cap, o);
}

int sigil_fmt_wifi(char *out, size_t cap, const char *mac, const char *ssid, int channel,
                  int rssi, const char *enc, const sigil_gps_t *g) {
    char qssid[200];
    if (sigil_json_quote(qssid, sizeof qssid, ssid) < 0) return -1;
    int o = snprintf(out, cap, SIGIL_PREFIX "{\"t\":\"wifi\",\"mac\":\"%s\",\"ssid\":%s,\"ch\":%d,\"rssi\":%d,\"enc\":\"%s\"",
                     mac, qssid, channel, rssi, enc ? enc : "");
    o = append_gps(out, cap, (o < 0 ? cap : (size_t)o), g);
    if (o < 0 || (size_t)o + 2 > cap) return -1;
    out[o++] = '}';
    return finish(out, cap, o);
}

int sigil_fmt_ble(char *out, size_t cap, const char *mac, const char *name, int rssi,
                 const char *addr_type, const sigil_gps_t *g) {
    char qname[200];
    if (sigil_json_quote(qname, sizeof qname, name) < 0) return -1;
    int o = snprintf(out, cap, SIGIL_PREFIX "{\"t\":\"ble\",\"mac\":\"%s\",\"name\":%s,\"rssi\":%d,\"atype\":\"%s\"",
                     mac, qname, rssi, addr_type ? addr_type : "");
    o = append_gps(out, cap, (o < 0 ? cap : (size_t)o), g);
    if (o < 0 || (size_t)o + 2 > cap) return -1;
    out[o++] = '}';
    return finish(out, cap, o);
}

int sigil_fmt_gps(char *out, size_t cap, const sigil_gps_t *g) {
    int o = snprintf(out, cap, SIGIL_PREFIX "{\"t\":\"gps\",\"fix\":%d,\"sats\":%d,\"lat\":%.6f,\"lon\":%.6f,\"alt\":%.1f,\"spd\":%.2f}",
                     g->fix, g->sats, g->lat, g->lon, g->alt, g->speed_mps);
    if (o < 0 || (size_t)o >= cap) return -1;
    return finish(out, cap, o);
}

int sigil_fmt_nmea(char *out, size_t cap, const char *sentence) {
    char q[180];
    if (sigil_json_quote(q, sizeof q, sentence) < 0) return -1;
    int o = snprintf(out, cap, SIGIL_PREFIX "{\"t\":\"nmea\",\"s\":%s}", q);
    if (o < 0 || (size_t)o >= cap) return -1;
    return finish(out, cap, o);
}

int sigil_fmt_stat(char *out, size_t cap, unsigned wifi_count, unsigned ble_count,
                  unsigned uptime_s, int channel, bool run) {
    int o = snprintf(out, cap, SIGIL_PREFIX "{\"t\":\"stat\",\"wifi\":%u,\"ble\":%u,\"up\":%u,\"ch\":%d,\"run\":%s}",
                     wifi_count, ble_count, uptime_s, channel, run ? "true" : "false");
    if (o < 0 || (size_t)o >= cap) return -1;
    return finish(out, cap, o);
}

// ---- tiny JSON-ish field readers (no allocations; tolerant of our own output) ----
static bool find_key(const char *line, const char *key, const char **val) {
    char pat[32];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(line, pat);
    if (!p) return false;
    p = strchr(p + strlen(pat), ':');
    if (!p) return false;
    p++;
    while (*p == ' ') p++;
    *val = p;
    return true;
}

static bool key_true(const char *line, const char *key) {
    const char *v;
    return find_key(line, key, &v) && strncmp(v, "true", 4) == 0;
}

static int key_int(const char *line, const char *key, int dflt) {
    const char *v;
    if (!find_key(line, key, &v)) return dflt;
    return atoi(v);
}

bool sigil_parse_cmd(const char *line, sigil_cmd_t *out) {
    memset(out, 0, sizeof *out);
    // Accept both bare words and {"cmd":"..."} objects.
    const char *v;
    char cmd[16] = {0};
    if (find_key(line, "cmd", &v) && *v == '"') {
        size_t i = 0;
        for (v++; *v && *v != '"' && i < sizeof cmd - 1; v++) cmd[i++] = *v;
    } else {
        sscanf(line, " %15[a-z]", cmd);
    }
    if (!strcmp(cmd, "scan")) {
        out->kind = SIGIL_CMD_SCAN;
        // default both on unless explicitly disabled
        out->wifi = !strstr(line, "\"wifi\":false");
        out->ble = !strstr(line, "\"ble\":false");
        return true;
    }
    if (!strcmp(cmd, "stop")) { out->kind = SIGIL_CMD_STOP; return true; }
    if (!strcmp(cmd, "id"))   { out->kind = SIGIL_CMD_ID; return true; }
    if (!strcmp(cmd, "band")) {
        out->kind = SIGIL_CMD_BAND;
        if (find_key(line, "v", &v)) {
            if (strncmp(v, "\"5g\"", 4) == 0) out->band = SIGIL_BAND_5G;
            else if (strncmp(v, "\"dual\"", 6) == 0) out->band = SIGIL_BAND_DUAL;
            else out->band = SIGIL_BAND_2G4;
        }
        return true;
    }
    if (!strcmp(cmd, "hop"))     { out->kind = SIGIL_CMD_HOP; out->hop_ms = key_int(line, "ms", 250); return true; }
    if (!strcmp(cmd, "gpsbaud")) { out->kind = SIGIL_CMD_GPSBAUD; out->gps_baud = key_int(line, "v", 9600); return true; }
    if (!strcmp(cmd, "nmea"))    { out->kind = SIGIL_CMD_NMEA_PASS; out->on = key_true(line, "on"); return true; }
    return false;
}

const uint8_t SIGIL_SVC_UUID_LE[16] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x45, 0x53,
                                        0x4e, 0x45, 0x53, 0x4c, 0x49, 0x47, 0x49, 0x53 };

bool sigil_adv_is_board(const uint8_t *adv, int len) {
    for (int i = 0; adv && i + 1 < len;) {           // AD structures: length, type, data
        int l = adv[i];
        if (l == 0 || i + 1 + l > len) break;
        int type = adv[i + 1];
        if (type == 0x06 || type == 0x07)            // incomplete / complete list of 128-bit UUIDs
            for (int k = i + 2; k + 16 <= i + 1 + l; k += 16)
                if (!memcmp(adv + k, SIGIL_SVC_UUID_LE, 16)) return true;
        i += 1 + l;
    }
    return false;
}

bool sigil_mac_near(const uint8_t base[6], const uint8_t mac[6]) {
    uint64_t a = 0, b = 0;
    for (int i = 0; i < 6; i++) { a = a << 8 | base[i]; b = b << 8 | mac[i]; }
    return b >= a && b - a <= 3;
}
