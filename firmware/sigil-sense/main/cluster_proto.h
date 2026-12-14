// sigil-sense node-cluster protocol (pure logic, host-testable).
//
// A cluster is one CORE and up to CL_MAX_NODES NODES, linked over ESP-NOW. The core
// splits the channel/band work across nodes, collects their captures, and (storage.c)
// writes them to its SD card; a node streams what it hears back to the core. This header
// defines the on-air wire format and the small record codec. All of it is free of ESP-IDF
// so it builds and is unit-tested on the host with gcc; the ESP-NOW transport, peer table,
// channel-coordination window and role/state machine live in cluster.c.
//
// Framing: every ESP-NOW payload is [ 'S','G', version, type ] + a type-specific body,
// at most CL_MAX_PAYLOAD bytes (ESP-NOW's hard limit is 250). Multi-byte integers are
// little-endian. Encoders return the byte length written, or -1 if it would not fit;
// decoders return true only when every field was present and in range, so a truncated or
// hostile frame is rejected rather than read past its end.
#ifndef CLUSTER_PROTO_H
#define CLUSTER_PROTO_H
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#define CL_MAGIC0 'S'
#define CL_MAGIC1 'G'
#define CL_VERSION 1
#define CL_MAX_PAYLOAD 250
#define CL_HDR 4                 // magic0, magic1, version, type
#define CL_MAX_NODES 16          // ESP-NOW allows 20 unencrypted peers: 16 nodes + broadcast fit (carrier board: 12 slots)
#define CL_MAX_CHANS 24          // channels a core may assign to one node (all 21 non-home ones fit)

// Message types (host -> device meaningless here; these travel node<->core).
enum {
    CL_MSG_SEEK      = 1,   // node   -> broadcast: looking for a core (carries caps)
    CL_MSG_BEACON    = 2,   // core   -> broadcast: a core is here (cluster id, home channel)
    CL_MSG_ASSIGN    = 3,   // core   -> node: your band, dwell and channel list
    CL_MSG_HEARTBEAT = 4,   // either way: keepalive; node includes running counts
    CL_MSG_DATA      = 5,   // node   -> core: a batch of captures
    CL_MSG_DATA_ACK  = 6,   // core   -> node: batch received (echoes the sequence)
    CL_MSG_STOP      = 7,   // core   -> node: stop scanning, return to waiting
};

// Capability bits a node advertises in SEEK (also what a core tracks per node).
#define CL_CAP_2G4 0x01
#define CL_CAP_5G  0x02
#define CL_CAP_GPS 0x04

// One capture carried inside a DATA batch. Position is optional: a node with its own GPS
// fix fills lat/lon and sets has_pos; otherwise the core stamps the record with its own
// fix when it arrives. ssid holds the Wi-Fi SSID or the BLE device name (may be empty).
typedef struct {
    uint8_t  mac[6];
    int8_t   rssi;
    bool     ble;         // false = Wi-Fi AP, true = BLE advertisement
    uint8_t  channel;     // Wi-Fi only
    uint8_t  enc;         // Wi-Fi security enum (see cl_enc_name); 0 for BLE
    bool     has_pos;
    int32_t  lat_e7;      // degrees * 1e7
    int32_t  lon_e7;
    char     ssid[33];    // SSID (Wi-Fi) or name (BLE), NUL-terminated
} cluster_rec_t;

// Wi-Fi security is carried on the wire as a small code so node captures keep their
// encryption label on the core. The names match wifi_security() in secparse.c.
const char *cl_enc_name(uint8_t code);     // code -> static string ("WPA2", "OPEN", ...)
uint8_t     cl_enc_code(const char *name); // string -> code (0 = unknown)

// ---- SEEK (node -> broadcast) ----
int  cl_enc_seek(uint8_t *out, size_t cap, uint8_t caps, uint16_t fw);
bool cl_dec_seek(const uint8_t *buf, size_t len, uint8_t *caps, uint16_t *fw);

// ---- BEACON (core -> broadcast) ----
int  cl_enc_beacon(uint8_t *out, size_t cap, uint32_t cluster_id, uint8_t home_ch, uint8_t node_count);
bool cl_dec_beacon(const uint8_t *buf, size_t len, uint32_t *cluster_id, uint8_t *home_ch, uint8_t *node_count);

