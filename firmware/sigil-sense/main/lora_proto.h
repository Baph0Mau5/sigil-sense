// LoRa packet codecs for the T-Deck's SX1262: Meshtastic, MeshCore and LoRaWAN, plus the
// US915 radio presets Sigil listens on. Pure C with no ESP-IDF dependencies, so it is tested
// on the PC (test/test_firmware.c). The encryption itself is in lora_crypto.c.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ---- radio presets ----
enum { LP_NET_MT, LP_NET_MC, LP_NET_LW, LP_NET_SWEEP, LP_NET_COUNT };   // Meshtastic, MeshCore, LoRaWAN, RSSI sweep
typedef struct {
    const char *name;       // shown on screen, e.g. "LONGFAST"
    uint8_t net;            // LP_NET_*
    double freq;            // MHz (LoRaWAN: first channel of the hop set; sweep: start)
    float bw;               // kHz
    uint8_t sf, cr;         // spreading factor, coding rate denominator (5 = 4/5)
    uint8_t sync;           // LoRa sync word (0x2B Meshtastic, 0x12 MeshCore, 0x34 LoRaWAN public)
    uint16_t preamble;      // symbols
} lp_preset_t;
// The US915 table. Meshtastic frequencies are the presets' default slots (computed at start-up
// the way the Meshtastic firmware picks them), so call lp_presets_init() once first.
enum {
    LP_P_MT_LONGFAST, LP_P_MT_MEDFAST, LP_P_MT_MEDSLOW, LP_P_MT_SHORTFAST, LP_P_MT_LONGMOD,
    LP_P_MC_NARROW, LP_P_MC_SOCAL, LP_P_LORAWAN, LP_P_SWEEP, LP_P_COUNT
};
void lp_presets_init(void);
const lp_preset_t *lp_preset(int i);
// Meshtastic's default slot: djb2 hash of the preset's display name, modulo the number of
// bw-wide slots between f_lo and f_hi. Returns the centre frequency in MHz.
double lp_mt_slot_freq(const char *display_name, double f_lo, double f_hi, double bw_khz);
// LoRaWAN US915 sub-band 2 uplink channel i (0..7): 903.9 + 0.2 i MHz, 125 kHz.
double lp_lw_channel(int i);
#define LP_LW_CHANNELS 8
// Sweep bins: 250 kHz wide from 902.0 to 928.0 MHz.
#define LP_SWEEP_LO 902.0
#define LP_SWEEP_STEP 0.25
#define LP_SWEEP_BINS 104

// SX126x register values for a sync word (0x12 -> 0x14 0x24) and helpers.
void lp_sync_regs(uint8_t sync, uint8_t out[2]);
int lp_bw_code(float bw_khz);           // SX126x bandwidth code, -1 if not supported
bool lp_ldro(uint8_t sf, float bw_khz); // low data-rate optimise needed (symbol > 16 ms)
// Time on air in ms for a payload of n bytes (explicit header, CRC on).
unsigned lp_airtime_ms(const lp_preset_t *p, size_t n);

// ---- Meshtastic ----
#define LP_MT_HDR 16
typedef struct {
    uint32_t dest, from, id;
    uint8_t flags, chan, next_hop, relay;
    uint8_t hop_limit, hop_start;           // from flags
    bool want_ack, via_mqtt;
} lp_mt_hdr_t;
bool lp_mt_header(const uint8_t *p, size_t n, lp_mt_hdr_t *h);
void lp_mt_header_write(uint8_t out[LP_MT_HDR], const lp_mt_hdr_t *h);
void lp_mt_nonce(uint32_t id, uint32_t from, uint8_t iv[16]);
// Channel hash: XOR of the name's bytes XOR the key's bytes ("LongFast" + default key = 0x08).
uint8_t lp_mt_chan_hash(const char *name, const uint8_t *key, size_t keylen);
extern const uint8_t LP_MT_DEFAULT_KEY[16];   // the published default PSK ("AQ==")
enum { LP_PORT_TEXT = 1, LP_PORT_REMOTE_HW = 2, LP_PORT_POSITION = 3, LP_PORT_NODEINFO = 4, LP_PORT_ROUTING = 5,
       LP_PORT_ADMIN = 6, LP_PORT_WAYPOINT = 8, LP_PORT_DETECTION = 10, LP_PORT_ALERT = 11, LP_PORT_PAX = 34,
       LP_PORT_STORE_FWD = 65, LP_PORT_RANGE_TEST = 66, LP_PORT_TELEMETRY = 67, LP_PORT_TRACEROUTE = 70,
       LP_PORT_NEIGHBOR = 71, LP_PORT_MAP_REPORT = 73 };
