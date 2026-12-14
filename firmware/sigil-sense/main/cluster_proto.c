// sigil-sense node-cluster wire codec. Pure byte work, no ESP-IDF: see cluster_proto.h.
// Every decoder is written to be safe on a truncated or hostile frame — it checks the
// remaining length before each read and never advances past `len`.
#include "cluster_proto.h"
#include <string.h>

// ---- little-endian helpers ----
static void put_u16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint16_t get_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t get_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static int32_t get_i32(const uint8_t *p) { return (int32_t)get_u32(p); }

// Wi-Fi security code table (index = wire code). Keep in step with secparse.c's strings.
static const char *const ENC_NAMES[] = { "UNKNOWN", "OPEN", "WEP", "WPA", "WPA2", "WPA3", "WPA2/WPA3", "OWE" };
#define ENC_COUNT ((int)(sizeof ENC_NAMES / sizeof ENC_NAMES[0]))

const char *cl_enc_name(uint8_t code) { return code < ENC_COUNT ? ENC_NAMES[code] : ENC_NAMES[0]; }
uint8_t cl_enc_code(const char *name) {
    if (name) for (int i = 1; i < ENC_COUNT; i++) if (strcmp(name, ENC_NAMES[i]) == 0) return (uint8_t)i;
    return 0;
}

static int hdr(uint8_t *out, size_t cap, uint8_t type) {
    if (cap < CL_HDR) return -1;
    out[0] = CL_MAGIC0; out[1] = CL_MAGIC1; out[2] = CL_VERSION; out[3] = type;
    return CL_HDR;
}

int cl_frame_type(const uint8_t *buf, size_t len) {
    if (len < CL_HDR) return -1;
    if (buf[0] != CL_MAGIC0 || buf[1] != CL_MAGIC1 || buf[2] != CL_VERSION) return -1;
    return buf[3];
}

// A frame of the given type whose body length (bytes after the header) must equal `body`.
// Returns a pointer to the body, or NULL if the header or length is wrong.
static const uint8_t *body_of(const uint8_t *buf, size_t len, uint8_t type, size_t body) {
    if (cl_frame_type(buf, len) != type) return NULL;
    if (len - CL_HDR != body) return NULL;
    return buf + CL_HDR;
}

// ---- SEEK ----
int cl_enc_seek(uint8_t *out, size_t cap, uint8_t caps, uint16_t fw) {
    if (cap < CL_HDR + 3) return -1;
    hdr(out, cap, CL_MSG_SEEK);
    out[CL_HDR] = caps;
    put_u16(out + CL_HDR + 1, fw);
    return CL_HDR + 3;
}
bool cl_dec_seek(const uint8_t *buf, size_t len, uint8_t *caps, uint16_t *fw) {
    const uint8_t *b = body_of(buf, len, CL_MSG_SEEK, 3);
    if (!b) return false;
    if (caps) *caps = b[0];
    if (fw) *fw = get_u16(b + 1);
    return true;
}

// ---- BEACON ----
int cl_enc_beacon(uint8_t *out, size_t cap, uint32_t cluster_id, uint8_t home_ch, uint8_t node_count) {
    if (cap < CL_HDR + 6) return -1;
    hdr(out, cap, CL_MSG_BEACON);
    put_u32(out + CL_HDR, cluster_id);
    out[CL_HDR + 4] = home_ch;
    out[CL_HDR + 5] = node_count;
    return CL_HDR + 6;
}
bool cl_dec_beacon(const uint8_t *buf, size_t len, uint32_t *cluster_id, uint8_t *home_ch, uint8_t *node_count) {
    const uint8_t *b = body_of(buf, len, CL_MSG_BEACON, 6);
    if (!b) return false;
    if (cluster_id) *cluster_id = get_u32(b);
    if (home_ch) *home_ch = b[4];
    if (node_count) *node_count = b[5];
    return true;
}

// ---- ASSIGN ----
int cl_enc_assign(uint8_t *out, size_t cap, const cluster_assign_t *a) {
    if (a->nch > CL_MAX_CHANS) return -1;
    size_t need = CL_HDR + 5 + a->nch;     // band, dwell(2), home_ch, nch, chans[]
    if (cap < need) return -1;
    hdr(out, cap, CL_MSG_ASSIGN);
    uint8_t *p = out + CL_HDR;
    p[0] = a->band;
    put_u16(p + 1, a->dwell_ms);
    p[3] = a->home_ch;
    p[4] = a->nch;
    memcpy(p + 5, a->chans, a->nch);
    return (int)need;
}
bool cl_dec_assign(const uint8_t *buf, size_t len, cluster_assign_t *a) {
    if (cl_frame_type(buf, len) != CL_MSG_ASSIGN) return false;
    if (len < CL_HDR + 5) return false;
    const uint8_t *p = buf + CL_HDR;
    uint8_t nch = p[4];
    if (nch > CL_MAX_CHANS) return false;
    if (len - CL_HDR != (size_t)5 + nch) return false;    // exact length, no trailing junk
    if (a) {
        a->band = p[0];
        a->dwell_ms = get_u16(p + 1);
        a->home_ch = p[3];
        a->nch = nch;
        memcpy(a->chans, p + 5, nch);
    }
    return true;
}

