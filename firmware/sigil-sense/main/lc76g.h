// Reading NMEA text from a Quectel LC76G over I2C. No ESP-IDF in here: the bus, the lock and the
// pauses come in through lc76g_io_t, so the host test runs it against a made-up receiver.
// gps_i2c.c supplies the real bus.
#ifndef SIGIL_LC76G_H
#define SIGIL_LC76G_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The receiver answers at three addresses: requests are written to the first, replies are read
// from the second, and the third takes text sent to it (used here only to wake it).
#define LC76G_ADDR_REQ   0x50
#define LC76G_ADDR_REPLY 0x54
#define LC76G_ADDR_IN    0x58

#define LC76G_READ_MAX   128      // bytes per read: about 12 ms of a 100 kHz bus
#define LC76G_POLL_MS    200      // between questions once everything has been read
#define LC76G_MORE_MS    20       // between reads while text is still waiting
#define LC76G_RECHECK_MS 5000     // between looks for a receiver that is not there
#define LC76G_STALE      1536     // more than this waiting is about 2 s of text: too old to log
#define LC76G_GARBLED    (35 * 1024)   // no receiver holds this much: a damaged answer
#define LC76G_EMPTY_MAX  8        // this many empty answers in a row: it has gone idle, wake it
#define LC76G_FAIL_MAX   25       // this many failures in a row (about 5 s): it is gone

typedef struct {
    bool (*probe)(uint8_t addr);                              // address only, no data
    bool (*write)(uint8_t addr, const uint8_t *data, size_t len);
    bool (*read)(uint8_t addr, uint8_t *data, size_t len);
    bool (*lock)(void);                                       // false: someone else has the bus
    void (*unlock)(void);
    void (*pause)(void);                                      // the receiver needs ~5 ms between steps
} lc76g_io_t;

typedef struct {
    const lc76g_io_t *io;
    bool present;                 // a receiver has answered and has not gone quiet since
    uint32_t due;                 // when to use the bus next (ms, may wrap)
    uint8_t empties, fails;       // in a row
} lc76g_t;

#define LC76G_SKIPPED (-1)        // old text was read and thrown away: drop any half sentence

void lc76g_init(lc76g_t *g, const lc76g_io_t *io, uint32_t now);
// One step; call it often, it decides itself when the bus is used. Returns how many bytes of NMEA
// text are in buf, 0 if there is nothing yet, or LC76G_SKIPPED.
int lc76g_poll(lc76g_t *g, uint32_t now, uint8_t *buf, size_t cap);

#endif
