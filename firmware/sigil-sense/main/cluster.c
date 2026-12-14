// sigil-sense node-cluster transport over ESP-NOW. See cluster.h for the model.
//
// Radio note: ESP-NOW needs the Wi-Fi driver in station mode, so app_main starts the
// driver in WIFI_MODE_STA (promiscuous sniffing works the same there). ESP-NOW transmits
// are the one exception to sigil-sense's receive-only rule, and they carry only cluster
// control and the board's own captures to the core — never anything on the air under test.
#include "cluster.h"
#include "hop_plan.h"
#include <string.h>
#include <strings.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_now.h"
#include "esp_wifi.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"

static const char *TAG = "cluster";

// Timing.
#define CL_WINDOW_MS    2000     // node: scan this long between home-channel check-ins
#define CL_HOME_MS       180     // node: time spent on the home channel each check-in
#define CL_BEACON_MS    3000     // core: beacon interval
#define CL_NODE_TIMEOUT 12000    // core drops a node unheard this long; node re-seeks
#define CL_SEEK_MS       700     // node: SEEK interval while searching
#define CL_DEFAULT_HOME    6     // home channel must be a 2.4 GHz social channel (1/6/11)
#define CL_OUTQ_LEN      128     // node outbound record buffer

static const uint8_t BCAST[6] = {0xff,0xff,0xff,0xff,0xff,0xff};

static cluster_hooks_t s_hooks;
static uint16_t s_fw;
static uint8_t s_caps;
static volatile cluster_role_t s_role = CLUSTER_OFF;
static bool s_espnow_up;
static SemaphoreHandle_t s_lock;        // guards the peer table and node link state
static QueueHandle_t s_outq;            // node -> cluster task: records to send
static TaskHandle_t s_task;

// ---- core: node table ----
typedef struct { bool have_fix; sigil_gps_t fix; } core_data_ctx_t;   // passed to core_store_rec
static void core_store_rec(const cluster_rec_t *r, void *vctx);
typedef struct {
    uint8_t mac[6]; uint8_t caps; uint16_t fw; int64_t last_us; bool used; unsigned rx; uint32_t order;
    uint8_t man_n, man[CL_MAX_CHANS];        // channels set by hand (0 = auto)
    uint8_t cur_n, cur[CL_MAX_CHANS];        // channels last sent to the node
} node_t;
static node_t s_nodes[CL_MAX_NODES];
static uint32_t s_cluster_id;
static uint8_t s_home_ch = CL_DEFAULT_HOME;
static unsigned s_rx_recs;
static uint32_t s_join_seq;              // join order, so the node list stays stable
static uint8_t s_self_mac[6];

// ---- node: link state ----
static bool s_paired;
static uint8_t s_core_mac[6];
static cluster_assign_t s_assign;       // current channel plan from the core
static int64_t s_core_seen_us;
static uint16_t s_tx_seq;
static unsigned s_tx_recs, s_tx_drops;
static volatile bool s_owns_ch;
static volatile bool s_suspended;       // true while an upload owns the radio

// ---- NVS ----
static void save_role(int r) {
    nvs_handle_t h;
    if (nvs_open("sigil", NVS_READWRITE, &h) == ESP_OK) { nvs_set_i32(h, "cl_role", r); nvs_commit(h); nvs_close(h); }
}
// Role a board starts in until one is saved (boards.conf "role" column), e.g. NODE for the
// AWOK's screenless orange chip so it joins its core without a phone or computer.
#ifndef SIGIL_CL_DEFAULT_ROLE
#define SIGIL_CL_DEFAULT_ROLE CLUSTER_OFF
#endif
static int load_role(void) {
    nvs_handle_t h; int32_t r = SIGIL_CL_DEFAULT_ROLE;
    if (nvs_open("sigil", NVS_READONLY, &h) == ESP_OK) { nvs_get_i32(h, "cl_role", &r); nvs_close(h); }
    return r >= CLUSTER_OFF && r <= CLUSTER_NODE ? r : SIGIL_CL_DEFAULT_ROLE;
}

static bool mac_eq(const uint8_t *a, const uint8_t *b) { return memcmp(a, b, 6) == 0; }

