#include "lora_proto.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

// ---- presets (US915) ----
// Meshtastic: preset display names, bandwidths, spreading factors and coding rates from the
// Meshtastic firmware (modemPresetToParams); the frequency is filled in by lp_presets_init().
// MeshCore: the US "NARROW" recommendation and the Southern California "SOCAL" one.
static lp_preset_t s_presets[LP_P_COUNT] = {
    [LP_P_MT_LONGFAST]  = { "LONGFAST",  LP_NET_MT, 0, 250, 11, 5, 0x2B, 16 },
    [LP_P_MT_MEDFAST]   = { "MEDFAST",   LP_NET_MT, 0, 250,  9, 5, 0x2B, 16 },
    [LP_P_MT_MEDSLOW]   = { "MEDSLOW",   LP_NET_MT, 0, 250, 10, 5, 0x2B, 16 },
    [LP_P_MT_SHORTFAST] = { "SHORTFAST", LP_NET_MT, 0, 250,  7, 5, 0x2B, 16 },
    [LP_P_MT_LONGMOD]   = { "LONGMOD",   LP_NET_MT, 0, 125, 11, 8, 0x2B, 16 },
    [LP_P_MC_NARROW]    = { "NARROW",    LP_NET_MC, 910.525, 62.5, 7, 5, 0x12, 16 },
    [LP_P_MC_SOCAL]     = { "SOCAL",     LP_NET_MC, 927.875, 62.5, 7, 5, 0x12, 16 },
    [LP_P_LORAWAN]      = { "LORAWAN",   LP_NET_LW, 903.9, 125, 7, 5, 0x34, 8 },
    [LP_P_SWEEP]        = { "SWEEP",     LP_NET_SWEEP, LP_SWEEP_LO, 250, 7, 5, 0x12, 8 },
};
static const char *const MT_DISPLAY[] = { "LongFast", "MediumFast", "MediumSlow", "ShortFast", "LongMod" };

double lp_mt_slot_freq(const char *name, double f_lo, double f_hi, double bw_khz) {
    double bw = bw_khz / 1000.0;
    uint32_t slots = (uint32_t)lround((f_hi - f_lo) / bw), h = 5381;
    if (!slots) return f_lo;
    for (const char *c = name; *c; c++) h = ((h << 5) + h) + (unsigned char)*c;
    return f_lo + bw / 2 + (h % slots) * bw;
}
void lp_presets_init(void) {
    for (int i = LP_P_MT_LONGFAST; i <= LP_P_MT_LONGMOD; i++)
        s_presets[i].freq = lp_mt_slot_freq(MT_DISPLAY[i], 902.0, 928.0, s_presets[i].bw);
}
const lp_preset_t *lp_preset(int i) { return i >= 0 && i < LP_P_COUNT ? &s_presets[i] : NULL; }
double lp_lw_channel(int i) { return 903.9 + 0.2 * i; }

void lp_sync_regs(uint8_t sync, uint8_t out[2]) {
    out[0] = (uint8_t)((sync & 0xF0) | 0x04);
    out[1] = (uint8_t)(((sync & 0x0F) << 4) | 0x04);
}
int lp_bw_code(float bw) {
    static const struct { float bw; int code; } t[] = {
        { 7.8f, 0x00 }, { 10.4f, 0x08 }, { 15.6f, 0x01 }, { 20.8f, 0x09 }, { 31.25f, 0x02 },
        { 41.7f, 0x0A }, { 62.5f, 0x03 }, { 125, 0x04 }, { 250, 0x05 }, { 500, 0x06 } };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) if (fabsf(bw - t[i].bw) < 0.2f) return t[i].code;
    return -1;
}
bool lp_ldro(uint8_t sf, float bw) { return (float)(1u << sf) / bw > 16.0f; }
unsigned lp_airtime_ms(const lp_preset_t *p, size_t n) {
    double ts = (double)(1u << p->sf) / p->bw;            // ms per symbol
    int de = lp_ldro(p->sf, p->bw) ? 1 : 0;
    double num = 8.0 * n - 4.0 * p->sf + 28 + 16;         // CRC on, explicit header
    double sym = ceil(num / (4.0 * (p->sf - 2 * de)));
    if (sym < 0) sym = 0;
    sym = 8 + sym * p->cr;
    return (unsigned)ceil((p->preamble + 4.25 + sym) * ts);
}

