// sigil-sense node-cluster transport: ESP-NOW link, role state machine and the periodic
// home-channel check-in. The wire format and its codec are in cluster_proto.{c,h}; this
// file is the ESP-IDF side and is compiled out of host tests.
//
// Model (chosen 2026-11-15): the CORE parks on a fixed home channel so a node can always
// reach it, and scans that one Wi-Fi channel plus all BLE. Each NODE hops its assigned
// channel set while scanning and every CL_WINDOW_MS returns to the home channel to send
// the captures it has buffered and pick up any new assignment. No shared clock is needed.
//
// OFF (the default) leaves the board exactly as it was before clustering: standalone
// scanning, its own SD card, its own screen. A board only joins a cluster once its role
// is set to CORE or NODE (serial `role` command or the menu), and the setting is saved.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sigil_proto.h"
#include "cluster_proto.h"

typedef enum { CLUSTER_OFF = 0, CLUSTER_CORE, CLUSTER_NODE } cluster_role_t;

// Callbacks the transport needs from the main firmware. All are invoked from the cluster task or the
// ESP-NOW receive callback, never from an ISR.
typedef struct {
    void (*emit)(const char *line, int len);          // write a host JSON status line
    bool (*get_fix)(sigil_gps_t *out);                // current GPS fix; false if none
    void (*store_remote)(const cluster_rec_t *r);     // CORE: persist one record from a node
    void (*counts)(uint16_t *wifi_uniq, uint16_t *ble_uniq);  // this board's running totals
} cluster_hooks_t;

// One-time setup. fw is the firmware version packed as (major<<8)|minor for SEEK/compat.
// caps is the CL_CAP_* bitmask this board can offer (bands it can scan, whether it has GPS).
// Call after Wi-Fi is started. Does nothing expensive until a role is set.
void cluster_init(const cluster_hooks_t *hooks, uint16_t fw, uint8_t caps);

void cluster_set_role(cluster_role_t role);     // OFF/CORE/NODE; persisted in NVS
cluster_role_t cluster_role(void);

// NODE: hand one of this board's own captures to the cluster to be sent upstream. Cheap and
// non-blocking; ignored unless the role is NODE. (A node with a screen + SD card also logs
// locally through the normal storage path, so nothing is lost if the link drops.)
void cluster_feed_wifi(const uint8_t mac[6], const char *ssid, int channel, int rssi, uint8_t enc,
                       const sigil_gps_t *fix);
void cluster_feed_ble(const uint8_t mac[6], const char *name, int rssi, const sigil_gps_t *fix);
// True if mac belongs to a board in this cluster (this board, the core, or any node, with the
// addresses derived from each one's base MAC). Such sightings are not logged.
bool cluster_is_member(const uint8_t mac[6]);

// For the hop task: when a node, the cluster owns the Wi-Fi channel and the hop task must
// not fight it. Returns true if the cluster is currently steering the channel.
bool cluster_owns_channel(void);
// CORE: the fixed channel the core parks on (so the hop task can hold it there).
uint8_t cluster_home_channel(void);

// Stand the cluster down while something else owns the radio (an upload joins a Wi-Fi
// network on a fixed channel). While suspended the cluster task sets no channel and sends
// nothing, and cluster_owns_channel() reports false. The link re-establishes on resume.
void cluster_suspend(bool on);

// Snapshot for the status line / on-device screen.
typedef struct {
    cluster_role_t role;
    bool linked;              // node: paired to a core / core: at least one node present
    uint8_t node_count;       // core: nodes currently linked
    uint8_t home_ch;
    uint32_t cluster_id;
    unsigned rx_recs;         // core: records received from nodes since boot
    unsigned tx_recs;         // node: records sent upstream since boot
    unsigned tx_drops;        // node: records dropped because the buffer was full
    char self_id[CL_ID_LEN];  // this board's short ID (see cl_short_id)
    char core_id[CL_ID_LEN];  // node: the core it is paired to ("" when not paired)
} cluster_stat_t;
void cluster_stat(cluster_stat_t *out);

// CORE: the nodes currently linked, in the order they joined. Returns how many were written.
typedef struct {
    char id[CL_ID_LEN];
    unsigned rx_recs;         // records received from this node since it joined
    unsigned age_s;           // seconds since it was last heard
} cluster_node_info_t;
int cluster_nodes(cluster_node_info_t *out, int max);

// Channel assignment (core only). spec is "auto" (the planner decides) or a list like
// "1,6,11,36"; id is a node's short ID. The core re-plans and tells every node at once.
enum { CL_ASSIGN_OK, CL_ASSIGN_NOT_CORE, CL_ASSIGN_NO_NODE, CL_ASSIGN_BAD_LIST };
int cluster_assign_set(const char *id, const char *spec);
// Emits {"t":"assign",...}: on a core every node's mode and channels, on a node its own.
void cluster_emit_assign(void);