// ---- HEARTBEAT ----
int cl_enc_heartbeat(uint8_t *out, size_t cap, bool from_core, uint16_t wifi_uniq, uint16_t ble_uniq) {
    if (cap < CL_HDR + 5) return -1;
    hdr(out, cap, CL_MSG_HEARTBEAT);
    out[CL_HDR] = from_core ? 1 : 0;
    put_u16(out + CL_HDR + 1, wifi_uniq);
    put_u16(out + CL_HDR + 3, ble_uniq);
    return CL_HDR + 5;
}
bool cl_dec_heartbeat(const uint8_t *buf, size_t len, bool *from_core, uint16_t *wifi_uniq, uint16_t *ble_uniq) {
    const uint8_t *b = body_of(buf, len, CL_MSG_HEARTBEAT, 5);
    if (!b) return false;
    if (from_core) *from_core = b[0] != 0;
    if (wifi_uniq) *wifi_uniq = get_u16(b + 1);
    if (ble_uniq) *ble_uniq = get_u16(b + 3);
    return true;
}

// ---- DATA batch builder ----
// Record layout: flags(1) rssi(1) mac(6) [channel(1) enc(1) if Wi-Fi] [lat(4) lon(4) if
// has_pos] namelen(1) name[namelen].
#define REC_FLAG_BLE 0x01
#define REC_FLAG_POS 0x02

static size_t rec_size(const cluster_rec_t *r) {
    size_t nl = strlen(r->ssid);
    if (nl > 32) nl = 32;
    return 1 + 1 + 6 + (r->ble ? 0 : 2) + (r->has_pos ? 8 : 0) + 1 + nl;
}

void cl_batch_begin(cl_batch_t *b, uint8_t *out, size_t cap, uint16_t seq) {
    b->buf = out; b->cap = cap; b->nrec = 0;
    hdr(out, cap, CL_MSG_DATA);
    put_u16(out + CL_HDR, seq);        // seq(2)
    b->nrec_off = CL_HDR + 2;
    out[b->nrec_off] = 0;              // record count, patched in finish
    b->len = CL_HDR + 3;
}

bool cl_batch_add(cl_batch_t *b, const cluster_rec_t *r) {
    if (b->nrec >= 255) return false;
    size_t need = rec_size(r);
    if (b->len + need > b->cap || b->len + need > CL_MAX_PAYLOAD) return false;
    uint8_t *p = b->buf + b->len;
    size_t nl = strlen(r->ssid);
    if (nl > 32) nl = 32;
    uint8_t flags = 0;
    if (r->ble) flags |= REC_FLAG_BLE;
    if (r->has_pos) flags |= REC_FLAG_POS;
    *p++ = flags;
    *p++ = (uint8_t)r->rssi;
    memcpy(p, r->mac, 6); p += 6;
    if (!r->ble) { *p++ = r->channel; *p++ = r->enc; }
    if (r->has_pos) { put_u32(p, (uint32_t)r->lat_e7); p += 4; put_u32(p, (uint32_t)r->lon_e7); p += 4; }
    *p++ = (uint8_t)nl;
    memcpy(p, r->ssid, nl); p += nl;
    b->len = (size_t)(p - b->buf);
    b->nrec++;
    return true;
}

int cl_batch_finish(cl_batch_t *b) {
    if (b->nrec == 0) return -1;
    b->buf[b->nrec_off] = b->nrec;
    return (int)b->len;
}

bool cl_dec_data(const uint8_t *buf, size_t len, uint16_t *seq, cl_rec_cb cb, void *ctx) {
    if (cl_frame_type(buf, len) != CL_MSG_DATA) return false;
    if (len < CL_HDR + 3) return false;
    if (seq) *seq = get_u16(buf + CL_HDR);
    uint8_t nrec = buf[CL_HDR + 2];
    size_t off = CL_HDR + 3;
    for (uint8_t i = 0; i < nrec; i++) {
        if (off + 8 > len) return false;               // flags + rssi + mac
        cluster_rec_t r;
        memset(&r, 0, sizeof r);
        uint8_t flags = buf[off++];
        r.rssi = (int8_t)buf[off++];
        r.ble = (flags & REC_FLAG_BLE) != 0;
        r.has_pos = (flags & REC_FLAG_POS) != 0;
        memcpy(r.mac, buf + off, 6); off += 6;
        if (!r.ble) {
            if (off + 2 > len) return false;
            r.channel = buf[off++]; r.enc = buf[off++];
        }
        if (r.has_pos) {
            if (off + 8 > len) return false;
            r.lat_e7 = get_i32(buf + off); off += 4;
            r.lon_e7 = get_i32(buf + off); off += 4;
        }
        if (off + 1 > len) return false;
        uint8_t nl = buf[off++];
        if (nl > 32 || off + nl > len) return false;
        memcpy(r.ssid, buf + off, nl); r.ssid[nl] = 0; off += nl;
        if (cb) cb(&r, ctx);
    }
    return off == len;      // every byte accounted for; reject trailing junk
}