// ---- small readers ----
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void put_le32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

// Protobuf: one field at a time. Returns false at the end or on a malformed field.
typedef struct { const uint8_t *p, *end; } pb_t;
typedef struct { int field, wt; uint64_t v; const uint8_t *data; size_t len; } pb_field_t;
static bool pb_varint(pb_t *b, uint64_t *v) {
    *v = 0;
    for (int s = 0; s < 64 && b->p < b->end; s += 7) {
        uint8_t c = *b->p++;
        *v |= (uint64_t)(c & 0x7F) << s;
        if (!(c & 0x80)) return true;
    }
    return false;
}
static bool pb_next(pb_t *b, pb_field_t *f) {
    if (b->p >= b->end) return false;
    uint64_t k;
    if (!pb_varint(b, &k) || k >> 3 == 0) return false;
    f->field = (int)(k >> 3); f->wt = (int)(k & 7); f->data = NULL; f->len = 0; f->v = 0;
    switch (f->wt) {
    case 0: return pb_varint(b, &f->v);
    case 1: if (b->end - b->p < 8) return false; f->data = b->p; f->v = le32(b->p) | (uint64_t)le32(b->p + 4) << 32; b->p += 8; return true;
    case 2: { uint64_t l; if (!pb_varint(b, &l) || l > (uint64_t)(b->end - b->p)) return false;
              f->data = b->p; f->len = (size_t)l; b->p += l; return true; }
    case 5: if (b->end - b->p < 4) return false; f->data = b->p; f->v = le32(b->p); b->p += 4; return true;
    default: return false;
    }
}
static void pb_str(char *out, size_t cap, const pb_field_t *f) { lp_ascii(out, cap, f->data, f->len); }

// ---- Meshtastic ----
const uint8_t LP_MT_DEFAULT_KEY[16] = { 0xd4, 0xf1, 0xbb, 0x3a, 0x20, 0x29, 0x07, 0x59,
                                        0xf0, 0xbc, 0xff, 0xab, 0xcf, 0x4e, 0x69, 0x01 };
