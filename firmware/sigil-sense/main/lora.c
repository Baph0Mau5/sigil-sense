#include "lora.h"
#include <string.h>

#ifndef SIGIL_LORA_CS
bool lora_start(const lora_hooks_t *h, const uint8_t mac[6]) { (void)h; (void)mac; return false; }
bool lora_present(void) { return false; }
void lora_status(lora_status_t *s) { memset(s, 0, sizeof *s); s->preset = -1; s->lock = -1; s->chat = -1; }
int lora_node_count(void) { return 0; }
bool lora_node_at(int i, lora_node_t *o) { (void)i; (void)o; return false; }
bool lora_node_find(uint8_t n, uint32_t id, lora_node_t *o) { (void)n; (void)id; (void)o; return false; }
int lora_pkt_count(void) { return 0; }
bool lora_pkt_at(int i, lora_pkt_t *o) { (void)i; (void)o; return false; }
int lora_msg_count(int net) { (void)net; return 0; }
bool lora_msg_at(int net, int i, lora_msg_t *o) { (void)net; (void)i; (void)o; return false; }
void lora_spectrum(int8_t out[LP_SWEEP_BINS]) { memset(out, -128, LP_SWEEP_BINS); }
void lora_set_lock(int p) { (void)p; }
void lora_set_chat(int n) { (void)n; }
void lora_set_sweep_view(bool on) { (void)on; }
bool lora_send(int net, const char *t) { (void)net; (void)t; return false; }
void lora_command(const char *a) { (void)a; }
#else

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lora_crypto.h"
#include "storage.h"
#include "sx1262.h"
#include "driver/spi_master.h"
#include "soc/soc_caps.h"
#include "nvs.h"

static const char *TAG = "lora";
#define MAX_NODES 200
#define MAX_PKTS  100
#define MAX_MSGS  50
#define TX_POWER_DBM 20
#define NODEINFO_EVERY_S 1800          // re-announce our name while a Meshtastic chat is open

// Survey: each preset in turn for its dwell. Meshtastic LongFast (the default) and MeshCore
// get the longest turns; the sweep is short because it covers the whole band in a fraction
// of a second.
static const struct { uint8_t preset, dwell_s; } SURVEY[] = {
    { LP_P_MT_LONGFAST, 30 }, { LP_P_MC_NARROW, 20 }, { LP_P_MT_MEDFAST, 15 }, { LP_P_MC_SOCAL, 15 },
    { LP_P_MT_MEDSLOW, 10 }, { LP_P_MT_SHORTFAST, 8 }, { LP_P_MT_LONGMOD, 8 }, { LP_P_LORAWAN, 16 },
    { LP_P_SWEEP, 4 },
};
#define SURVEY_N (int)(sizeof SURVEY / sizeof SURVEY[0])
#define LW_HOP_MS 500                  // LoRaWAN: next channel / spreading factor this often

// Dual (the default): Meshtastic and MeshCore at once, on one radio. Home is the MeshCore preset
// (short symbols, so its 16-symbol preamble is ~33 ms); every DUAL_HOME_MS the radio hops to the
// Meshtastic preset for a 2-symbol channel activity check (~16 ms at LongFast) and comes back.
// LongFast's preamble is ~131 ms, so a check always lands inside one; on a hit the chip goes
// straight into receive for that packet. A MeshCore packet that has started arriving at home is
// never left for a check. Squatch Watch (SquachWatch-CYD) does the same; written from the protocol.
#define LP_DUAL -3
#define DUAL_HOME_MS 60
#define DUAL_STAY_MS 700               // a MeshCore preamble/header seen at home: stay this long
#define DUAL_CAD_RX_MS 300             // after a hit: receive this long for the header to arrive
static int s_dual_mc = LP_P_MC_SOCAL, s_dual_mt = LP_P_MT_LONGFAST;
static volatile bool s_survey;         // the old preset survey instead of dual
static unsigned s_cad_n, s_cad_hit, s_cad_pkt, s_cad_to, s_cad_pre, s_cad_hdr, s_cad_bad;
static volatile bool s_dual_swap;
static volatile int s_cadpoll = -1;    // test: CAD -> receive in a loop on one preset, no hopping
static int64_t s_cadpoll_until;      // test: home on the Meshtastic preset, checks on MeshCore (proves CAD on a busy channel)
// The KCT8103L front end's receive LNA adds ~17 dB before the chip measures: report the antenna level.
#define FEM_LNA_DB 17
static int antenna_rssi(int chip_rssi) { return !strcmp(sx_fem_name(), "KCT8103L") && sx_fem_lna(-1) ? chip_rssi - FEM_LNA_DB : chip_rssi; }

static lora_hooks_t s_h;
static SemaphoreHandle_t s_mx;
static volatile bool s_present;
static lora_node_t *s_nodes;
static int s_node_n;
static lora_pkt_t *s_pkts;
static int s_pkt_head, s_pkt_n;                 // ring: newest at s_pkt_head - 1
static lora_msg_t *s_msgs[2];
static int s_msg_head[2], s_msg_n[2];
static int8_t s_spec[LP_SWEEP_BINS];
static lora_status_t s_st;
static uint8_t s_mt_hash[LP_P_MT_LONGMOD + 1]; // channel hash of each Meshtastic preset's default channel
static uint8_t s_mc_pub_hash;
static volatile int s_lock = -1, s_chat = -1;
static volatile bool s_sweep_view;
static uint32_t s_dedup[64];                    // recently seen packets (Meshtastic from^id, MeshCore payload hash)
static int s_dedup_at;
typedef struct { int net; char text[200]; } txreq_t;
static QueueHandle_t s_txq;
static int64_t s_mt_announced_us;

static uint32_t uptime_s(void) { return (uint32_t)(esp_timer_get_time() / 1000000); }
static void *big_calloc(size_t n, size_t sz) {
    void *p = heap_caps_calloc(n, sz, MALLOC_CAP_SPIRAM);
    return p ? p : calloc(n, sz);
}
static bool seen(uint32_t key) {
    for (int i = 0; i < 64; i++) if (s_dedup[i] == key) return true;
    s_dedup[s_dedup_at] = key; s_dedup_at = (s_dedup_at + 1) % 64;
    return false;
}
// Seconds since 1970 from the GPS, 0 if it has no date.
static uint32_t unix_now(void) {
    sigil_gps_t g;
    if (!s_h.fix || !s_h.fix(&g) || g.year < 2020) return 0;
    return (uint32_t)lp_unix(g.year, g.mon, g.day, g.hour, g.min, g.sec);
}