// Hand-set channel lists survive restarts and a node dropping out: NVS blob "cl_man".
typedef struct { uint8_t mac[6]; uint8_t n; uint8_t ch[CL_MAX_CHANS]; } man_rec_t;
#define MAN_MAX 16
static man_rec_t s_man[MAN_MAX];
static void man_load(void) {
    nvs_handle_t h; size_t sz = sizeof s_man;
    memset(s_man, 0, sizeof s_man);
    if (nvs_open("sigil", NVS_READONLY, &h) == ESP_OK) { nvs_get_blob(h, "cl_man", s_man, &sz); nvs_close(h); }
}
static void man_save(void) {
    nvs_handle_t h;
    if (nvs_open("sigil", NVS_READWRITE, &h) == ESP_OK) { nvs_set_blob(h, "cl_man", s_man, sizeof s_man); nvs_commit(h); nvs_close(h); }
}
static const man_rec_t *man_find(const uint8_t *mac) {
    for (int i = 0; i < MAN_MAX; i++) if (s_man[i].n && mac_eq(s_man[i].mac, mac)) return &s_man[i];
    return NULL;
}
static void man_set(const uint8_t *mac, const uint8_t *ch, int n) {   // n = 0 clears (back to auto)
    int slot = -1;
    for (int i = 0; i < MAN_MAX; i++) {
        if (s_man[i].n && mac_eq(s_man[i].mac, mac)) { slot = i; break; }
        if (!s_man[i].n && slot < 0) slot = i;
    }
    if (slot < 0) slot = 0;                    // full: reuse the first entry
    memcpy(s_man[slot].mac, mac, 6); s_man[slot].n = (uint8_t)n;
    if (n) memcpy(s_man[slot].ch, ch, n);
    man_save();
}

static void ensure_peer(const uint8_t *mac) {
    if (esp_now_is_peer_exist(mac)) return;
    esp_now_peer_info_t p = {0};
    memcpy(p.peer_addr, mac, 6);
    p.ifidx = WIFI_IF_STA;
    p.channel = 0;          // use whatever channel the radio is on at send time
    p.encrypt = false;
    esp_now_add_peer(&p);
}

static void send_to(const uint8_t *mac, const uint8_t *buf, int len) {
    if (!s_espnow_up || len <= 0) return;
    ensure_peer(mac);
    esp_now_send(mac, buf, len);
}

static void status_emit_node(const char *ev, const uint8_t *node_mac) {
    if (!s_hooks.emit) return;
    char line[200], self[CL_ID_LEN], node[24] = "";
    cl_short_id(s_self_mac, self);
    if (node_mac) { char id[CL_ID_LEN]; cl_short_id(node_mac, id); snprintf(node, sizeof node, ",\"node\":\"%s\"", id); }
    const char *rn = s_role == CLUSTER_CORE ? "core" : s_role == CLUSTER_NODE ? "node" : "off";
    cluster_stat_t st; cluster_stat(&st);
    int n = snprintf(line, sizeof line,
        SIGIL_PREFIX "{\"t\":\"cluster\",\"ev\":\"%s\",\"id\":\"%s\"%s,\"role\":\"%s\",\"linked\":%s,\"nodes\":%u,"
        "\"home\":%u,\"rx\":%u,\"tx\":%u,\"drop\":%u}\n",
        ev, self, node, rn, st.linked ? "true" : "false", st.node_count, st.home_ch, st.rx_recs, st.tx_recs, st.tx_drops);
    s_hooks.emit(line, n);
}
static void status_emit(const char *ev) { status_emit_node(ev, NULL); }

// ---- core side ----
static int core_node_count(void) {
    int n = 0;
    for (int i = 0; i < CL_MAX_NODES; i++) if (s_nodes[i].used) n++;
    return n;
}