// ---- ASSIGN (core -> node) ----
typedef struct {
    uint8_t band;                  // SIGIL_BAND_* (see sigil_proto.h)
    uint16_t dwell_ms;             // time to sit on each channel
    uint8_t home_ch;               // channel to meet on during the check-in window
    uint8_t nch;
    uint8_t chans[CL_MAX_CHANS];
} cluster_assign_t;
int  cl_enc_assign(uint8_t *out, size_t cap, const cluster_assign_t *a);
bool cl_dec_assign(const uint8_t *buf, size_t len, cluster_assign_t *a);

// ---- HEARTBEAT (either direction) ----
// from_core true: a core announcing it is still alive (counts ignored).
// from_core false: a node reporting its running unique counts.
int  cl_enc_heartbeat(uint8_t *out, size_t cap, bool from_core, uint16_t wifi_uniq, uint16_t ble_uniq);
bool cl_dec_heartbeat(const uint8_t *buf, size_t len, bool *from_core, uint16_t *wifi_uniq, uint16_t *ble_uniq);

// ---- DATA (node -> core): a batch of records built incrementally ----
// Begin a batch into out[0..cap-1] with a sequence number, then add records until one
// does not fit, then finish. cl_batch_finish returns the total byte length.
typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   len;        // bytes used so far
    uint8_t  nrec;       // records added
    size_t   nrec_off;   // where the record count byte lives, patched on finish
} cl_batch_t;
void cl_batch_begin(cl_batch_t *b, uint8_t *out, size_t cap, uint16_t seq);
bool cl_batch_add(cl_batch_t *b, const cluster_rec_t *r);   // false if full (record not added)
int  cl_batch_finish(cl_batch_t *b);                        // total length, or -1 if empty

// Decode a DATA batch. Calls cb once per record in order; stops and returns false on the
// first malformed record. seq receives the batch sequence number.
typedef void (*cl_rec_cb)(const cluster_rec_t *r, void *ctx);
bool cl_dec_data(const uint8_t *buf, size_t len, uint16_t *seq, cl_rec_cb cb, void *ctx);

// ---- DATA_ACK / STOP ----
int  cl_enc_data_ack(uint8_t *out, size_t cap, uint16_t seq);
bool cl_dec_data_ack(const uint8_t *buf, size_t len, uint16_t *seq);
int  cl_enc_stop(uint8_t *out, size_t cap);

// Parse any frame's header: verifies magic + version and returns the message type, or -1.
int  cl_frame_type(const uint8_t *buf, size_t len);

// A board's short identifier: the last two bytes of its Wi-Fi station MAC (the address it
// sends ESP-NOW from) as four upper-case hex digits, e.g. 02:00:00:10:A1:B0 -> "A1B0".
// The core sees the same MAC on every frame, so it names a node exactly as the node names
// itself. out must hold CL_ID_LEN bytes.
/* Channel planning for a core's nodes ("auto" assignment).
 * Shares the channels a core does not cover (everything but its home channel) among the
 * nodes that can scan them, weighting the busy ones: 1/6/11 on 2.4 GHz count 3, the other
 * 2.4 GHz channels 1, the non-radar 5 GHz channels 2. Each channel goes, heaviest first, to
 * the capable node carrying the least weight so far, so every channel is covered once and
 * the load is even. caps[i] is a node's CL_CAP_* mask (0xff = unknown: assume both bands).
 * Fills lists[i][0..nch[i]-1]; a node that can scan none of them gets the home channel. */
void cl_plan_auto(const uint8_t *caps, int n, uint8_t home, uint8_t lists[][CL_MAX_CHANS], uint8_t *nch);
// Parses "1,6,11,36" into chans (max CL_MAX_CHANS, each a valid 2.4/5 GHz channel, no repeats).
// Returns how many, or -1 if the text is not a valid list.
int cl_parse_chans(const char *s, uint8_t *chans);

#define CL_ID_LEN 5
void cl_short_id(const uint8_t mac[6], char out[CL_ID_LEN]);

#endif