bool lp_mt_header(const uint8_t *p, size_t n, lp_mt_hdr_t *h) {
    if (n < LP_MT_HDR) return false;
    h->dest = le32(p); h->from = le32(p + 4); h->id = le32(p + 8);
    h->flags = p[12]; h->chan = p[13]; h->next_hop = p[14]; h->relay = p[15];
    h->hop_limit = h->flags & 7; h->want_ack = h->flags >> 3 & 1; h->via_mqtt = h->flags >> 4 & 1;
    h->hop_start = h->flags >> 5 & 7;
    return true;
}
void lp_mt_header_write(uint8_t out[LP_MT_HDR], const lp_mt_hdr_t *h) {
    put_le32(out, h->dest); put_le32(out + 4, h->from); put_le32(out + 8, h->id);
    out[12] = (uint8_t)((h->hop_limit & 7) | (h->want_ack ? 8 : 0) | (h->via_mqtt ? 16 : 0) | (h->hop_start & 7) << 5);
    out[13] = h->chan; out[14] = h->next_hop; out[15] = h->relay;
}
// The packet id as a 64-bit little-endian number, then the sender, then zeros.
void lp_mt_nonce(uint32_t id, uint32_t from, uint8_t iv[16]) {
    memset(iv, 0, 16);
    put_le32(iv, id); put_le32(iv + 8, from);
}
uint8_t lp_mt_chan_hash(const char *name, const uint8_t *key, size_t keylen) {
    uint8_t h = 0;
    for (const char *c = name; *c; c++) h ^= (uint8_t)*c;
    for (size_t i = 0; i < keylen; i++) h ^= key[i];
    return h;
}
const char *lp_mt_port_name(int port) {
    switch (port) {
    case LP_PORT_TEXT: return "TEXT";            case LP_PORT_REMOTE_HW: return "REMOTE HW";
    case LP_PORT_POSITION: return "POSITION";    case LP_PORT_NODEINFO: return "NODEINFO";
    case LP_PORT_ROUTING: return "ROUTING";      case LP_PORT_ADMIN: return "ADMIN";
    case LP_PORT_WAYPOINT: return "WAYPOINT";    case LP_PORT_DETECTION: return "DETECTION";
    case LP_PORT_ALERT: return "ALERT";          case LP_PORT_PAX: return "PAXCOUNT";
    case LP_PORT_STORE_FWD: return "STORE FWD";  case LP_PORT_RANGE_TEST: return "RANGE TEST";
    case LP_PORT_TELEMETRY: return "TELEMETRY";  case LP_PORT_TRACEROUTE: return "TRACEROUTE";
    case LP_PORT_NEIGHBOR: return "NEIGHBORS";   case LP_PORT_MAP_REPORT: return "MAP REPORT";
    default: return "PORT";
    }
}
bool lp_mt_data(const uint8_t *p, size_t n, lp_mt_data_t *d) {
    memset(d, 0, sizeof *d);
    d->port = -1;
    pb_t b = { p, p + n };
    pb_field_t f;
    while (pb_next(&b, &f)) {
        if (f.field == 1 && f.wt == 0) d->port = (int)f.v;
        else if (f.field == 2 && f.wt == 2) { d->payload = f.data; d->len = f.len; }
        else if (f.field == 6 && f.wt == 5) d->request_id = (uint32_t)f.v;
        else if (f.field == 7 && f.wt == 5) d->reply_id = (uint32_t)f.v;
    }
    // A wrong key decrypts to noise, which seldom parses to the end with a sane port number.
    return b.p == b.end && d->port > 0 && d->port < 512;
}
bool lp_mt_user(const uint8_t *p, size_t n, lp_mt_user_t *u) {
    memset(u, 0, sizeof *u);
    u->hw_model = -1;
    pb_t b = { p, p + n };
    pb_field_t f;
    bool any = false;
    while (pb_next(&b, &f)) {
        if (f.wt == 2 && f.field == 1) { pb_str(u->id, sizeof u->id, &f); any = true; }
        else if (f.wt == 2 && f.field == 2) { pb_str(u->long_name, sizeof u->long_name, &f); any = true; }
        else if (f.wt == 2 && f.field == 3) { pb_str(u->short_name, sizeof u->short_name, &f); any = true; }
        else if (f.wt == 0 && f.field == 5) u->hw_model = (int)f.v;
        else if (f.wt == 0 && f.field == 7) u->role = (int)f.v;
    }
    return any;
}
bool lp_mt_position(const uint8_t *p, size_t n, lp_mt_pos_t *pos) {
    memset(pos, 0, sizeof *pos);
    pb_t b = { p, p + n };
    pb_field_t f;
    bool lat = false, lon = false;
    while (pb_next(&b, &f)) {
        if (f.field == 1 && f.wt == 5) { pos->lat_i = (int32_t)(uint32_t)f.v; lat = true; }
        else if (f.field == 2 && f.wt == 5) { pos->lon_i = (int32_t)(uint32_t)f.v; lon = true; }
        else if (f.field == 3 && f.wt == 0) { pos->alt = (int32_t)f.v; pos->has_alt = true; }
        else if (f.field == 4 && f.wt == 5) pos->time = (uint32_t)f.v;
    }
    pos->has_pos = lat && lon && (pos->lat_i || pos->lon_i);
    return pos->has_pos;
}
bool lp_mt_telemetry(const uint8_t *p, size_t n, lp_mt_telem_t *t) {
    memset(t, 0, sizeof *t);
    pb_t b = { p, p + n };
    pb_field_t f;
    while (pb_next(&b, &f)) {
        if (f.field != 2 || f.wt != 2) continue;            // device metrics
        pb_t m = { f.data, f.data + f.len };
        pb_field_t g;
        while (pb_next(&m, &g)) {
            if (g.field == 1 && g.wt == 0) { t->battery = (int)g.v; t->has_battery = true; }
            else if (g.field == 2 && g.wt == 5) { uint32_t v = (uint32_t)g.v; memcpy(&t->voltage, &v, 4); }
        }
        return true;
    }
    return false;
}
const char *lp_mt_hw_name(int hw) {
    switch (hw) {
    case 1: case 2: case 3: case 8: case 15: return "T-LORA";
    case 4: case 6: return "T-BEAM";              case 7: return "T-ECHO";
    case 9: return "RAK4631";                     case 12: return "T-BEAM S3";
    case 13: return "RAK11200";                   case 14: case 17: return "NANO G1";
    case 16: return "T3-S3";                      case 18: return "NANO G2";
    case 5: case 10: case 11: return "HELTEC V2"; case 25: return "STATION G1";
    case 26: return "RAK11310";                   case 31: return "STATION G2";
    case 39: return "DIY";                        case 42: return "M5STACK";
    case 43: return "HELTEC V3";                  case 44: return "HELTEC WSL3";
    case 47: return "RPI PICO";                   case 48: case 58: return "HELTEC TRACKER";
    case 49: case 57: return "HELTEC PAPER";      case 50: return "T-DECK";
    case 51: return "T-WATCH S3";                 case 53: return "HELTEC HT62";
    case 255: return "PRIVATE";
    default: return "";
    }
}
const char *lp_mt_role_name(int r) {
    static const char *const n[] = { "CLIENT", "CLIENT MUTE", "ROUTER", "ROUTER CLIENT", "REPEATER", "TRACKER",
                                     "SENSOR", "TAK", "CLIENT HIDDEN", "LOST+FOUND", "TAK TRACKER", "ROUTER LATE" };
    return r >= 0 && r < (int)(sizeof n / sizeof n[0]) ? n[r] : "?";
}
static size_t pb_put_varint(uint8_t *o, size_t cap, size_t at, uint64_t v) {
    do {
        if (at >= cap) return 0;
        o[at++] = (uint8_t)((v & 0x7F) | (v > 0x7F ? 0x80 : 0));
        v >>= 7;
    } while (v);
    return at;
}
static size_t pb_put_bytes(uint8_t *o, size_t cap, size_t at, int field, const void *d, size_t n) {
    at = pb_put_varint(o, cap, at, (uint64_t)field << 3 | 2);
    if (!at) return 0;
    at = pb_put_varint(o, cap, at, n);
    if (!at || at + n > cap) return 0;
    memcpy(o + at, d, n);
    return at + n;
}
size_t lp_mt_build_data(uint8_t *out, size_t cap, int port, const uint8_t *payload, size_t len) {
    size_t at = pb_put_varint(out, cap, 0, 1 << 3 | 0);
    if (at) at = pb_put_varint(out, cap, at, (uint64_t)port);
    if (at) at = pb_put_bytes(out, cap, at, 2, payload, len);
    return at;
}
size_t lp_mt_build_user(uint8_t *out, size_t cap, uint32_t node, const char *long_name, const char *short_name, int hw) {
    char id[12];
    snprintf(id, sizeof id, "!%08x", (unsigned)node);
    size_t at = pb_put_bytes(out, cap, 0, 1, id, strlen(id));
    if (at) at = pb_put_bytes(out, cap, at, 2, long_name, strlen(long_name));
    if (at) at = pb_put_bytes(out, cap, at, 3, short_name, strlen(short_name));
    if (at) at = pb_put_varint(out, cap, at, 5 << 3 | 0);
    if (at) at = pb_put_varint(out, cap, at, (uint64_t)hw);
    return at;
}