// ---- DATA_ACK / STOP ----
int cl_enc_data_ack(uint8_t *out, size_t cap, uint16_t seq) {
    if (cap < CL_HDR + 2) return -1;
    hdr(out, cap, CL_MSG_DATA_ACK);
    put_u16(out + CL_HDR, seq);
    return CL_HDR + 2;
}
bool cl_dec_data_ack(const uint8_t *buf, size_t len, uint16_t *seq) {
    const uint8_t *b = body_of(buf, len, CL_MSG_DATA_ACK, 2);
    if (!b) return false;
    if (seq) *seq = get_u16(b);
    return true;
}
int cl_enc_stop(uint8_t *out, size_t cap) { return hdr(out, cap, CL_MSG_STOP); }

void cl_short_id(const uint8_t mac[6], char out[CL_ID_LEN]) {
    static const char hex[] = "0123456789ABCDEF";
    out[0] = hex[mac[4] >> 4]; out[1] = hex[mac[4] & 15];
    out[2] = hex[mac[5] >> 4]; out[3] = hex[mac[5] & 15];
    out[4] = 0;
}

// ---- channel planning ----
typedef struct { uint8_t ch, w; bool five; } plan_ch_t;
static const plan_ch_t PLAN_CHANS[] = {
    {1, 3, false}, {6, 3, false}, {11, 3, false},
    {2, 1, false}, {3, 1, false}, {4, 1, false}, {5, 1, false}, {7, 1, false},
    {8, 1, false}, {9, 1, false}, {10, 1, false}, {12, 1, false}, {13, 1, false},
    {36, 2, true}, {40, 2, true}, {44, 2, true}, {48, 2, true},
    {149, 2, true}, {153, 2, true}, {157, 2, true}, {161, 2, true}, {165, 2, true},
};

void cl_plan_auto(const uint8_t *caps, int n, uint8_t home, uint8_t lists[][CL_MAX_CHANS], uint8_t *nch) {
    int load[CL_MAX_NODES] = { 0 };
    if (n > CL_MAX_NODES) n = CL_MAX_NODES;
    for (int i = 0; i < n; i++) nch[i] = 0;
    // PLAN_CHANS is already heaviest first within each weight class; walk weight 3, 2, 1.
    for (int w = 3; w >= 1; w--) {
        for (unsigned k = 0; k < sizeof PLAN_CHANS / sizeof PLAN_CHANS[0]; k++) {
            const plan_ch_t *c = &PLAN_CHANS[k];
            if (c->w != w || c->ch == home) continue;
            int best = -1;
            for (int i = 0; i < n; i++) {
                uint8_t cp = caps[i] == 0xff ? (CL_CAP_2G4 | CL_CAP_5G) : caps[i];
                if (!(cp & (c->five ? CL_CAP_5G : CL_CAP_2G4)) || nch[i] >= CL_MAX_CHANS) continue;
                if (best < 0 || load[i] < load[best] || (load[i] == load[best] && nch[i] < nch[best])) best = i;
            }
            if (best < 0) continue;                    // nobody can scan it
            lists[best][nch[best]++] = c->ch;
            load[best] += c->w;
        }
    }
    for (int i = 0; i < n; i++) if (nch[i] == 0) { lists[i][0] = home; nch[i] = 1; }
}

static bool valid_ch(int c) {
    return (c >= 1 && c <= 14) || (c >= 32 && c <= 177 && c % 4 == 0) || (c >= 149 && c <= 177 && c % 4 == 1);
}
int cl_parse_chans(const char *s, uint8_t *chans) {
    int n = 0;
    while (*s) {
        while (*s == ' ' || *s == ',') s++;
        if (!*s) break;
        if (*s < '0' || *s > '9') return -1;
        int c = 0;
        while (*s >= '0' && *s <= '9') { c = c * 10 + (*s - '0'); if (c > 999) return -1; s++; }
        if (!valid_ch(c) || n >= CL_MAX_CHANS) return -1;
        for (int i = 0; i < n; i++) if (chans[i] == c) return -1;
        chans[n++] = (uint8_t)c;
    }
    return n > 0 ? n : -1;
}