static void core_push_plan(void);
static node_t *core_add_or_touch(const uint8_t *mac, uint8_t caps, uint16_t fw) {
    int free_slot = -1;
    for (int i = 0; i < CL_MAX_NODES; i++) {
        if (s_nodes[i].used && mac_eq(s_nodes[i].mac, mac)) {
            s_nodes[i].last_us = esp_timer_get_time();
            if (caps != 0xff) { s_nodes[i].caps = caps; s_nodes[i].fw = fw; }   // 0xff = just "seen"
            return &s_nodes[i];
        }
        if (!s_nodes[i].used && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) return NULL;            // cluster full
    node_t *n = &s_nodes[free_slot];
    memcpy(n->mac, mac, 6); n->caps = caps; n->fw = fw;
    n->last_us = esp_timer_get_time(); n->used = true;
    n->rx = 0; n->order = ++s_join_seq;
    const man_rec_t *m = man_find(mac);
    n->man_n = m ? m->n : 0;
    if (m) memcpy(n->man, m->ch, m->n);
    n->cur_n = 0;
    ESP_LOGI(TAG, "node joined %02x:%02x:%02x:%02x:%02x:%02x caps=%02x",
             mac[0],mac[1],mac[2],mac[3],mac[4],mac[5], caps);
    status_emit_node("node_join", mac);
    core_push_plan();                          // everyone's share changes when a node joins
    return n;
}

// The channel plan. The core keeps its home channel; nodes set by hand keep their lists;
// the rest share every other channel through cl_plan_auto (by what each can scan).
static void core_plan(void) {
    uint8_t caps[CL_MAX_NODES], lists[CL_MAX_NODES][CL_MAX_CHANS], nch[CL_MAX_NODES];
    int idx[CL_MAX_NODES], n = 0;
    for (int i = 0; i < CL_MAX_NODES; i++) {
        node_t *nd = &s_nodes[i];
        if (!nd->used) continue;
        if (nd->man_n) { nd->cur_n = nd->man_n; memcpy(nd->cur, nd->man, nd->man_n); continue; }
        idx[n] = i; caps[n] = nd->caps; n++;
    }
    if (n) cl_plan_auto(caps, n, s_home_ch, lists, nch);
    for (int k = 0; k < n; k++) {
        node_t *nd = &s_nodes[idx[k]];
        nd->cur_n = nch[k]; memcpy(nd->cur, lists[k], nch[k]);
    }
}
static void fill_assign(const node_t *nd, cluster_assign_t *a) {
    memset(a, 0, sizeof *a);
    a->band = SIGIL_BAND_DUAL;
    // Same rule as a lone board (hop_plan.h), from the core's speed when the plan is sent. Node
    // slices are short, so this is ~250 ms unless one node carries most of the channels.
    {
        sigil_gps_t g = {0};
        bool fix = s_hooks.get_fix && s_hooks.get_fix(&g);
        a->dwell_ms = (uint16_t)hop_dwell_ms(nd->cur_n ? nd->cur_n : 1, fix && g.valid, g.speed_mps);
    }
    a->home_ch = s_home_ch;
    a->nch = nd->cur_n ? nd->cur_n : 1;
    if (nd->cur_n) memcpy(a->chans, nd->cur, nd->cur_n); else a->chans[0] = s_home_ch;
}
static void core_make_assign(const uint8_t *mac, cluster_assign_t *a) {
    core_plan();
    for (int i = 0; i < CL_MAX_NODES; i++)
        if (s_nodes[i].used && mac_eq(s_nodes[i].mac, mac)) { fill_assign(&s_nodes[i], a); return; }
    memset(a, 0, sizeof *a); a->home_ch = s_home_ch; a->nch = 1; a->chans[0] = s_home_ch;
}
// Re-plans and sends every node its channels (after a join, a loss, or a change by hand).
static void core_push_plan(void) {
    core_plan();
    for (int i = 0; i < CL_MAX_NODES; i++) {
        if (!s_nodes[i].used) continue;
        cluster_assign_t a; fill_assign(&s_nodes[i], &a);
        uint8_t out[CL_MAX_PAYLOAD];
        int m = cl_enc_assign(out, sizeof out, &a);
        if (m > 0) send_to(s_nodes[i].mac, out, m);
    }
}

static void core_on_recv(const uint8_t *mac, const uint8_t *data, int len) {
    int type = cl_frame_type(data, len);
    if (type == CL_MSG_SEEK) {
        uint8_t caps = 0; uint16_t fw = 0;
        if (!cl_dec_seek(data, len, &caps, &fw)) return;
        core_add_or_touch(mac, caps, fw);
        cluster_assign_t a; core_make_assign(mac, &a);
        uint8_t out[CL_MAX_PAYLOAD];
        int m = cl_enc_assign(out, sizeof out, &a);
        send_to(mac, out, m);
    } else if (type == CL_MSG_HEARTBEAT) {
        bool fc; uint16_t wu, bu;
        if (cl_dec_heartbeat(data, len, &fc, &wu, &bu) && !fc) core_add_or_touch(mac, 0xff, 0);
    } else if (type == CL_MSG_DATA) {
        uint16_t seq = 0;
        unsigned before = s_rx_recs;
        core_data_ctx_t c = {0};
        c.have_fix = s_hooks.get_fix && s_hooks.get_fix(&c.fix);
        // Decode and persist each record. A record without its own position is stamped
        // with the core's current fix (the node sits on/near the core).
        if (cl_dec_data(data, len, &seq, core_store_rec, &c)) {
            uint8_t out[CL_HDR + 2];
            int m = cl_enc_data_ack(out, sizeof out, seq);
            send_to(mac, out, m);
        }
        node_t *n = core_add_or_touch(mac, 0xff, 0);
        if (n) n->rx += s_rx_recs - before;          // credit this node with what it sent
    }
}

// Called once per decoded record (cl_dec_data is synchronous, no lock held).
static void core_store_rec(const cluster_rec_t *r, void *vctx) {
    core_data_ctx_t *c = vctx;
    cluster_rec_t rec = *r;
    if (!rec.has_pos && c->have_fix) {
        rec.has_pos = true;
        rec.lat_e7 = (int32_t)(c->fix.lat * 1e7);
        rec.lon_e7 = (int32_t)(c->fix.lon * 1e7);
    }
    s_rx_recs++;
    if (s_hooks.store_remote) s_hooks.store_remote(&rec);
}

// ---- node side ----
static void node_set_core(const uint8_t *mac, uint8_t home_ch) {
    memcpy(s_core_mac, mac, 6);
    if (home_ch >= 1 && home_ch <= 14) s_home_ch = home_ch;
    s_core_seen_us = esp_timer_get_time();
}

static void node_on_recv(const uint8_t *mac, const uint8_t *data, int len) {
    int type = cl_frame_type(data, len);
    if (type == CL_MSG_BEACON) {
        uint32_t cid; uint8_t hch, nc;
        if (!cl_dec_beacon(data, len, &cid, &hch, &nc)) return;
        node_set_core(mac, hch);
        s_cluster_id = cid;
    } else if (type == CL_MSG_ASSIGN) {
        cluster_assign_t a;
        if (!cl_dec_assign(data, len, &a)) return;
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_assign = a;
        if (a.home_ch >= 1 && a.home_ch <= 14) s_home_ch = a.home_ch;
        memcpy(s_core_mac, mac, 6);
        bool was = s_paired; s_paired = true;
        s_core_seen_us = esp_timer_get_time();
        xSemaphoreGive(s_lock);
        if (!was) { ESP_LOGI(TAG, "paired, %d channels", a.nch); status_emit("paired"); }
    } else if (type == CL_MSG_DATA_ACK) {
        s_core_seen_us = esp_timer_get_time();
    } else if (type == CL_MSG_STOP) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        s_paired = false;
        xSemaphoreGive(s_lock);
        status_emit("stopped");
    }
}