const char *lp_mt_port_name(int port);   // "TEXT", "POSITION", ... or "PORT"
// Decoded Data message: portnum and payload (points into the input).
typedef struct { int port; const uint8_t *payload; size_t len; uint32_t request_id, reply_id; } lp_mt_data_t;
bool lp_mt_data(const uint8_t *p, size_t n, lp_mt_data_t *d);
typedef struct { char id[12], long_name[40], short_name[8]; int hw_model, role; } lp_mt_user_t;
bool lp_mt_user(const uint8_t *p, size_t n, lp_mt_user_t *u);
typedef struct { int32_t lat_i, lon_i, alt; bool has_pos, has_alt; uint32_t time; } lp_mt_pos_t;
bool lp_mt_position(const uint8_t *p, size_t n, lp_mt_pos_t *pos);
typedef struct { int battery; float voltage; bool has_battery; } lp_mt_telem_t;
bool lp_mt_telemetry(const uint8_t *p, size_t n, lp_mt_telem_t *t);
const char *lp_mt_hw_name(int hw);       // "T-DECK", "RAK4631", ... or "" if unknown
const char *lp_mt_role_name(int role);   // "CLIENT", "ROUTER", ...
// Builders: return the length written, 0 if it would not fit.
size_t lp_mt_build_data(uint8_t *out, size_t cap, int port, const uint8_t *payload, size_t len);
size_t lp_mt_build_user(uint8_t *out, size_t cap, uint32_t node, const char *long_name, const char *short_name, int hw_model);
#define LP_MT_HW_T_DECK 50

// ---- MeshCore ----
enum { LP_MC_REQ, LP_MC_RESP, LP_MC_TXT, LP_MC_ACK, LP_MC_ADVERT, LP_MC_GRP_TXT, LP_MC_GRP_DATA,
       LP_MC_ANON_REQ, LP_MC_PATH, LP_MC_TRACE, LP_MC_MULTI, LP_MC_CONTROL, LP_MC_RAW = 15 };
typedef struct {
    uint8_t route, type, ver;               // route: 0 transport flood, 1 flood, 2 direct, 3 transport direct
    uint8_t path_count, hash_size;          // repeaters on the path so far, bytes per path entry
    const uint8_t *path, *payload;
    size_t payload_len;
} lp_mc_pkt_t;
bool lp_mc_parse(const uint8_t *p, size_t n, lp_mc_pkt_t *m);
const char *lp_mc_type_name(int type);    // "ADVERT", "GRP TXT", ...
typedef struct {
    const uint8_t *pubkey;                  // 32 bytes
    uint32_t timestamp;
    uint8_t node_type;                      // 1 chat, 2 repeater, 3 room, 4 sensor
    bool has_pos;
    int32_t lat_e6, lon_e6;
    char name[33];
} lp_mc_advert_t;
bool lp_mc_advert(const uint8_t *payload, size_t n, lp_mc_advert_t *a);
const char *lp_mc_node_type_name(int t);   // "CHAT", "REPEATER", "ROOM", "SENSOR"
extern const uint8_t LP_MC_PUBLIC_KEY[16];   // the Public channel's published secret
// Group text plaintext: timestamp, flags (text type << 2 | attempt), "sender: message".
typedef struct { uint32_t timestamp; uint8_t txt_type; char sender[33]; char text[200]; } lp_mc_grp_text_t;
bool lp_mc_grp_text(const uint8_t *plain, size_t n, lp_mc_grp_text_t *t);
// Whole group-text packet (flood, no path) around an already encrypted blob (MAC + ciphertext).
size_t lp_mc_build_grp(uint8_t *out, size_t cap, uint8_t chan_hash, const uint8_t *blob, size_t len);
// Plaintext for a group text: timestamp, flags 0, "sender: text". Returns its length.
size_t lp_mc_grp_plain(uint8_t *out, size_t cap, uint32_t ts, const char *sender, const char *text);

// ---- LoRaWAN (uplinks are only partly readable: everything after the header is encrypted) ----
enum { LP_LW_JOIN_REQ, LP_LW_JOIN_ACC, LP_LW_UNCONF_UP, LP_LW_UNCONF_DN, LP_LW_CONF_UP, LP_LW_CONF_DN, LP_LW_REJOIN, LP_LW_PROPRIETARY };
typedef struct {
    uint8_t mtype;
    uint32_t dev_addr; uint16_t fcnt; int fport;     // data frames (fport -1 when absent)
    uint64_t join_eui, dev_eui; uint16_t dev_nonce;  // join requests
} lp_lw_t;
bool lp_lw_parse(const uint8_t *p, size_t n, lp_lw_t *f);
const char *lp_lw_mtype_name(int t);

// ---- helpers ----
// Copies UTF-8 text as printable ASCII: each multi-byte character becomes one '?'.
void lp_ascii(char *out, size_t cap, const uint8_t *in, size_t n);
// Seconds since 1970 for a UTC date and time.
int64_t lp_unix(int y, int mo, int d, int h, int mi, int s);
// Distance in metres between two points (degrees).
double lp_dist_m(double lat1, double lon1, double lat2, double lon2);
// FNV-1a over bytes, for spotting repeats of the same packet.
uint32_t lp_fnv1a(const uint8_t *p, size_t n, uint32_t h);
