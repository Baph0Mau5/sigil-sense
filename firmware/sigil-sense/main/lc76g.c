#include "lc76g.h"

// The order of requests is the one in Waveshare's LC76G I2C example. Every request is 8 bytes, a
// register and a length, both little-endian. To read text: ask how much is waiting, read that
// number, ask for that many bytes, read them.
#define REG_WAITING 0xAA510008u   // bytes of text waiting
#define REG_TEXT    0xAA512000u   // the text itself
#define REG_ROOM    0xAA510004u   // room for text sent to the receiver
#define REG_SEND    0xAA531000u   // text is about to be sent to it

typedef enum { ST_OK, ST_FAIL, ST_BUSY } step_t;      // BUSY: the lock was taken, nothing went wrong

static bool request(const lc76g_t *g, uint32_t reg, uint32_t len) {
    uint8_t b[8];
    for (int i = 0; i < 4; i++) { b[i] = (uint8_t)(reg >> (8 * i)); b[4 + i] = (uint8_t)(len >> (8 * i)); }
    return g->io->write(LC76G_ADDR_REQ, b, sizeof b);
}

// Reads one 32-bit number. The wake-up byte, the request and the answer are one locked unit: if
// the bus carries anything for another chip in between, the receiver refuses to answer.
static step_t ask(const lc76g_t *g, uint32_t reg, uint32_t *out) {
    const lc76g_io_t *io = g->io;
    const uint8_t zero = 0;
    uint8_t b[4];
    io->pause();
    if (!io->lock()) return ST_BUSY;
    bool ok = io->write(LC76G_ADDR_REQ, &zero, 1);
    if (!ok) {                                        // asleep: touching the other two addresses wakes it
        io->probe(LC76G_ADDR_REPLY);
        io->probe(LC76G_ADDR_IN);
    }
    if (ok) { io->pause(); ok = request(g, reg, sizeof b); }
    if (ok) { io->pause(); ok = io->read(LC76G_ADDR_REPLY, b, sizeof b); }
    io->unlock();
    if (!ok) return ST_FAIL;
    *out = b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
    return ST_OK;
}

// Reads n bytes of text. Here the bus may be lent out between the request and the answer, so a
// touch never waits for both.
static step_t fetch(const lc76g_t *g, uint8_t *buf, size_t n) {
    const lc76g_io_t *io = g->io;
    io->pause();
    if (!io->lock()) return ST_BUSY;
    bool ok = request(g, REG_TEXT, (uint32_t)n);
    io->unlock();
    if (!ok) return ST_FAIL;
    io->pause();
    if (!io->lock()) return ST_BUSY;
    ok = io->read(LC76G_ADDR_REPLY, buf, n);
    io->unlock();
    return ok ? ST_OK : ST_FAIL;
}

// A receiver nobody has read for a while stops offering text until it is sent a byte.
static void wake(const lc76g_t *g) {
    const lc76g_io_t *io = g->io;
    const uint8_t zero = 0;
    uint32_t room;
    if (ask(g, REG_ROOM, &room) != ST_OK || room == 0) return;
    io->pause();
    if (!io->lock()) return;
    if (request(g, REG_SEND, 1)) { io->pause(); io->write(LC76G_ADDR_IN, &zero, 1); }
    io->unlock();
}

// Any of its addresses will do; all three are tried because a sleeping receiver may ignore the first.
static step_t look(const lc76g_t *g) {
    const lc76g_io_t *io = g->io;
    if (!io->lock()) return ST_BUSY;
    bool a = io->probe(LC76G_ADDR_REQ), b = io->probe(LC76G_ADDR_REPLY), c = io->probe(LC76G_ADDR_IN);
    io->unlock();
    return a || b || c ? ST_OK : ST_FAIL;
}

void lc76g_init(lc76g_t *g, const lc76g_io_t *io, uint32_t now) {
    *g = (lc76g_t){ .io = io, .due = now };
}

int lc76g_poll(lc76g_t *g, uint32_t now, uint8_t *buf, size_t cap) {
    if ((int32_t)(now - g->due) < 0 || cap == 0) return 0;
    g->due = now + LC76G_POLL_MS;
    if (!g->present) {
        step_t s = look(g);
        if (s == ST_FAIL) g->due = now + LC76G_RECHECK_MS;
        if (s != ST_OK) return 0;
        g->present = true;
        g->empties = g->fails = 0;
    }
    uint32_t waiting = 0;
    size_t n = 0;
    step_t s = ask(g, REG_WAITING, &waiting);
    if (s == ST_OK && waiting >= LC76G_GARBLED) s = ST_FAIL;
    if (s == ST_OK && waiting) {
        n = waiting < cap ? waiting : cap;
        if (n > LC76G_READ_MAX) n = LC76G_READ_MAX;
        s = fetch(g, buf, n);
    }
    if (s == ST_BUSY) { g->due = now + LC76G_MORE_MS; return 0; }   // the text waits for the next turn
    if (s == ST_FAIL) {
        if (++g->fails >= LC76G_FAIL_MAX) { g->present = false; g->due = now + LC76G_RECHECK_MS; }
        return 0;
    }
    g->fails = 0;
    if (!waiting) {
        if (++g->empties >= LC76G_EMPTY_MAX) { g->empties = 0; wake(g); }
        return 0;
    }
    g->empties = 0;
    if (waiting > n) g->due = now + LC76G_MORE_MS;
    return waiting > LC76G_STALE ? LC76G_SKIPPED : (int)n;
}