// Drain the outbound queue into DATA batches and send them on the home channel.
static void node_flush(void) {
    cluster_rec_t r;
    while (uxQueueMessagesWaiting(s_outq) > 0) {
        uint8_t out[CL_MAX_PAYLOAD];
        cl_batch_t b;
        cl_batch_begin(&b, out, sizeof out, s_tx_seq++);
        int added = 0;
        while (xQueuePeek(s_outq, &r, 0) == pdTRUE) {
            if (!cl_batch_add(&b, &r)) break;          // batch full: send what we have
            xQueueReceive(s_outq, &r, 0);              // committed; remove it
            added++;
        }
        int m = cl_batch_finish(&b);
        if (m > 0) { send_to(s_core_mac, out, m); s_tx_recs += added; }
        else break;
    }
}

static void node_heartbeat(void) {
    uint16_t wu = 0, bu = 0;
    if (s_hooks.counts) s_hooks.counts(&wu, &bu);
    uint8_t out[CL_HDR + 5];
    int m = cl_enc_heartbeat(out, sizeof out, false, wu, bu);
    send_to(s_core_mac, out, m);
}

// ---- ESP-NOW receive callback (Wi-Fi task context) ----
static void recv_cb(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
    if (cl_frame_type(data, len) < 0) return;          // not one of ours
    const uint8_t *mac = info->src_addr;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    cluster_role_t role = s_role;
    xSemaphoreGive(s_lock);
    if (role == CLUSTER_CORE) core_on_recv(mac, data, len);
    else if (role == CLUSTER_NODE) node_on_recv(mac, data, len);
}