// ---- stores (call with s_mx held) ----
static lora_node_t *node_get(uint8_t net, uint32_t id, const lp_preset_t *p, int preset) {
    for (int i = 0; i < s_node_n; i++) if (s_nodes[i].net == net && s_nodes[i].id == id) return &s_nodes[i];
    int slot = s_node_n;
    if (s_node_n < MAX_NODES) s_node_n++;
    else {                                           // full: reuse the one heard least recently
        slot = 0;
        for (int i = 1; i < s_node_n; i++) if (s_nodes[i].last_s < s_nodes[slot].last_s) slot = i;
    }
    lora_node_t *n = &s_nodes[slot];
    memset(n, 0, sizeof *n);
    n->net = net; n->id = id; n->role = -1; n->hw = -1; n->batt = -1;
    n->first_s = uptime_s(); n->preset = (uint8_t)preset;
    (void)p;
    return n;
}
static void node_heard(lora_node_t *n, int rssi, float snr, int preset, int hops) {
    n->rssi = (int16_t)rssi; n->snr = snr; n->preset = (uint8_t)preset; n->hops = (uint8_t)(hops < 0 ? 0 : hops);
    n->last_s = uptime_s(); n->pkts++;
    sigil_gps_t g;
    if (s_h.fix && s_h.fix(&g) && g.valid) { n->heard_at = true; n->my_lat = g.lat; n->my_lon = g.lon; }
}
static lora_pkt_t *pkt_add(void) {
    lora_pkt_t *p = &s_pkts[s_pkt_head];
    s_pkt_head = (s_pkt_head + 1) % MAX_PKTS;
    if (s_pkt_n < MAX_PKTS) s_pkt_n++;
    memset(p, 0, sizeof *p);
    p->t_s = uptime_s();
    return p;
}
static lora_msg_t *msg_add(int net) {
    lora_msg_t *m = &s_msgs[net][s_msg_head[net]];
    s_msg_head[net] = (s_msg_head[net] + 1) % MAX_MSGS;
    if (s_msg_n[net] < MAX_MSGS) s_msg_n[net]++;
    memset(m, 0, sizeof *m);
    m->t_s = uptime_s();
    s_st.msgs[net]++;
    return m;
}
static const char *node_label(const lora_node_t *n, char *buf, size_t cap) {
    if (n && n->name[0]) return n->name;
    if (n && n->net == LP_NET_MT) snprintf(buf, cap, "!%08x", (unsigned)n->id);
    else if (n) snprintf(buf, cap, "%08X", (unsigned)n->id);
    else snprintf(buf, cap, "?");
    return buf;
}

// ---- output: serial line and SD log ----
static void json_str(char *o, size_t cap, const char *s) {
    size_t k = 0;
    for (; *s && k + 3 < cap; s++) {
        if (*s == '"' || *s == '\\') o[k++] = '\\';
        o[k++] = (*s >= 32 && *s < 127) ? *s : '?';
    }
    o[k] = 0;
}
static void report(const lora_pkt_t *p, const lp_preset_t *pr, const lora_node_t *n) {
    static const char *const NET[] = { "mt", "mc", "lw", "sweep" };
    char info[100], line[480];
    json_str(info, sizeof info, p->info);
    if (s_h.emit) {
        // The sender as Rune keeps it (name, hops, where it says it is), so the app needs no node list.
        char nm[80] = "", npos[64] = "";
        if (n) json_str(nm, sizeof nm, n->name);
        if (n && n->has_pos) snprintf(npos, sizeof npos, ",\"lat\":%.6f,\"lon\":%.6f", n->lat, n->lon);
        int k = snprintf(line, sizeof line, "@SIGIL {\"t\":\"lora\",\"net\":\"%s\",\"preset\":\"%s\",\"freq\":%.3f,\"sf\":%u,"
                         "\"rssi\":%d,\"snr\":%.2f,\"len\":%u,\"from\":\"%08x\",\"what\":\"%s\",\"info\":\"%s\","
                         "\"name\":\"%s\",\"hops\":%u%s}\n",
                         NET[p->net], pr->name, p->freq, p->sf, p->rssi, p->snr, p->len, (unsigned)p->from, p->what, info,
                         nm, n ? n->hops : 0, npos);
        if (k > 0 && k < (int)sizeof line) s_h.emit(line, k);
    }
    // SD: utc, our position, then the packet. Written with or without a fix, since the mesh
    // traffic is worth keeping either way; rows without one have empty position columns.
    sigil_gps_t g;
    bool fix = s_h.fix && s_h.fix(&g) && g.valid;
    char pos[64] = ",,";
    if (fix) snprintf(pos, sizeof pos, "%.6f,%.6f,%.1f", g.lat, g.lon, g.hdop);
    char utc[40] = "";
    if (fix && g.year >= 2020) snprintf(utc, sizeof utc, "%04d-%02d-%02d %02d:%02d:%02d", g.year, g.mon, g.day, g.hour, g.min, g.sec);
    char hex[2 * LORA_RAW_MAX + 1];
    for (int i = 0; i < p->len && i < LORA_RAW_MAX; i++) snprintf(hex + 2 * i, 3, "%02X", p->raw[i]);
    hex[2 * (p->len < LORA_RAW_MAX ? p->len : LORA_RAW_MAX)] = 0;
    char npos[48] = ",";
    if (n && n->has_pos) snprintf(npos, sizeof npos, "%.6f,%.6f", n->lat, n->lon);
    char name[40] = "";
    if (n) { const char *s = n->name; size_t k = 0; for (; *s && k < sizeof name - 1; s++) name[k++] = *s == ',' ? ' ' : *s; name[k] = 0; }
    char what_info[64];
    { const char *s = p->info; size_t k = 0; for (; *s && k < sizeof what_info - 1; s++) what_info[k++] = *s == ',' ? ' ' : *s; what_info[k] = 0; }
    int k = snprintf(line, sizeof line, "%s,%s,%s,%s,%.4f,%u,%.1f,%d,%.2f,%08X,%s,%s,%s,%s,%u,%u,%s\n",
                     utc, pos, NET[p->net], pr->name, p->freq, p->sf, pr->bw, p->rssi, p->snr, (unsigned)p->from,
                     p->what, what_info, name, npos, n ? n->hops : 0, p->len, hex);
    if (k > 0 && k < (int)sizeof line) storage_lora(line);
}

