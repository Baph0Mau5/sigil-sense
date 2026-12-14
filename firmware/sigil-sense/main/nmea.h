// Streaming NMEA 0183 parser for an onboard GPS module (shared by firmware + host test).
#ifndef SIGIL_NMEA_H
#define SIGIL_NMEA_H
#include <stdbool.h>
#include <stdint.h>
#include "sigil_proto.h"

typedef struct {
    sigil_gps_t fix;
    unsigned sentences;
    unsigned lines;            // every well-formed, checksummed sentence: proof the GPS is talking
    uint8_t view[6];           // satellites in view per system (GP, GL, GA, GB/BD, GQ, other), from GSV
    char buf[128];
    unsigned len;
} nmea_t;

void nmea_init(nmea_t *n);
// Feed bytes; returns true each time a complete, valid RMC updated the position.
// Processes at most one newline per call-chunk boundary; call repeatedly as bytes arrive.
bool nmea_feed(nmea_t *n, const char *data, unsigned datalen, bool (*on_fix)(const sigil_gps_t *, void *), void *ctx);
// Parse one already-split line; returns true if it produced a valid RMC position.
bool nmea_line(nmea_t *n, const char *line);
// Satellites in view across every system the receiver reports (0 until GSV arrives).
int nmea_in_view(const nmea_t *n);
// Seconds since 1970 (UTC) for the fix's date and time; -1 if it has no plausible date.
int64_t nmea_epoch(const sigil_gps_t *g);

#endif