// ---- the one cluster task ----
static void set_channel(uint8_t ch) { esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE); }

static const uint8_t DISCOVER_CH[] = {6, 1, 11};       // sweep social channels to find the core

static void cluster_task(void *arg) {
    (void)arg;
    int64_t last_beacon = 0;
    size_t disc_i = 0, hop_i = 0;
    for (;;) {
        cluster_role_t role = s_role;
        if (s_suspended) { s_owns_ch = false; vTaskDelay(pdMS_TO_TICKS(200)); continue; }
        if (role == CLUSTER_CORE) {
            s_owns_ch = true;
            set_channel(s_home_ch);                    // park here so nodes can always reach us
            int64_t now = esp_timer_get_time();
            if (now - last_beacon > CL_BEACON_MS * 1000LL) {
                uint8_t out[CL_HDR + 6];
                int m = cl_enc_beacon(out, sizeof out, s_cluster_id, s_home_ch, (uint8_t)core_node_count());
                send_to(BCAST, out, m);
                last_beacon = now;
            }
            // prune nodes gone quiet (emit outside the lock, after the sweep)
            int lost = 0;
            uint8_t lost_mac[CL_MAX_NODES][6];
            xSemaphoreTake(s_lock, portMAX_DELAY);
            for (int i = 0; i < CL_MAX_NODES; i++)
                if (s_nodes[i].used && now - s_nodes[i].last_us > CL_NODE_TIMEOUT * 1000LL) {
                    s_nodes[i].used = false;
                    memcpy(lost_mac[lost++], s_nodes[i].mac, 6);
                }
            xSemaphoreGive(s_lock);
            for (int i = 0; i < lost; i++) status_emit_node("node_lost", lost_mac[i]);
            if (lost) core_push_plan();            // hand the lost node's channels to the rest
            vTaskDelay(pdMS_TO_TICKS(250));
        } else if (role == CLUSTER_NODE) {
            bool paired;
            cluster_assign_t a;
            xSemaphoreTake(s_lock, portMAX_DELAY);
            paired = s_paired; a = s_assign;
            xSemaphoreGive(s_lock);
            if (!paired) {
                // Discovery: hop social channels, broadcast SEEK, listen for a BEACON/ASSIGN.
                s_owns_ch = true;
                set_channel(DISCOVER_CH[disc_i++ % (sizeof DISCOVER_CH)]);
                uint8_t out[CL_HDR + 3];
                int m = cl_enc_seek(out, sizeof out, s_caps, s_fw);
                send_to(BCAST, out, m);
                vTaskDelay(pdMS_TO_TICKS(CL_SEEK_MS));
            } else {
                // Scan this slice of the sweep for a window, then check in on home.
                int64_t scan_until = esp_timer_get_time() + CL_WINDOW_MS * 1000LL;
                s_owns_ch = true;
                while (esp_timer_get_time() < scan_until && s_role == CLUSTER_NODE) {
                    uint8_t ch = a.nch ? a.chans[hop_i++ % a.nch] : s_home_ch;
                    set_channel(ch);
                    vTaskDelay(pdMS_TO_TICKS(a.dwell_ms ? a.dwell_ms : 300));
                }
                // Home-channel check-in.
                set_channel(s_home_ch);
                vTaskDelay(pdMS_TO_TICKS(10));
                node_flush();
                node_heartbeat();
                vTaskDelay(pdMS_TO_TICKS(CL_HOME_MS));   // let ACK/ASSIGN/STOP arrive
                if (esp_timer_get_time() - s_core_seen_us > CL_NODE_TIMEOUT * 1000LL) {
                    xSemaphoreTake(s_lock, portMAX_DELAY);
                    s_paired = false;
                    xSemaphoreGive(s_lock);
                    status_emit("searching");
                }
            }
        } else {
            s_owns_ch = false;
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }
}

// ---- public API ----
void cluster_init(const cluster_hooks_t *hooks, uint16_t fw, uint8_t caps) {
    s_hooks = *hooks; s_fw = fw; s_caps = caps;
    s_lock = xSemaphoreCreateMutex();
    man_load();
    s_outq = xQueueCreate(CL_OUTQ_LEN, sizeof(cluster_rec_t));
    s_cluster_id = 0;
    uint8_t base[6]; if (esp_wifi_get_mac(WIFI_IF_STA, base) == ESP_OK) {
        s_cluster_id = ((uint32_t)base[2] << 24) | (base[3] << 16) | (base[4] << 8) | base[5];
        memcpy(s_self_mac, base, 6);
    }
    if (esp_now_init() == ESP_OK) {
        esp_now_register_recv_cb(recv_cb);
        ensure_peer(BCAST);
        s_espnow_up = true;
    } else {
        ESP_LOGE(TAG, "esp_now_init failed");
    }
    xTaskCreate(cluster_task, "cluster", 4096, NULL, 4, &s_task);
    cluster_set_role((cluster_role_t)load_role());
}

void cluster_set_role(cluster_role_t role) {
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_role = role;
    s_paired = false;
    if (role == CLUSTER_CORE) s_home_ch = CL_DEFAULT_HOME;
    memset(s_nodes, 0, sizeof s_nodes);
    s_owns_ch = (role != CLUSTER_OFF);
    xSemaphoreGive(s_lock);
    save_role(role);
    status_emit("role");
}

cluster_role_t cluster_role(void) { return s_role; }
bool cluster_owns_channel(void) { return s_owns_ch && !s_suspended; }
void cluster_suspend(bool on) { s_suspended = on; }
uint8_t cluster_home_channel(void) { return s_home_ch; }

static void feed(const cluster_rec_t *r) {
    if (s_role != CLUSTER_NODE) return;
    if (xQueueSend(s_outq, r, 0) != pdTRUE) s_tx_drops++;
}

static void fill_pos(cluster_rec_t *r, const sigil_gps_t *fix) {
    if (fix && fix->valid) {
        r->has_pos = true;
        r->lat_e7 = (int32_t)(fix->lat * 1e7);
        r->lon_e7 = (int32_t)(fix->lon * 1e7);
    }
}

void cluster_feed_wifi(const uint8_t mac[6], const char *ssid, int channel, int rssi, uint8_t enc,
                       const sigil_gps_t *fix) {
    if (s_role != CLUSTER_NODE) return;
    cluster_rec_t r; memset(&r, 0, sizeof r);
    memcpy(r.mac, mac, 6);
    r.ble = false; r.channel = (uint8_t)channel; r.enc = enc;
    r.rssi = (int8_t)(rssi < -127 ? -127 : rssi > 0 ? 0 : rssi);
    if (ssid) strlcpy(r.ssid, ssid, sizeof r.ssid);
    fill_pos(&r, fix);
    feed(&r);
}

void cluster_feed_ble(const uint8_t mac[6], const char *name, int rssi, const sigil_gps_t *fix) {
    if (s_role != CLUSTER_NODE) return;
    cluster_rec_t r; memset(&r, 0, sizeof r);
    memcpy(r.mac, mac, 6);
    r.ble = true;
    r.rssi = (int8_t)(rssi < -127 ? -127 : rssi > 0 ? 0 : rssi);
    if (name) strlcpy(r.ssid, name, sizeof r.ssid);
    fill_pos(&r, fix);
    feed(&r);
}

bool cluster_is_member(const uint8_t mac[6]) {
    if (sigil_mac_near(s_self_mac, mac)) return true;
    if (!s_lock) return false;
    bool hit = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_role == CLUSTER_NODE && s_paired && sigil_mac_near(s_core_mac, mac)) hit = true;
    for (int i = 0; !hit && i < CL_MAX_NODES; i++)
        if (s_nodes[i].used && sigil_mac_near(s_nodes[i].mac, mac)) hit = true;
    xSemaphoreGive(s_lock);
    return hit;
}