// ---- decoding ----
static void handle_mt(const uint8_t *b, int len, int rssi, float snr, int preset) {
    const lp_preset_t *pr = lp_preset(preset);
    lp_mt_hdr_t h;
    if (!lp_mt_header(b, (size_t)len, &h)) return;
    if (h.from == s_st.node_num) return;                  // our own packet, repeated back
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool dup = seen(h.from ^ h.id ^ 0x4D540000);
    lora_node_t *n = node_get(LP_NET_MT, h.from, pr, preset);
    if (dup) {                                           // a relay of something already heard
        s_st.dups++;
        if (rssi > n->rssi) n->rssi = (int16_t)rssi;
        xSemaphoreGive(s_mx);
        return;
    }
    node_heard(n, rssi, snr, preset, h.hop_start ? h.hop_start - h.hop_limit : 0);
    lora_pkt_t *p = pkt_add();
    p->net = LP_NET_MT; p->preset = (uint8_t)preset; p->rssi = (int16_t)rssi; p->snr = snr;
    p->freq = pr->freq; p->sf = pr->sf; p->from = h.from;
    p->len = (uint8_t)len; memcpy(p->raw, b, len < LORA_RAW_MAX ? len : LORA_RAW_MAX);
    strlcpy(p->what, "ENCRYPTED", sizeof p->what);
    if (h.chan == 0 && h.dest != 0xFFFFFFFF) strlcpy(p->what, "PKI DM", sizeof p->what);
    // Try the default key under each preset's default channel name with this hash.
    uint8_t plain[256];
    bool done = false;
    for (int c = LP_P_MT_LONGFAST; c <= LP_P_MT_LONGMOD && !done && len > LP_MT_HDR; c++) {
        if (s_mt_hash[c] != h.chan) continue;
        size_t pn = (size_t)len - LP_MT_HDR;
        memcpy(plain, b + LP_MT_HDR, pn);
        uint8_t iv[16];
        lp_mt_nonce(h.id, h.from, iv);
        lc_aes_ctr(LP_MT_DEFAULT_KEY, 16, iv, plain, pn);
        lp_mt_data_t d;
        if (!lp_mt_data(plain, pn, &d)) continue;
        done = true;
        strlcpy(p->what, lp_mt_port_name(d.port), sizeof p->what);
        if (d.port == LP_PORT_TEXT) {
            lora_msg_t *m = msg_add(LP_NET_MT);
            char nb[16];
            strlcpy(m->who, n->short_name[0] ? n->short_name : node_label(n, nb, sizeof nb), sizeof m->who);
            if (n->name[0]) strlcpy(m->who, n->name, sizeof m->who);
            lp_ascii(m->text, sizeof m->text, d.payload, d.len);
            m->rssi = (int16_t)rssi; m->hops = n->hops;
            strlcpy(p->info, m->text, sizeof p->info);
        } else if (d.port == LP_PORT_NODEINFO) {
            lp_mt_user_t u;
            if (lp_mt_user(d.payload, d.len, &u)) {
                if (u.long_name[0]) strlcpy(n->name, u.long_name, sizeof n->name);
                if (u.short_name[0]) strlcpy(n->short_name, u.short_name, sizeof n->short_name);
                if (u.hw_model >= 0) n->hw = (int16_t)u.hw_model;
                n->role = (int16_t)u.role;
                snprintf(p->info, sizeof p->info, "%s %s", u.short_name, u.long_name);
            }
        } else if (d.port == LP_PORT_POSITION) {
            lp_mt_pos_t q;
            if (lp_mt_position(d.payload, d.len, &q)) {
                n->has_pos = true; n->lat = q.lat_i / 1e7; n->lon = q.lon_i / 1e7;
                snprintf(p->info, sizeof p->info, "%.4f %.4f", n->lat, n->lon);
            }
        } else if (d.port == LP_PORT_TELEMETRY) {
            lp_mt_telem_t t;
            if (lp_mt_telemetry(d.payload, d.len, &t) && t.has_battery) {
                n->batt = (int8_t)(t.battery > 101 ? 101 : t.battery);
                snprintf(p->info, sizeof p->info, "BATT %d%% %.2fV", t.battery, t.voltage);
            }
        }
    }
    if (!p->info[0]) {
        char nb[16];
        snprintf(p->info, sizeof p->info, "%s CH %02X", node_label(n, nb, sizeof nb), h.chan);
    }
    s_st.pkts++;
    lora_pkt_t copy = *p; lora_node_t nc = *n;
    xSemaphoreGive(s_mx);
    report(&copy, pr, &nc);
}

static void handle_mc(const uint8_t *b, int len, int rssi, float snr, int preset) {
    const lp_preset_t *pr = lp_preset(preset);
    lp_mc_pkt_t m;
    if (!lp_mc_parse(b, (size_t)len, &m)) return;
    uint32_t key = lp_fnv1a(&m.type, 1, 0);
    key = lp_fnv1a(m.payload, m.payload_len, key);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (seen(key)) { s_st.dups++; xSemaphoreGive(s_mx); return; }
    lora_pkt_t *p = pkt_add();
    p->net = LP_NET_MC; p->preset = (uint8_t)preset; p->rssi = (int16_t)rssi; p->snr = snr;
    p->freq = pr->freq; p->sf = pr->sf;
    p->len = (uint8_t)len; memcpy(p->raw, b, len < LORA_RAW_MAX ? len : LORA_RAW_MAX);
    strlcpy(p->what, lp_mc_type_name(m.type), sizeof p->what);
    int hops = (m.route == 1 || m.route == 0) ? m.path_count : 0;
    lora_node_t *n = NULL, nc;
    if (m.type == LP_MC_ADVERT) {
        lp_mc_advert_t a;
        if (lp_mc_advert(m.payload, m.payload_len, &a)) {
            uint32_t id = (uint32_t)a.pubkey[0] << 24 | a.pubkey[1] << 16 | a.pubkey[2] << 8 | a.pubkey[3];
            n = node_get(LP_NET_MC, id, pr, preset);
            node_heard(n, rssi, snr, preset, hops);
            if (a.name[0]) strlcpy(n->name, a.name, sizeof n->name);
            n->role = a.node_type;
            if (a.has_pos) { n->has_pos = true; n->lat = a.lat_e6 / 1e6; n->lon = a.lon_e6 / 1e6; }
            p->from = id;
            snprintf(p->info, sizeof p->info, "%s %s", lp_mc_node_type_name(a.node_type), a.name);
        }
    } else if (m.type == LP_MC_GRP_TXT && m.payload_len > 3 && m.payload[0] == s_mc_pub_hash) {
        uint8_t plain[200];
        size_t pn = lc_mc_decrypt(LP_MC_PUBLIC_KEY, m.payload + 1, m.payload_len - 1, plain, sizeof plain);
        lp_mc_grp_text_t t;
        if (pn && lp_mc_grp_text(plain, pn, &t) && t.txt_type == 0) {
            lora_msg_t *msg = msg_add(LP_NET_MC);
            strlcpy(msg->who, t.sender[0] ? t.sender : "?", sizeof msg->who);
            strlcpy(msg->text, t.text, sizeof msg->text);
            msg->rssi = (int16_t)rssi; msg->hops = (uint8_t)hops;
            snprintf(p->info, sizeof p->info, "%.16s: %.29s", msg->who, t.text);
            strlcpy(p->what, "PUBLIC", sizeof p->what);
        }
    } else if (m.payload_len >= 2 && (m.type == LP_MC_TXT || m.type == LP_MC_REQ || m.type == LP_MC_RESP || m.type == LP_MC_PATH)) {
        snprintf(p->info, sizeof p->info, "%02X > %02X  %u HOP", m.payload[1], m.payload[0], hops);
    }
    if (!p->info[0]) snprintf(p->info, sizeof p->info, "%u BYTES %u HOP", (unsigned)m.payload_len, hops);
    s_st.pkts++;
    lora_pkt_t copy = *p;
    if (n) nc = *n;
    xSemaphoreGive(s_mx);
    report(&copy, pr, n ? &nc : NULL);
}

