// Rune Link: shared interfaces between the USB protocol, the BLE central and the screen/LED.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "cJSON.h"

#include "sdkconfig.h"
#define RL_MAX_PEERS CONFIG_BT_NIMBLE_MAX_CONNECTIONS   // links held at once: 20 on a C5, 9 on an S3 (its controller's limit)

// ---- USB protocol (proto.c) ----
// PC -> Link: one JSON object per line, {"c":"<command>", ...} (an "@L " prefix is accepted).
// Link -> PC: "@L {json}\n" lines; anything else on the port (boot ROM text) is ignored by Rune.
void proto_start(void);
void proto_send(cJSON *obj);                 // takes ownership of obj
void proto_event(const char *type, cJSON *obj); // adds "t":type, then sends
int64_t proto_last_host_us(void);            // when the PC last sent anything (esp_timer us)
char *b64_encode(const uint8_t *data, size_t len);            // malloc'd string
uint8_t *b64_decode(const char *s, size_t *out_len);          // malloc'd bytes, NULL on error

// ---- BLE central (link_ble.c) ----
void link_ble_start(void);
void link_cmd(const cJSON *msg);             // runs on the protocol task

typedef struct {
    int connected;               // boards linked right now
    int wanted;                  // boards Rune asked to keep linked
    bool scanning;
    char names[RL_MAX_PEERS][24];
    int name_count;
    bool pairing;                // a board is waiting for its pairing code
} link_status_t;
void link_get_status(link_status_t *out);

// ---- Screen / LED (ui.c) ----
void ui_start(void);
