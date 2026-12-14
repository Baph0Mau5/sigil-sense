// LoRa wardriving and mesh chat (boards with an SX1262: LilyGo T-Deck).
//
// The one radio either surveys (cycles Meshtastic presets, MeshCore presets, LoRaWAN uplink
// channels and an RSSI sweep of 902-928 MHz) or, while a chat is open or a preset is locked,
// stays on one preset. Everything heard goes into a node list, a recent-packet list and, for
// public channel text, the chat history; packets are also logged to the SD card.
// Compiles to stubs on boards without LoRa (lora_present() is false).
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "lora_proto.h"
#include "sigil_proto.h"

typedef struct {
    void (*emit)(const char *line, int len);    // a status line for the host
    bool (*fix)(sigil_gps_t *out);              // our position; false if none
} lora_hooks_t;

typedef struct {
    uint8_t net;                 // LP_NET_MT / LP_NET_MC / LP_NET_LW
    uint32_t id;                 // Meshtastic node number, first 4 bytes of a MeshCore key, LoRaWAN DevAddr
    char name[33], short_name[8];
    int16_t role;                // Meshtastic role / MeshCore node type / -1
    int16_t hw;                  // Meshtastic hardware model, -1 unknown
    bool has_pos;                // where the node says it is
    double lat, lon;
    int16_t rssi; float snr;     // last heard
    uint8_t preset, hops;        // preset it was heard on, hops away (0 = direct)
    int8_t batt;                 // percent, -1 unknown (101 = external power)
    uint32_t first_s, last_s;    // uptime seconds
    uint16_t pkts;
    bool heard_at;               // our own position when we last heard it
    double my_lat, my_lon;
} lora_node_t;

#define LORA_RAW_MAX 64
typedef struct {
    uint32_t t_s;                // uptime seconds
    uint8_t net, preset, len;
    int16_t rssi; float snr;
    double freq; uint8_t sf;
    uint32_t from;               // sender id as in the node list, 0 unknown
    char what[14];               // "TEXT", "ADVERT", "UPLINK", ...
    char info[48];               // one-line summary
    uint8_t raw[LORA_RAW_MAX];   // first bytes as received
} lora_pkt_t;

typedef struct {
    uint32_t t_s;
    char who[33];
    char text[200];
    int16_t rssi;
    uint8_t hops;
    bool mine, sent;             // our own message; it went out
} lora_msg_t;

typedef struct {
    bool present;
    char chip[20];
    int preset;                  // what the radio is on now (LP_P_*), -1 before start
    int lock;                    // -1 survey, else the preset it is held on
    int chat;                    // -1 none, LP_NET_MT or LP_NET_MC: a chat is open (radio held there)
    bool sweep_view;             // the spectrum view is open (radio held on the sweep)
    double freq; uint8_t sf;
    unsigned pkts, crc_err, dups, nodes, tx;
    unsigned msgs[2];            // Meshtastic, MeshCore chat lines
    int last_rssi; float last_snr;
    uint32_t node_num;           // our Meshtastic node number
    char name[24], short_name[8];
    int mt_chat_preset, mc_chat_preset;
} lora_status_t;

bool lora_start(const lora_hooks_t *hooks, const uint8_t mac[6]);
bool lora_present(void);
void lora_status(lora_status_t *s);
// Lists, newest / most recently heard first; return false past the end.
int lora_node_count(void);
bool lora_node_at(int i, lora_node_t *out);
bool lora_node_find(uint8_t net, uint32_t id, lora_node_t *out);
int lora_pkt_count(void);
bool lora_pkt_at(int i, lora_pkt_t *out);
int lora_msg_count(int net);
bool lora_msg_at(int net, int i, lora_msg_t *out);   // 0 = newest
// Peak-held level per 250 kHz bin from 902 MHz, dBm (-128 = not measured yet).
void lora_spectrum(int8_t out[LP_SWEEP_BINS]);
// Radio control. lock: -1 survey, else LP_P_*. chat: -1 closes. A chat holds the radio on
// that network's preset (the locked one if it is on that network, else the default).
void lora_set_lock(int preset);
void lora_set_chat(int net);
void lora_set_sweep_view(bool on);
// Queues a public-channel message; the radio goes to that network's preset to send it.
bool lora_send(int net, const char *text);
// Serial "lora ..." commands.
void lora_command(const char *args);