static void handle_lw(const uint8_t *b, int len, int rssi, float snr, int preset, double freq, uint8_t sf) {
    const lp_preset_t *pr = lp_preset(preset);
    lp_lw_t f;
    if (!lp_lw_parse(b, (size_t)len, &f)) return;
    if (f.mtype == LP_LW_UNCONF_DN || f.mtype == LP_LW_CONF_DN || f.mtype == LP_LW_JOIN_ACC) return;   // uplinks only (normal IQ)
    xSemaphoreTake(s_mx, portMAX_DELAY);
    uint32_t key = lp_fnv1a(b, (size_t)len, 0);
    if (seen(key)) { s_st.dups++; xSemaphoreGive(s_mx); return; }
    lora_pkt_t *p = pkt_add();
    p->net = LP_NET_LW; p->preset = (uint8_t)preset; p->rssi = (int16_t)rssi; p->snr = snr;
    p->freq = freq; p->sf = sf;
    p->len = (uint8_t)len; memcpy(p->raw, b, len < LORA_RAW_MAX ? len : LORA_RAW_MAX);
    strlcpy(p->what, lp_lw_mtype_name(f.mtype), sizeof p->what);
    lora_node_t *n = NULL, nc;
    if (f.mtype == LP_LW_JOIN_REQ) {
        n = node_get(LP_NET_LW, (uint32_t)f.dev_eui, pr, preset);
        snprintf(n->name, sizeof n->name, "EUI %08X%08X", (unsigned)(f.dev_eui >> 32), (unsigned)f.dev_eui);
        snprintf(p->info, sizeof p->info, "DEV %08X%08X", (unsigned)(f.dev_eui >> 32), (unsigned)f.dev_eui);
        p->from = (uint32_t)f.dev_eui;
    } else if (f.mtype == LP_LW_UNCONF_UP || f.mtype == LP_LW_CONF_UP) {
        n = node_get(LP_NET_LW, f.dev_addr, pr, preset);
        if (!n->name[0]) snprintf(n->name, sizeof n->name, "ADDR %08X", (unsigned)f.dev_addr);
        snprintf(p->info, sizeof p->info, "%08X FCNT %u PORT %d", (unsigned)f.dev_addr, f.fcnt, f.fport);
        p->from = f.dev_addr;
    }
    if (n) node_heard(n, rssi, snr, preset, 0);
    s_st.pkts++;
    lora_pkt_t copy = *p;
    if (n) nc = *n;
    xSemaphoreGive(s_mx);
    report(&copy, pr, n ? &nc : NULL);
}