// ---- MeshCore ----
const uint8_t LP_MC_PUBLIC_KEY[16] = { 0x8b, 0x33, 0x87, 0xe9, 0xc5, 0xcd, 0xea, 0x6a,
                                       0xc9, 0xe5, 0xed, 0xba, 0xa1, 0x15, 0xcd, 0x72 };
bool lp_mc_parse(const uint8_t *p, size_t n, lp_mc_pkt_t *m) {
    memset(m, 0, sizeof *m);
    if (n < 2) return false;
    size_t at = 0;
    uint8_t h = p[at++];
    m->route = h & 3; m->type = h >> 2 & 0x0F; m->ver = h >> 6;
    if (m->ver != 0) return false;                       // only version 1 packets exist so far
    if (m->route == 0 || m->route == 3) at += 4;         // transport codes
    if (at >= n) return false;
    uint8_t pl = p[at++];
    if (pl >> 6 == 3) return false;                      // hash size 4 is reserved
    m->hash_size = (pl >> 6) + 1;
    m->path_count = pl & 0x3F;
    size_t path_bytes = (size_t)m->path_count * m->hash_size;
    if (path_bytes > 64 || at + path_bytes > n) return false;
    m->path = p + at; at += path_bytes;
    m->payload = p + at; m->payload_len = n - at;
    if (m->payload_len > 184) return false;
    return true;
}
const char *lp_mc_type_name(int t) {
    static const char *const n[] = { "REQ", "RESPONSE", "DM", "ACK", "ADVERT", "GRP TXT", "GRP DATA",
                                     "ANON REQ", "PATH", "TRACE", "MULTIPART", "CONTROL" };
    if (t == LP_MC_RAW) return "RAW";
    return t >= 0 && t < (int)(sizeof n / sizeof n[0]) ? n[t] : "TYPE?";
}
bool lp_mc_advert(const uint8_t *pl, size_t n, lp_mc_advert_t *a) {
    memset(a, 0, sizeof *a);
    if (n < 32 + 4 + 64 + 1 || n > 32 + 4 + 64 + 32) return false;
    a->pubkey = pl;
    a->timestamp = le32(pl + 32);
    const uint8_t *app = pl + 100;
    size_t an = n - 100, i = 1;
    uint8_t fl = app[0];
    a->node_type = fl & 0x0F;
    if (fl & 0x10) {
        if (i + 8 > an) return false;
        a->lat_e6 = (int32_t)le32(app + i); a->lon_e6 = (int32_t)le32(app + i + 4);
        a->has_pos = a->lat_e6 || a->lon_e6;
        i += 8;
    }
    if (fl & 0x20) i += 2;
    if (fl & 0x40) i += 2;
    if (i > an) return false;
    if ((fl & 0x80) && i < an) {
        size_t k = 0;
        while (i + k < an && app[i + k]) k++;
        lp_ascii(a->name, sizeof a->name, app + i, k);
    }
    return true;
}
const char *lp_mc_node_type_name(int t) {
    static const char *const n[] = { "NONE", "CHAT", "REPEATER", "ROOM", "SENSOR" };
    return t >= 0 && t <= 4 ? n[t] : "?";
}
bool lp_mc_grp_text(const uint8_t *plain, size_t n, lp_mc_grp_text_t *t) {
    memset(t, 0, sizeof *t);
    if (n < 5) return false;
    t->timestamp = le32(plain);
    t->txt_type = plain[4] >> 2;
    const uint8_t *s = plain + 5;
    size_t k = 0;
    while (5 + k < n && s[k]) k++;                       // zero padded to the block size
    const uint8_t *sep = NULL;
    for (size_t i = 0; i + 1 < k; i++) if (s[i] == ':' && s[i + 1] == ' ') { sep = s + i; break; }
    if (sep) {
        lp_ascii(t->sender, sizeof t->sender, s, (size_t)(sep - s));
        lp_ascii(t->text, sizeof t->text, sep + 2, k - (size_t)(sep + 2 - s));
    } else lp_ascii(t->text, sizeof t->text, s, k);
    return true;
}
size_t lp_mc_build_grp(uint8_t *out, size_t cap, uint8_t chan_hash, const uint8_t *blob, size_t len) {
    if (3 + len > cap || len + 1 > 184) return 0;
    out[0] = 0x01 | LP_MC_GRP_TXT << 2;                  // flood, group text, version 1
    out[1] = 0;                                          // no path yet; 1-byte hashes
    out[2] = chan_hash;
    memcpy(out + 3, blob, len);
    return 3 + len;
}
size_t lp_mc_grp_plain(uint8_t *out, size_t cap, uint32_t ts, const char *sender, const char *text) {
    int n = snprintf((char *)out + 5, cap > 5 ? cap - 5 : 0, "%s: %s", sender, text);
    if (cap < 6 || n < 0 || (size_t)n >= cap - 5) return 0;
    put_le32(out, ts); out[4] = 0;
    return 5 + (size_t)n;
}