void cluster_stat(cluster_stat_t *out) {
    memset(out, 0, sizeof *out);
    out->role = s_role;
    out->home_ch = s_home_ch;
    out->cluster_id = s_cluster_id;
    out->rx_recs = s_rx_recs;
    out->tx_recs = s_tx_recs;
    out->tx_drops = s_tx_drops;
    cl_short_id(s_self_mac, out->self_id);
    if (s_role == CLUSTER_CORE) {
        out->node_count = (uint8_t)core_node_count();
        out->linked = out->node_count > 0;
    } else if (s_role == CLUSTER_NODE) {
        out->linked = s_paired;
        if (s_paired) cl_short_id(s_core_mac, out->core_id);
    }
}

int cluster_nodes(cluster_node_info_t *out, int max) {
    if (s_role != CLUSTER_CORE || max <= 0) return 0;
    node_t snap[CL_MAX_NODES];
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(snap, s_nodes, sizeof snap);
    xSemaphoreGive(s_lock);
    int64_t now = esp_timer_get_time();
    int n = 0;
    uint32_t last = 0;
    // Emit in join order: repeatedly take the next-oldest node (the table is tiny).
    for (;;) {
        int pick = -1;
        for (int i = 0; i < CL_MAX_NODES; i++)
            if (snap[i].used && snap[i].order > last && (pick < 0 || snap[i].order < snap[pick].order)) pick = i;
        if (pick < 0 || n >= max) break;
        last = snap[pick].order;
        cl_short_id(snap[pick].mac, out[n].id);
        out[n].rx_recs = snap[pick].rx;
        out[n].age_s = (unsigned)((now - snap[pick].last_us) / 1000000);
        n++;
    }
    return n;
}

