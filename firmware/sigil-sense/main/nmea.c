#include "nmea.h"
#include <string.h>
#include <stdlib.h>
#include <math.h>

void nmea_init(nmea_t *n) {
    memset(n, 0, sizeof *n);
}

static bool checksum_ok(const char *line) {
    const char *star = strrchr(line, '*');
    if (!star) return true;                 // some receivers omit it
    unsigned sum = 0;
    for (const char *p = line + 1; p < star; p++) sum ^= (unsigned char)*p;
    return (unsigned)strtol(star + 1, NULL, 16) == (sum & 0xff);
}

// ddmm.mmmm + hemisphere -> signed decimal degrees; returns false if empty/invalid.
static bool coord(const char *v, char hemi, double *out) {
    if (!v || !*v) return false;
    char *end;
    double raw = strtod(v, &end);
    if (end == v) return false;
    double deg = floor(raw / 100.0);
    double val = deg + (raw - deg * 100.0) / 60.0;
    *out = (hemi == 'S' || hemi == 'W') ? -val : val;
    return true;
}

// Split a comma line into fields (destructive); returns field count.
static int split(char *line, char **f, int maxf) {
    int n = 0;
    f[n++] = line;
    for (char *p = line; *p && n < maxf; p++)
        if (*p == ',') { *p = '\0'; f[n++] = p + 1; }
    return n;
}

bool nmea_line(nmea_t *n, const char *line) {
    if (line[0] != '$' || !checksum_ok(line)) return false;
    char work[128];
    strncpy(work, line, sizeof work - 1);
    work[sizeof work - 1] = '\0';
    char *star = strrchr(work, '*');
    if (star) *star = '\0';
    char *f[24];
    int nf = split(work, f, 24);
    if (nf < 1 || strlen(f[0]) < 6) return false;
    if (strchr(line, '*')) n->lines++;      // checksummed and correct: the receiver is talking
    const char *type = f[0] + 3;            // strip $GP / $GN / $GL / $GA talker

    if (!strcmp(type, "GSV") && nf >= 4) {  // satellites in view, per system
        const char *t = f[0] + 1;
        int k = !strncmp(t, "GP", 2) ? 0 : !strncmp(t, "GL", 2) ? 1 : !strncmp(t, "GA", 2) ? 2 :
                (!strncmp(t, "GB", 2) || !strncmp(t, "BD", 2)) ? 3 : !strncmp(t, "GQ", 2) ? 4 : 5;
        int v = atoi(f[3]);
        n->view[k] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
        return false;
    }

    if (!strcmp(type, "GGA") && nf >= 10) {
        n->sentences++;
        n->fix.sats = atoi(f[7]);
        if (*f[8]) n->fix.hdop = strtod(f[8], NULL);
        if (*f[9]) n->fix.alt = strtod(f[9], NULL);
        return false;
    }
    if (!strcmp(type, "RMC") && nf >= 10) {
        n->sentences++;
        double lat, lon;
        if (strlen(f[1]) >= 6 && strlen(f[9]) >= 6) {       // hhmmss(.sss) and ddmmyy
            const char *t = f[1], *d = f[9];
            n->fix.hour = (t[0] - '0') * 10 + (t[1] - '0');
            n->fix.min  = (t[2] - '0') * 10 + (t[3] - '0');
            n->fix.sec  = (t[4] - '0') * 10 + (t[5] - '0');
            n->fix.day  = (d[0] - '0') * 10 + (d[1] - '0');
            n->fix.mon  = (d[2] - '0') * 10 + (d[3] - '0');
            int yy = (d[4] - '0') * 10 + (d[5] - '0');
            n->fix.year = yy >= 80 ? 1900 + yy : 2000 + yy;   // a receiver with no time yet says 1980 (060180)
        }
        bool ok = f[2][0] == 'A' && coord(f[3], f[4][0], &lat) && coord(f[5], f[6][0], &lon);
        n->fix.valid = ok;
        if (!ok) { if (n->fix.fix < 2) n->fix.fix = 0; return false; }
        n->fix.lat = lat;
        n->fix.lon = lon;
        if (n->fix.fix < 2) n->fix.fix = 2;
        if (n->fix.sats >= 4) n->fix.fix = 3;
        if (*f[7]) n->fix.speed_mps = strtod(f[7], NULL) * 0.514444;  // knots -> m/s
        return true;
    }
    if (!strcmp(type, "GSA")) { n->sentences++; if (f[2][0] == '3') n->fix.fix = 3; else if (f[2][0] == '2') n->fix.fix = 2; }
    return false;
}

bool nmea_feed(nmea_t *n, const char *data, unsigned datalen,
               bool (*on_fix)(const sigil_gps_t *, void *), void *ctx) {
    bool any = false;
    for (unsigned i = 0; i < datalen; i++) {
        char c = data[i];
        if (c == '\n' || c == '\r') {
            if (n->len) {
                n->buf[n->len] = '\0';
                if (nmea_line(n, n->buf)) {
                    any = true;
                    if (on_fix) on_fix(&n->fix, ctx);
                }
                n->len = 0;
            }
        } else if (n->len < sizeof n->buf - 1) {
            n->buf[n->len++] = c;
        } else {
            n->len = 0;             // overrun (wrong baud / binary noise): resync
        }
    }
    return any;
}

int nmea_in_view(const nmea_t *n) {
    int t = 0;
    for (int i = 0; i < 6; i++) t += n->view[i];
    return t;
}

// Days from 1970-01-01 to a civil date (Howard Hinnant's algorithm; no timegm on newlib).
int64_t nmea_epoch(const sigil_gps_t *g) {
    if (!g || g->year < 2020 || g->year > 2099 || g->mon < 1 || g->mon > 12 || g->day < 1 || g->day > 31 ||
        g->hour < 0 || g->hour > 23 || g->min < 0 || g->min > 59 || g->sec < 0 || g->sec > 60) return -1;
    int y = g->year - (g->mon <= 2);
    int era = y / 400, yoe = y - era * 400;
    int doy = (153 * (g->mon + (g->mon > 2 ? -3 : 9)) + 2) / 5 + g->day - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + doe - 719468;
    return days * 86400 + g->hour * 3600 + g->min * 60 + g->sec;
}