// ---- LoRaWAN ----
bool lp_lw_parse(const uint8_t *p, size_t n, lp_lw_t *f) {
    memset(f, 0, sizeof *f);
    f->fport = -1;
    if (n < 5) return false;
    f->mtype = p[0] >> 5;
    if ((p[0] & 3) != 0) return false;                   // major version: only LoRaWAN R1
    switch (f->mtype) {
    case LP_LW_JOIN_REQ:
        if (n != 23) return false;
        for (int i = 7; i >= 0; i--) { f->join_eui = f->join_eui << 8 | p[1 + i]; f->dev_eui = f->dev_eui << 8 | p[9 + i]; }
        f->dev_nonce = (uint16_t)(p[17] | p[18] << 8);
        return true;
    case LP_LW_JOIN_ACC: return n == 17 || n == 33;
    case LP_LW_UNCONF_UP: case LP_LW_UNCONF_DN: case LP_LW_CONF_UP: case LP_LW_CONF_DN: {
        if (n < 12) return false;                        // MHDR, FHDR (7), MIC (4)
        f->dev_addr = le32(p + 1);
        uint8_t fopts = p[5] & 0x0F;
        f->fcnt = (uint16_t)(p[6] | p[7] << 8);
        size_t at = 8 + fopts;
        if (at + 4 > n) return false;
        if (at + 4 < n) f->fport = p[at];
        return true;
    }
    default: return true;
    }
}
const char *lp_lw_mtype_name(int t) {
    static const char *const n[] = { "JOIN REQ", "JOIN ACCEPT", "UPLINK", "DOWNLINK", "CONF UP", "CONF DOWN", "REJOIN", "PROPRIETARY" };
    return t >= 0 && t < 8 ? n[t] : "?";
}