// ---- channel assignment (Bluetooth / serial) ----
int cluster_assign_set(const char *id, const char *spec) {
    if (s_role != CLUSTER_CORE) return CL_ASSIGN_NOT_CORE;
    uint8_t ch[CL_MAX_CHANS];
    int n = 0;
    if (strcmp(spec, "auto") != 0 && (n = cl_parse_chans(spec, ch)) < 0) return CL_ASSIGN_BAD_LIST;
    for (int i = 0; i < CL_MAX_NODES; i++) {
        node_t *nd = &s_nodes[i];
        char nid[CL_ID_LEN];
        if (!nd->used) continue;
        cl_short_id(nd->mac, nid);
        if (strcasecmp(nid, id) != 0) continue;
        nd->man_n = (uint8_t)n;
        if (n) memcpy(nd->man, ch, n);
        man_set(nd->mac, ch, n);
        core_push_plan();
        return CL_ASSIGN_OK;
    }
    return CL_ASSIGN_NO_NODE;
}

static int put_chans(char *b, int cap, const uint8_t *c, int n) {
    int k = snprintf(b, cap, "[");
    for (int i = 0; i < n && k < cap - 6; i++) k += snprintf(b + k, cap - k, "%s%u", i ? "," : "", c[i]);
    k += snprintf(b + k, cap - k, "]");
    return k;
}
void cluster_emit_assign(void) {
    if (!s_hooks.emit) return;
    char line[900];
    int k;
    if (s_role == CLUSTER_CORE) {
        core_plan();
        k = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"assign\",\"role\":\"core\",\"home\":%u,\"nodes\":[", s_home_ch);
        bool first = true;
        for (int i = 0; i < CL_MAX_NODES && k < (int)sizeof line - 120; i++) {
            node_t *nd = &s_nodes[i];
            if (!nd->used) continue;
            char nid[CL_ID_LEN]; cl_short_id(nd->mac, nid);
            uint8_t cp = nd->caps == 0xff ? (CL_CAP_2G4 | CL_CAP_5G) : nd->caps;
            k += snprintf(line + k, sizeof line - k, "%s{\"id\":\"%s\",\"mode\":\"%s\",\"bands\":\"%s\",\"chans\":",
                          first ? "" : ",", nid, nd->man_n ? "manual" : "auto",
                          (cp & CL_CAP_5G) ? ((cp & CL_CAP_2G4) ? "dual" : "5g") : "2g4");
            k += put_chans(line + k, sizeof line - k, nd->cur, nd->cur_n);
            k += snprintf(line + k, sizeof line - k, "}");
            first = false;
        }
        k += snprintf(line + k, sizeof line - k, "]}\n");
    } else if (s_role == CLUSTER_NODE) {
        char cid[CL_ID_LEN] = "";
        if (s_paired) cl_short_id(s_core_mac, cid);
        k = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"assign\",\"role\":\"node\",\"core\":\"%s\",\"home\":%u,\"chans\":", cid, s_home_ch);
        k += put_chans(line + k, sizeof line - k, s_assign.chans, s_paired ? s_assign.nch : 0);
        k += snprintf(line + k, sizeof line - k, "}\n");
    } else {
        k = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"assign\",\"role\":\"off\"}\n");
    }
    s_hooks.emit(line, k);
}