// ---- sending ----
static int chat_preset(int net) {
    int l = s_lock;
    const lp_preset_t *p = lp_preset(l);
    if (p && p->net == net) return l;
    return net == LP_NET_MT ? LP_P_MT_LONGFAST : LP_P_MC_NARROW;
}
static bool tune(int preset);
static bool send_mt_packet(int preset, int port, const uint8_t *payload, size_t plen) {
    uint8_t data[240], pkt[256];
    size_t dn = lp_mt_build_data(data, sizeof data, port, payload, plen);
    if (!dn || dn + LP_MT_HDR > sizeof pkt) return false;
    lp_mt_hdr_t h = { .dest = 0xFFFFFFFF, .from = s_st.node_num, .id = esp_random() | 1, .hop_limit = 3, .hop_start = 3,
                      .chan = s_mt_hash[preset], .relay = (uint8_t)s_st.node_num };
    lp_mt_header_write(pkt, &h);
    uint8_t iv[16];
    lp_mt_nonce(h.id, h.from, iv);
    memcpy(pkt + LP_MT_HDR, data, dn);
    lc_aes_ctr(LP_MT_DEFAULT_KEY, 16, iv, pkt + LP_MT_HDR, dn);
    xSemaphoreTake(s_mx, portMAX_DELAY); seen(h.from ^ h.id ^ 0x4D540000); xSemaphoreGive(s_mx);
    const lp_preset_t *pr = lp_preset(preset);
    return sx_tx(pkt, LP_MT_HDR + dn, TX_POWER_DBM, lp_airtime_ms(pr, LP_MT_HDR + dn) + 1000);
}
static void announce_mt(int preset) {
    uint8_t user[96];
    size_t un = lp_mt_build_user(user, sizeof user, s_st.node_num, s_st.name, s_st.short_name, LP_MT_HW_T_DECK);
    if (un && send_mt_packet(preset, LP_PORT_NODEINFO, user, un)) s_st.tx++;
    s_mt_announced_us = esp_timer_get_time();
}
static void do_send(const txreq_t *r) {
    int preset = chat_preset(r->net);
    tune(preset);
    bool ok = false;
    if (r->net == LP_NET_MT) {
        if (!s_mt_announced_us || esp_timer_get_time() - s_mt_announced_us > NODEINFO_EVERY_S * 1000000LL) {
            announce_mt(preset);                         // let others see our name first
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        ok = send_mt_packet(preset, LP_PORT_TEXT, (const uint8_t *)r->text, strlen(r->text));
    } else {
        uint8_t plain[200], blob[220], pkt[256];
        uint32_t ts = unix_now();
        if (!ts) ts = uptime_s();
        size_t pn = lp_mc_grp_plain(plain, sizeof plain, ts, s_st.name, r->text);
        size_t bn = pn ? lc_mc_encrypt(LP_MC_PUBLIC_KEY, plain, pn, blob, sizeof blob) : 0;
        size_t n = bn ? lp_mc_build_grp(pkt, sizeof pkt, s_mc_pub_hash, blob, bn) : 0;
        if (n) {
            lp_mc_pkt_t m;
            if (lp_mc_parse(pkt, n, &m)) {
                uint32_t key = lp_fnv1a(&m.type, 1, 0);
                key = lp_fnv1a(m.payload, m.payload_len, key);
                xSemaphoreTake(s_mx, portMAX_DELAY); seen(key); xSemaphoreGive(s_mx);   // don't log our own repeats
            }
            ok = sx_tx(pkt, n, TX_POWER_DBM, lp_airtime_ms(lp_preset(preset), n) + 1000);
        }
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    lora_msg_t *m = msg_add(r->net);
    m->mine = true; m->sent = ok;
    strlcpy(m->who, s_st.name, sizeof m->who);
    strlcpy(m->text, r->text, sizeof m->text);
    if (ok) s_st.tx++;
    xSemaphoreGive(s_mx);
    ESP_LOGI(TAG, "%s message %s", r->net == LP_NET_MT ? "Meshtastic" : "MeshCore", ok ? "sent" : "NOT sent");
    sx_rx();
}

// ---- radio task ----
static int s_tuned = -1;
static bool tune(int preset) {
    const lp_preset_t *p = lp_preset(preset);
    if (!p) return false;
    if (preset == s_tuned && p->net != LP_NET_LW) return true;
    if (!sx_config(p->freq, p->bw, p->sf, p->cr, p->sync, p->preamble)) return false;
    s_tuned = preset;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_st.preset = preset; s_st.freq = p->freq; s_st.sf = p->sf;
    xSemaphoreGive(s_mx);
    sx_rx();
    return true;
}
static void sweep_pass(void) {
    const lp_preset_t *p = lp_preset(LP_P_SWEEP);
    sx_config(p->freq, p->bw, p->sf, p->cr, p->sync, p->preamble);
    s_tuned = LP_P_SWEEP;
    for (int i = 0; i < LP_SWEEP_BINS; i++) {
        sx_standby();
        sx_set_freq(LP_SWEEP_LO + LP_SWEEP_STEP / 2 + i * LP_SWEEP_STEP);
        sx_rx();
        vTaskDelay(1);
        int best = -200;
        for (int k = 0; k < 4; k++) { int r = sx_rssi_inst(); if (r > best) best = r; esp_rom_delay_us(300); }
        xSemaphoreTake(s_mx, portMAX_DELAY);
        int old = s_spec[i] == -128 ? -200 : s_spec[i] - 1;   // peak hold that sinks 1 dB a pass
        int v = best > old ? best : old;
        s_spec[i] = (int8_t)(v < -127 ? -127 : v > 0 ? 0 : v);
        xSemaphoreGive(s_mx);
    }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    s_st.preset = LP_P_SWEEP; s_st.freq = LP_SWEEP_LO; s_st.sf = 0;
    xSemaphoreGive(s_mx);
}

// The preset the radio should be on now.
static int s_survey_i;
static int64_t s_slot_end_us;
static int wanted(int64_t now) {
    if (s_sweep_view) return LP_P_SWEEP;
    if (s_chat >= 0) return chat_preset(s_chat);
    if (s_lock >= 0) return s_lock;
    if (!s_survey) return LP_DUAL;
    if (now >= s_slot_end_us) {
        s_survey_i = (s_survey_i + 1) % SURVEY_N;
        s_slot_end_us = now + SURVEY[s_survey_i].dwell_s * 1000000LL;
    }
    return SURVEY[s_survey_i].preset;
}

// A packet (n > 0), a bad one (n < 0) or nothing (0) from the radio, on `preset`.
static void got(const uint8_t *buf, int n, int rssi, float snr, int preset, double lw_freq, uint8_t lw_sf) {
    if (n == 0) return;
    rssi = antenna_rssi(rssi);
    xSemaphoreTake(s_mx, portMAX_DELAY);
    if (n < 0) s_st.crc_err++;
    else { s_st.last_rssi = rssi; s_st.last_snr = snr; }
    xSemaphoreGive(s_mx);
    if (n < 0) return;
    const lp_preset_t *p = lp_preset(preset);
    if (!p) return;
    if (p->net == LP_NET_MT) handle_mt(buf, n, rssi, snr, preset);
    else if (p->net == LP_NET_MC) handle_mc(buf, n, rssi, snr, preset);
    else if (p->net == LP_NET_LW) handle_lw(buf, n, rssi, snr, preset, lw_freq, lw_sf);
}

// One turn of dual listening: wait at the MeshCore home, then (unless a packet is arriving there)
// a channel activity check on the Meshtastic preset.
static int64_t s_mc_stay_until;
static void dual_step(uint8_t *buf, size_t cap) {
    int home = s_dual_swap ? s_dual_mt : s_dual_mc, visit = s_dual_swap ? s_dual_mc : s_dual_mt;
    if (s_tuned != home) tune(home);
    int rssi = 0; float snr = 0;
    int n = sx_wait_rx(buf, cap, &rssi, &snr, pdMS_TO_TICKS(DUAL_HOME_MS));
    if (n) { got(buf, n, rssi, snr, home, 0, 0); return; }
    int64_t now = esp_timer_get_time();
    if (sx_arriving()) s_mc_stay_until = now + DUAL_STAY_MS * 1000LL;
    if (now < s_mc_stay_until) return;
    const lp_preset_t *vp = lp_preset(visit);
    if (!vp || !sx_config(vp->freq, vp->bw, vp->sf, vp->cr, vp->sync, vp->preamble)) return;
    s_tuned = visit;
    s_cad_n++;
    if (sx_cad(DUAL_CAD_RX_MS) == 1) {
        s_cad_hit++;
        n = sx_wait_rx(buf, cap, &rssi, &snr, pdMS_TO_TICKS(lp_airtime_ms(vp, 255) + DUAL_CAD_RX_MS));
        if (n > 0) s_cad_pkt++;
        else {                                       // why not: what the chip saw after the hit
            uint16_t q = sx_last_irq();
            if (q & 0x200) s_cad_to++;
            if (q & 0x004) s_cad_pre++;
            if (q & 0x010) s_cad_hdr++;
            if (n < 0) s_cad_bad++;
        }
        got(buf, n, rssi, snr, visit, 0, 0);
    }
    s_tuned = -1; // back home next turn
}

static void dual_save(void) {
    nvs_handle_t h;
    if (nvs_open("lora", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_u8(h, "dmc", (uint8_t)s_dual_mc); nvs_set_u8(h, "dmt", (uint8_t)s_dual_mt); nvs_set_u8(h, "survey", s_survey ? 1 : 0);
    nvs_commit(h); nvs_close(h);
}
static void dual_load(void) {
    nvs_handle_t h; uint8_t v;
    if (nvs_open("lora", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_u8(h, "dmc", &v) == ESP_OK && lp_preset(v) && lp_preset(v)->net == LP_NET_MC) s_dual_mc = v;
    if (nvs_get_u8(h, "dmt", &v) == ESP_OK && lp_preset(v) && lp_preset(v)->net == LP_NET_MT) s_dual_mt = v;
    if (nvs_get_u8(h, "survey", &v) == ESP_OK) s_survey = v != 0;
    nvs_close(h);
}

static void lora_task(void *arg) {
    (void)arg;
    static uint8_t buf[256];
    int lw_step = 0;
    int64_t lw_next = 0;
    double lw_freq = 0; uint8_t lw_sf = 7;
    s_survey_i = -1; s_slot_end_us = 0;
    for (;;) {
        txreq_t req;
        if (xQueueReceive(s_txq, &req, 0) == pdTRUE) { do_send(&req); s_tuned = -1; continue; }
        int64_t now = esp_timer_get_time();
        int want = wanted(now);
        if (want == LP_P_SWEEP) { sweep_pass(); continue; }
        if (s_cadpoll >= 0) {
            const lp_preset_t *cp = lp_preset(s_cadpoll);
            if (now > s_cadpoll_until || !cp) { s_cadpoll = -1; s_tuned = -1; continue; }
            if (s_tuned != s_cadpoll) { sx_config(cp->freq, cp->bw, cp->sf, cp->cr, cp->sync, cp->preamble); s_tuned = s_cadpoll; }
            s_cad_n++;
            int d = sx_cad(DUAL_CAD_RX_MS);
            if (d == 1) {
                s_cad_hit++;
                int rssi = 0; float snr = 0;
                int n = sx_wait_rx(buf, sizeof buf, &rssi, &snr, pdMS_TO_TICKS(lp_airtime_ms(cp, 255) + DUAL_CAD_RX_MS));
                if (n > 0) s_cad_pkt++;
                else { uint16_t q = sx_last_irq(); if (q & 0x200) s_cad_to++; if (q & 0x004) s_cad_pre++; if (q & 0x010) s_cad_hdr++; if (n < 0) s_cad_bad++; }
                got(buf, n, rssi, snr, s_cadpoll, 0, 0);
            }
            continue;
        }
        if (want == LP_DUAL) { dual_step(buf, sizeof buf); continue; }
        if (want == LP_P_LORAWAN) {
            if (s_tuned != LP_P_LORAWAN || now >= lw_next) {          // hop channel and spreading factor
                const lp_preset_t *p = lp_preset(LP_P_LORAWAN);
                lw_freq = lp_lw_channel(lw_step % LP_LW_CHANNELS);
                lw_sf = (uint8_t)(7 + (lw_step / LP_LW_CHANNELS) % 4);
                lw_step++;
                sx_config(lw_freq, p->bw, lw_sf, p->cr, p->sync, p->preamble);
                sx_rx();
                s_tuned = LP_P_LORAWAN;
                lw_next = now + LW_HOP_MS * 1000LL;
                xSemaphoreTake(s_mx, portMAX_DELAY);
                s_st.preset = LP_P_LORAWAN; s_st.freq = lw_freq; s_st.sf = lw_sf;
                xSemaphoreGive(s_mx);
            }
        } else if (want != s_tuned) tune(want);
        if (s_chat == LP_NET_MT && s_mt_announced_us && now - s_mt_announced_us > NODEINFO_EVERY_S * 1000000LL) {
            announce_mt(s_tuned); sx_rx();
        }
        int rssi = 0; float snr = 0;
        int n = sx_wait_rx(buf, sizeof buf, &rssi, &snr, pdMS_TO_TICKS(100));
        got(buf, n, rssi, snr, s_tuned, lw_freq, lw_sf);
    }
}

bool lora_start(const lora_hooks_t *hooks, const uint8_t mac[6]) {
    s_h = *hooks;
    lp_presets_init();
    s_mx = xSemaphoreCreateMutex();
    s_nodes = big_calloc(MAX_NODES, sizeof *s_nodes);
    s_pkts = big_calloc(MAX_PKTS, sizeof *s_pkts);
    s_msgs[0] = big_calloc(MAX_MSGS, sizeof(lora_msg_t));
    s_msgs[1] = big_calloc(MAX_MSGS, sizeof(lora_msg_t));
    s_txq = xQueueCreate(4, sizeof(txreq_t));
    if (!s_mx || !s_nodes || !s_pkts || !s_msgs[0] || !s_msgs[1] || !s_txq) { ESP_LOGE(TAG, "no memory"); return false; }
    memset(s_spec, -128, sizeof s_spec);
    static const char *const MT_NAMES[] = { "LongFast", "MediumFast", "MediumSlow", "ShortFast", "LongMod" };
    for (int i = LP_P_MT_LONGFAST; i <= LP_P_MT_LONGMOD; i++) s_mt_hash[i] = lp_mt_chan_hash(MT_NAMES[i], LP_MT_DEFAULT_KEY, 16);
    s_mc_pub_hash = lc_mc_chan_hash(LP_MC_PUBLIC_KEY);
    s_st.node_num = (uint32_t)mac[2] << 24 | mac[3] << 16 | mac[4] << 8 | mac[5];
    snprintf(s_st.short_name, sizeof s_st.short_name, "%02X%02X", mac[4], mac[5]);
    snprintf(s_st.name, sizeof s_st.name, "Sigil-%02X%02X", mac[4], mac[5]);
    s_st.preset = -1; s_st.lock = -1; s_st.chat = -1;
#ifndef SIGIL_LORA_TCXO_MV
#define SIGIL_LORA_TCXO_MV 1800                      // T-Deck; the Wio Tracker L2's is 3.0 V
#endif
#ifdef SIGIL_LORA_SCLK
    // The radio's own SPI bus (Wio Tracker L2: 4/5/6 on SPI3); SPI2 is the screen's.
#if SOC_SPI_PERIPH_NUM < 3
#error "lorabus= needs a chip with a third SPI host (ESP32, ESP32-S3)"
#endif
    const int host = SPI3_HOST;
    spi_bus_config_t bus = { .mosi_io_num = SIGIL_LORA_MOSI, .miso_io_num = SIGIL_LORA_MISO, .sclk_io_num = SIGIL_LORA_SCLK,
                             .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = 1024 };
    if (spi_bus_initialize(SPI3_HOST, &bus, SPI_DMA_CH_AUTO) != ESP_OK) { ESP_LOGW(TAG, "LoRa SPI bus failed"); return false; }
#else
    const int host = SPI2_HOST;
#endif
    sx_pins_t pins = { .host = host, .cs = SIGIL_LORA_CS, .busy = SIGIL_LORA_BUSY, .rst = SIGIL_LORA_RST, .dio1 = SIGIL_LORA_DIO1,
                       .tcxo_v = SIGIL_LORA_TCXO_MV / 1000.0f };
    if (!sx_init(&pins)) { ESP_LOGW(TAG, "no LoRa radio"); return false; }
    strlcpy(s_st.chip, sx_chip_name(), sizeof s_st.chip);
    s_st.present = true;
    dual_load();
    s_present = true;
    xTaskCreate(lora_task, "lora", 6144, NULL, 4, NULL);
    ESP_LOGI(TAG, "up: %s, Meshtastic node !%08x \"%s\"", s_st.chip, (unsigned)s_st.node_num, s_st.name);
    return true;
}

bool lora_present(void) { return s_present; }
void lora_status(lora_status_t *s) {
    if (!s_mx) { memset(s, 0, sizeof *s); s->preset = -1; s->lock = -1; s->chat = -1; return; }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    *s = s_st;
    s->nodes = (unsigned)s_node_n;
    xSemaphoreGive(s_mx);
    s->lock = s_lock; s->chat = s_chat; s->sweep_view = s_sweep_view;
    s->mt_chat_preset = chat_preset(LP_NET_MT); s->mc_chat_preset = chat_preset(LP_NET_MC);
}
// Node i in order of most recently heard.
int lora_node_count(void) { return s_present ? s_node_n : 0; }
bool lora_node_at(int i, lora_node_t *out) {
    if (!s_present || i < 0) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool ok = false;
    if (i < s_node_n) {
        // selection by rank: pick the i-th largest last_s (ties by index), O(n) per rank step
        static uint8_t order[MAX_NODES];
        int n = s_node_n;
        for (int k = 0; k < n; k++) order[k] = (uint8_t)k;
        for (int a = 1; a < n; a++) {                    // insertion sort, newest first
            uint8_t v = order[a]; int b = a - 1;
            while (b >= 0 && s_nodes[order[b]].last_s < s_nodes[v].last_s) { order[b + 1] = order[b]; b--; }
            order[b + 1] = v;
        }
        *out = s_nodes[order[i]];
        ok = true;
    }
    xSemaphoreGive(s_mx);
    return ok;
}
bool lora_node_find(uint8_t net, uint32_t id, lora_node_t *out) {
    if (!s_present) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool ok = false;
    for (int i = 0; i < s_node_n && !ok; i++) if (s_nodes[i].net == net && s_nodes[i].id == id) { *out = s_nodes[i]; ok = true; }
    xSemaphoreGive(s_mx);
    return ok;
}
int lora_pkt_count(void) { return s_present ? s_pkt_n : 0; }
bool lora_pkt_at(int i, lora_pkt_t *out) {
    if (!s_present || i < 0) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool ok = i < s_pkt_n;
    if (ok) *out = s_pkts[(s_pkt_head - 1 - i + MAX_PKTS) % MAX_PKTS];
    xSemaphoreGive(s_mx);
    return ok;
}
int lora_msg_count(int net) { return s_present && (net == 0 || net == 1) ? s_msg_n[net] : 0; }
bool lora_msg_at(int net, int i, lora_msg_t *out) {
    if (!s_present || (net != 0 && net != 1) || i < 0) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool ok = i < s_msg_n[net];
    if (ok) *out = s_msgs[net][(s_msg_head[net] - 1 - i + MAX_MSGS) % MAX_MSGS];
    xSemaphoreGive(s_mx);
    return ok;
}
void lora_spectrum(int8_t out[LP_SWEEP_BINS]) {
    if (!s_present) { memset(out, -128, LP_SWEEP_BINS); return; }
    xSemaphoreTake(s_mx, portMAX_DELAY);
    memcpy(out, s_spec, LP_SWEEP_BINS);
    xSemaphoreGive(s_mx);
}
void lora_set_lock(int preset) { s_lock = lp_preset(preset) ? preset : -1; }
void lora_set_chat(int net) { s_chat = (net == LP_NET_MT || net == LP_NET_MC) ? net : -1; }
void lora_set_sweep_view(bool on) { s_sweep_view = on; }
bool lora_send(int net, const char *text) {
    if (!s_present || (net != LP_NET_MT && net != LP_NET_MC) || !text || !*text) return false;
    txreq_t r = { .net = net };
    strlcpy(r.text, text, sizeof r.text);
    return xQueueSend(s_txq, &r, 0) == pdTRUE;
}

// ---- serial commands ----
static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    int k = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (k > 0 && k < (int)sizeof line && s_h.emit) s_h.emit(line, k);
}
static int preset_by_name(const char *s) {
    for (int i = 0; i < LP_P_COUNT; i++) if (!strcasecmp(s, lp_preset(i)->name)) return i;
    return -2;
}
// lora                      status
// lora nodes                node list
// lora lock <preset>|survey hold the radio on one preset, or go back to surveying
// lora send mt|mc <text>    send on the public channel
void lora_command(const char *a) {
    while (*a == ' ') a++;
    if (!s_present) { say("@SIGIL {\"t\":\"lora\",\"present\":false}\n"); return; }
    lora_status_t s;
    lora_status(&s);
    unsigned pre, hdr;
    sx_counts(&pre, &hdr);
    if (!*a) {
        const lp_preset_t *p = lp_preset(s.preset);
        say("@SIGIL {\"t\":\"lorastat\",\"chip\":\"%s\",\"node\":\"!%08x\",\"name\":\"%s\",\"on\":\"%s\",\"freq\":%.3f,\"sf\":%u,"
            "\"lock\":\"%s\",\"dual\":[\"%s\",\"%s\"],\"cad\":%u,\"cad_hits\":%u,\"cad_pkts\":%u,\"cad_miss\":[%u,%u,%u,%u],"
            "\"chat\":%d,\"preambles\":%u,\"headers\":%u,\"pkts\":%u,\"crc_err\":%u,\"dups\":%u,\"nodes\":%u,\"mt_msgs\":%u,\"mc_msgs\":%u,\"tx\":%u,\"last_rssi\":%d}\n",
            s.chip, (unsigned)s.node_num, s.name, p ? p->name : "-", s.freq, s.sf, s.lock >= 0 ? lp_preset(s.lock)->name : s_survey ? "survey" : "dual",
            lp_preset(s_dual_mc)->name, lp_preset(s_dual_mt)->name, s_cad_n, s_cad_hit, s_cad_pkt, s_cad_to, s_cad_pre, s_cad_hdr, s_cad_bad,
            s.chat, pre, hdr, s.pkts, s.crc_err, s.dups, s.nodes, s.msgs[0], s.msgs[1], s.tx, s.last_rssi);
        return;
    }
    if (!strcmp(a, "nodes")) {
        lora_node_t n;
        for (int i = 0; lora_node_at(i, &n); i++) {
            char name[80];
            json_str(name, sizeof name, n.name);
            char pos[64] = "";
            if (n.has_pos) snprintf(pos, sizeof pos, ",\"lat\":%.6f,\"lon\":%.6f", n.lat, n.lon);
            say("@SIGIL {\"t\":\"loranode\",\"net\":%u,\"id\":\"%08x\",\"name\":\"%s\",\"rssi\":%d,\"snr\":%.2f,\"hops\":%u,\"pkts\":%u,\"age\":%u,\"pos\":%s%s}\n",
                n.net, (unsigned)n.id, name, n.rssi, n.snr, n.hops, n.pkts, (unsigned)(uptime_s() - n.last_s), n.has_pos ? "true" : "false", pos);
        }
        return;
    }
    if (!strcmp(a, "spec")) {                            // the sweep's peak-held levels, dBm per 250 kHz from 902
        int8_t sp[LP_SWEEP_BINS];
        lora_spectrum(sp);
        char line[LP_SWEEP_BINS * 5 + 64];
        int k = snprintf(line, sizeof line, "@SIGIL {\"t\":\"loraspec\",\"from\":902.0,\"step\":0.25,\"dbm\":[");
        for (int i = 0; i < LP_SWEEP_BINS; i++) k += snprintf(line + k, sizeof line - k, "%s%d", i ? "," : "", sp[i]);
        k += snprintf(line + k, sizeof line - k, "]}\n");
        if (s_h.emit) s_h.emit(line, k);
        return;
    }
    if (!strncmp(a, "lock ", 5)) {
        bool dual = !strcmp(a + 5, "dual"), survey = !strcmp(a + 5, "survey");
        int p = dual || survey ? -1 : preset_by_name(a + 5);
        if (p == -2) { say("@SIGIL {\"t\":\"lora\",\"error\":\"unknown preset\"}\n"); return; }
        if (dual || survey) { s_survey = survey; dual_save(); }
        lora_set_lock(p);
        say("@SIGIL {\"t\":\"lora\",\"lock\":\"%s\"}\n", p >= 0 ? lp_preset(p)->name : s_survey ? "survey" : "dual");
        return;
    }
    if (!strncmp(a, "cadpoll ", 8)) {    // test: "lora cadpoll <preset> <seconds>"
        char nm[16] = { 0 }; int secs = 60;
        sscanf(a + 8, "%15s %d", nm, &secs);
        int p = preset_by_name(nm);
        if (p < 0) { say("@SIGIL {\"t\":\"lora\",\"error\":\"unknown preset\"}\n"); return; }
        s_cad_n = s_cad_hit = s_cad_pkt = s_cad_to = s_cad_pre = s_cad_hdr = s_cad_bad = 0;
        s_cadpoll_until = esp_timer_get_time() + secs * 1000000LL; s_tuned = -1; s_cadpoll = p;
        say("@SIGIL {\"t\":\"lora\",\"cadpoll\":\"%s\",\"secs\":%d}\n", lp_preset(p)->name, secs);
        return;
    }
    if (!strncmp(a, "cadmode ", 8)) { sx_cad_mode(!strcmp(a + 8, "chip")); say("@SIGIL {\"t\":\"lora\",\"cadmode\":\"%s\"}\n", !strcmp(a + 8, "chip") ? "chip" : "manual"); return; }
    if (!strcmp(a, "dual swap")) {       // test only, not saved
        s_dual_swap = !s_dual_swap; s_cad_n = s_cad_hit = s_cad_pkt = s_cad_to = s_cad_pre = s_cad_hdr = s_cad_bad = 0; s_tuned = -1;
        say("@SIGIL {\"t\":\"lora\",\"dual_swap\":%s}\n", s_dual_swap ? "true" : "false");
        return;
    }
    // "lora dual <MeshCore preset> <Meshtastic preset>": what dual listening pairs (saved).
    if (!strncmp(a, "dual ", 5)) {
        char mc[16] = { 0 }, mt[16] = { 0 };
        sscanf(a + 5, "%15s %15s", mc, mt);
        int pc = preset_by_name(mc), pt = mt[0] ? preset_by_name(mt) : s_dual_mt;
        if (pc < 0 || lp_preset(pc)->net != LP_NET_MC || pt < 0 || lp_preset(pt)->net != LP_NET_MT) {
            say("@SIGIL {\"t\":\"lora\",\"error\":\"lora dual <meshcore preset> [meshtastic preset]\"}\n"); return;
        }
        s_dual_mc = pc; s_dual_mt = pt; s_tuned = -1; dual_save();
        say("@SIGIL {\"t\":\"lora\",\"dual\":[\"%s\",\"%s\"]}\n", lp_preset(pc)->name, lp_preset(pt)->name);
        return;
    }
    // Diagnostics: the average receive level where the radio listens now (not peak-held like the
    // sweep), and the front end's receive LNA.
    if (!strcmp(a, "rssi")) {
        int mn = 0, mx = -200; long sum = 0; const int N = 200;
        for (int i = 0; i < N; i++) { int r = sx_rssi_inst(); sum += r; if (r < mn) mn = r; if (r > mx) mx = r; vTaskDelay(pdMS_TO_TICKS(5)); }
        say("@SIGIL {\"t\":\"lorarssi\",\"freq\":%.3f,\"avg\":%d,\"min\":%d,\"max\":%d,\"chip_avg\":%ld,\"fem\":\"%s\",\"lna\":%s}\n", s.freq, antenna_rssi((int)(sum / N)), antenna_rssi(mn), antenna_rssi(mx), sum / N, sx_fem_name(), sx_fem_lna(-1) ? "true" : "false");
        return;
    }
    if (!strncmp(a, "lna ", 4)) {
        sx_fem_lna(!strcmp(a + 4, "on") ? 1 : 0);
        say("@SIGIL {\"t\":\"lora\",\"lna\":%s}\n", sx_fem_lna(-1) ? "true" : "false");
        return;
    }
    if (!strncmp(a, "send ", 5)) {
        const char *r = a + 5;
        int net = !strncmp(r, "mt ", 3) ? LP_NET_MT : !strncmp(r, "mc ", 3) ? LP_NET_MC : -1;
        if (net < 0) { say("@SIGIL {\"t\":\"lora\",\"error\":\"lora send mt|mc <text>\"}\n"); return; }
        bool ok = lora_send(net, r + 3);
        say("@SIGIL {\"t\":\"lora\",\"queued\":%s}\n", ok ? "true" : "false");
        return;
    }
    say("@SIGIL {\"t\":\"lora\",\"error\":\"lora | lora nodes | lora lock <preset>|dual|survey | lora dual <mc> [mt] | lora send mt|mc <text> | lora rssi | lora lna on|off\"}\n");
}
#endif