// ---- helpers ----
void lp_ascii(char *out, size_t cap, const uint8_t *in, size_t n) {
    size_t o = 0;
    if (!cap) return;
    for (size_t i = 0; i < n && o + 1 < cap; i++) {
        uint8_t c = in[i];
        if (c >= 0x80) {                                  // a multi-byte character: one '?' for it
            if ((c & 0xC0) == 0x80) continue;            // continuation byte
            out[o++] = '?';
        } else if (c >= 32 && c < 127) out[o++] = (char)c;
        else if (c == '\n' || c == '\t') out[o++] = ' ';
    }
    out[o] = 0;
}
int64_t lp_unix(int y, int mo, int d, int h, int mi, int s) {
    // days from civil (Howard Hinnant)
    y -= mo <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (unsigned)(mo + (mo > 2 ? -3 : 9)) + 2) / 5 + (unsigned)d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + (int64_t)doe - 719468;
    return days * 86400 + h * 3600 + mi * 60 + s;
}
double lp_dist_m(double lat1, double lon1, double lat2, double lon2) {
    const double r = 6371000.0, k = M_PI / 180.0;
    double dlat = (lat2 - lat1) * k, dlon = (lon2 - lon1) * k;
    double a = sin(dlat / 2) * sin(dlat / 2) + cos(lat1 * k) * cos(lat2 * k) * sin(dlon / 2) * sin(dlon / 2);
    return 2 * r * atan2(sqrt(a), sqrt(1 - a));
}
uint32_t lp_fnv1a(const uint8_t *p, size_t n, uint32_t h) {
    if (!h) h = 2166136261u;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}
