// BLE central for Rune: scans, holds up to RL_MAX_PEERS board links, relays GATT.
//
// It knows nothing about Sigil, Biscuit or Flipper protocols: Rune does. The Link only:
//   - reports adverts ("adv"), connects and reconnects the boards Rune asked for, keeps them,
//   - lists each board's services and characteristics ("gatt"),
//   - writes, reads and subscribes on request and relays notifications ("ntf"),
//   - pairs (bonds stored in NVS) and passes passkey prompts up to Rune ("passkey").
//
// Everything BLE runs on the NimBLE host task: commands from USB are posted to its event
// queue, and a 500 ms callout drives reconnects, so the peer table needs no locks.
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "nimble/nimble_npl.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "store/config/ble_store_config.h"
#include "boards.h"
#include "link.h"

void ble_store_config_init(void);

#define MAX_SVCS   12
#define MAX_CHRS   48
#define ADV_CACHE  96
#define ADV_EVERY_US  (1000 * 1000)   // one advert per address per second is plenty for Rune
#define CONNECT_MS    8000
// Reconnecting: a board heard advertising goes first, and is dialled again within HEARD_RETRY_US.
// A board not heard for HEARD_US is only dialled blind, one at a time in turn, at most once per
// BLIND_EVERY_S, and only while no heard board is waiting: a dongle that remembers boards which
// are switched off must not spend all its time dialling them (8 s each) while one that is on and
// advertising next to it never gets a turn.
#define HEARD_US        (15 * 1000 * 1000)
#define HEARD_RETRY_US  (3 * 1000 * 1000)
#define BLIND_EVERY_S   60
// And blind dials overall at most one per BLIND_GAP_US, so the dongle spends most of its time
// listening (a board that is switched on is heard, and linked, within seconds) instead of dialling.
#define BLIND_GAP_US    (15 * 1000 * 1000)

typedef struct { char uuid[37]; uint16_t start, end; } svc_t;
typedef struct { char uuid[37]; uint8_t svc; uint8_t props; uint16_t def, val, end, cccd; } chr_t;
typedef enum { P_IDLE, P_CONNECTING, P_DISCOVERING, P_READY } pstate_t;
typedef enum { OP_NONE, OP_WRITE, OP_SUB } opkind_t;

typedef struct {
    bool used, want;
    ble_addr_t addr;
    char a[18], name[24];
    uint16_t conn;
    pstate_t state;
    int64_t retry_at;
    int64_t heard_at;                   // last advert from this board (background scan), 0 = not yet
    int fails;
    svc_t svcs[MAX_SVCS]; int nsvc;
    chr_t chrs[MAX_CHRS]; int nchr;
    int disc_svc;                       // service being walked during discovery
    // One operation can wait for encryption (Sigil boards' CMD needs a bonded, encrypted link).
    opkind_t pend; int pend_chr; uint8_t *pend_data; size_t pend_len; bool pend_rsp, pend_retried; int pend_id;
    bool passkey_wait;
    bool numcmp;              // passkey_wait is a numeric comparison: Rune answers with confirm, not a code
} peer_t;

static peer_t s_peers[RL_MAX_PEERS];
static uint8_t s_own_type;
static bool s_synced;
static bool s_scan_want;
static int s_disc_mode;                 // scan running: 0 none, 1 Rune's active scan, 2 background (passive)
static int s_rr;                        // next peer index for blind dialling
static int64_t s_blind_at;              // earliest time for the next blind dial
static int64_t s_scan_until;            // 0 = until told to stop
static struct { ble_addr_t a; int64_t at; } s_adv[ADV_CACHE];
static int s_adv_next;
static struct ble_npl_callout s_tick;
static portMUX_TYPE s_status_mux = portMUX_INITIALIZER_UNLOCKED;
static link_status_t s_status;

static int gap_event(struct ble_gap_event *ev, void *arg);

// ---------------------------------------------------------------- helpers

static void addr_str(const ble_addr_t *a, char out[18]) {
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", a->val[5], a->val[4], a->val[3], a->val[2], a->val[1], a->val[0]);
}
static bool addr_parse(const char *s, uint8_t type, ble_addr_t *out) {
    unsigned b[6];
    if (!s || sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x", &b[5], &b[4], &b[3], &b[2], &b[1], &b[0]) != 6) return false;
    out->type = type;
    for (int i = 0; i < 6; i++) out->val[i] = (uint8_t)b[i];
    return true;
}
// Full 128-bit lowercase form for every UUID (BlueZ's form, which Rune already matches on).
static void uuid_str(const ble_uuid_t *u, char out[37]) {
    if (u->type == BLE_UUID_TYPE_16 || u->type == BLE_UUID_TYPE_32) {
        uint32_t v = u->type == BLE_UUID_TYPE_16 ? BLE_UUID16(u)->value : BLE_UUID32(u)->value;
        snprintf(out, 37, "%08lx-0000-1000-8000-00805f9b34fb", (unsigned long)v);
        return;
    }
    const uint8_t *b = BLE_UUID128(u)->value;  // little-endian
    snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             b[15], b[14], b[13], b[12], b[11], b[10], b[9], b[8], b[7], b[6], b[5], b[4], b[3], b[2], b[1], b[0]);
}
static void lower(char *s) { for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s += 32; }

static peer_t *peer_by_addr(const char *a) {
    for (int i = 0; i < RL_MAX_PEERS; i++) if (s_peers[i].used && !strcasecmp(s_peers[i].a, a)) return &s_peers[i];
    return NULL;
}
static peer_t *peer_by_conn(uint16_t conn) {
    for (int i = 0; i < RL_MAX_PEERS; i++) if (s_peers[i].used && s_peers[i].state != P_IDLE && s_peers[i].conn == conn) return &s_peers[i];
    return NULL;
}
static int chr_find(peer_t *p, const char *uuid) {
    if (!uuid) return -1;
    char u[37]; snprintf(u, sizeof u, "%s", uuid); lower(u);
    for (int i = 0; i < p->nchr; i++) if (!strcmp(p->chrs[i].uuid, u)) return i;
    return -1;
}

static void update_status(void) {
    link_status_t st = {0};
    st.scanning = ble_gap_disc_active();
    for (int i = 0; i < RL_MAX_PEERS; i++) {
        peer_t *p = &s_peers[i];
        if (!p->used) continue;
        if (p->want) st.wanted++;
        if (p->passkey_wait) st.pairing = true;
        if (p->state == P_READY) {
            st.connected++;
            snprintf(st.names[st.name_count++], sizeof st.names[0], "%s", p->name[0] ? p->name : p->a);
        }
    }
    portENTER_CRITICAL(&s_status_mux);
    s_status = st;
    portEXIT_CRITICAL(&s_status_mux);
}
void link_get_status(link_status_t *out) {
    portENTER_CRITICAL(&s_status_mux);
    *out = s_status;
    portEXIT_CRITICAL(&s_status_mux);
}

static void send_state(peer_t *p, const char *s, const char *err) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "a", p->a);
    cJSON_AddStringToObject(o, "s", s);
    if (err) cJSON_AddStringToObject(o, "e", err);
    proto_event("state", o);
    update_status();
}
static void send_reply(const char *type, peer_t *p, const char *chr, int id, int status) {
    cJSON *o = cJSON_CreateObject();
    if (p) cJSON_AddStringToObject(o, "a", p->a);
    if (chr) cJSON_AddStringToObject(o, "ch", chr);
    if (id) cJSON_AddNumberToObject(o, "id", id);
    cJSON_AddBoolToObject(o, "ok", status == 0);
    if (status) cJSON_AddNumberToObject(o, "e", status);
    proto_event(type, o);
}
static void pend_clear(peer_t *p) { free(p->pend_data); p->pend_data = NULL; p->pend = OP_NONE; p->pend_retried = false; }

// ---------------------------------------------------------------- scanning

static bool connecting_any(void) { return ble_gap_conn_active(); }
// A remembered board that is not linked (or being linked) right now.
static bool any_waiting(void) {
    for (int i = 0; i < RL_MAX_PEERS; i++)
        if (s_peers[i].used && s_peers[i].want && s_peers[i].state == P_IDLE) return true;
    return false;
}

static void scan_update(void) {
    if (!s_synced) return;
    if (s_scan_want && s_scan_until && esp_timer_get_time() >= s_scan_until) { s_scan_want = false; proto_event("scan", cJSON_CreateObject()); }
    // Rune's scan (active: names come in scan responses, duplicates kept for live RSSI), or else a
    // light passive one while a remembered board is not linked, so the dongle hears it come back.
    int mode = connecting_any() ? 0 : s_scan_want ? 1 : any_waiting() ? 2 : 0;
    if (!ble_gap_disc_active()) s_disc_mode = 0;
    if (mode != s_disc_mode && ble_gap_disc_active()) { ble_gap_disc_cancel(); s_disc_mode = 0; }
    if (mode && !s_disc_mode) {
        struct ble_gap_disc_params dp = mode == 1
            ? (struct ble_gap_disc_params){ .itvl = 0x50, .window = 0x30, .passive = 0, .filter_duplicates = 0 }
            : (struct ble_gap_disc_params){ .itvl = 0x100, .window = 0x60, .passive = 1, .filter_duplicates = 0 };   // 60 ms of every 160
        if (ble_gap_disc(s_own_type, BLE_HS_FOREVER, &dp, gap_event, NULL) == 0) s_disc_mode = mode;
    }
    update_status();
}

static bool adv_due(const ble_addr_t *a) {
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < ADV_CACHE; i++) {
        if (!ble_addr_cmp(&s_adv[i].a, a)) {
            if (now - s_adv[i].at < ADV_EVERY_US) return false;
            s_adv[i].at = now;
            return true;
        }
    }
    s_adv[s_adv_next].a = *a; s_adv[s_adv_next].at = now;
    s_adv_next = (s_adv_next + 1) % ADV_CACHE;
    return true;
}

static void on_adv(const struct ble_gap_disc_desc *d) {
    // A remembered board is advertising: it is here and free. Dial it soon, ahead of absent ones.
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < RL_MAX_PEERS; i++) {
        peer_t *p = &s_peers[i];
        if (!p->used || memcmp(p->addr.val, d->addr.val, 6)) continue;
        p->heard_at = now;
        if (p->state == P_IDLE && p->addr.type != d->addr.type) p->addr.type = d->addr.type;   // saved type was wrong
        if (p->want && p->state == P_IDLE && p->retry_at > now + HEARD_RETRY_US) p->retry_at = now + HEARD_RETRY_US;
    }
    if (s_disc_mode != 1) return;   // background scan: for reconnecting only, Rune did not ask
    if (!adv_due(&d->addr)) return;
    struct ble_hs_adv_fields f;
    if (ble_hs_adv_parse_fields(&f, d->data, d->length_data) != 0) memset(&f, 0, sizeof f);
    cJSON *o = cJSON_CreateObject();
    char a[18]; addr_str(&d->addr, a);
    cJSON_AddStringToObject(o, "a", a);
    cJSON_AddNumberToObject(o, "at", d->addr.type);
    cJSON_AddNumberToObject(o, "r", d->rssi);
    cJSON_AddBoolToObject(o, "c", d->event_type == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND || d->event_type == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND);
    if (f.name && f.name_len) {
        char n[32]; int len = f.name_len < 31 ? f.name_len : 31;
        memcpy(n, f.name, len); n[len] = 0;
        cJSON_AddStringToObject(o, "n", n);
    }
    cJSON *u = cJSON_AddArrayToObject(o, "u");
    char us[37];
    for (int i = 0; i < f.num_uuids16; i++) { uuid_str(&f.uuids16[i].u, us); cJSON_AddItemToArray(u, cJSON_CreateString(us)); }
    for (int i = 0; i < f.num_uuids32; i++) { uuid_str(&f.uuids32[i].u, us); cJSON_AddItemToArray(u, cJSON_CreateString(us)); }
    for (int i = 0; i < f.num_uuids128; i++) { uuid_str(&f.uuids128[i].u, us); cJSON_AddItemToArray(u, cJSON_CreateString(us)); }
    if (f.mfg_data && f.mfg_data_len) {
        char *m = b64_encode(f.mfg_data, f.mfg_data_len);
        if (m) { cJSON_AddStringToObject(o, "m", m); free(m); }
    }
    proto_event("adv", o);
}

// ---------------------------------------------------------------- connecting and discovery

static void schedule_retry(peer_t *p) {
    p->fails++;
    int s = p->fails < 15 ? 2 * p->fails : 30;   // 2, 4, ... up to 30 s
    // Not heard lately: probably off or away. Dial it blind only now and then (the background scan
    // brings the retry forward as soon as it advertises again).
    if (!p->heard_at || esp_timer_get_time() - p->heard_at > HEARD_US) s = BLIND_EVERY_S;
    p->retry_at = esp_timer_get_time() + (int64_t)s * 1000000;
}

static void try_connect(peer_t *p) {
    if (connecting_any()) return;
    if (ble_gap_disc_active()) ble_gap_disc_cancel();   // NimBLE cannot connect while scanning
    p->state = P_CONNECTING;
    // A board that wardrives shares its radio with Wi-Fi (a C5 also spends time on 5 GHz), so it can
    // go quiet on Bluetooth for a while: allow 6 s of silence before the link counts as lost (NimBLE's
    // default is 2.56 s). Interval 30-50 ms as before.
    static const struct ble_gap_conn_params cp = { .scan_itvl = 0x10, .scan_window = 0x10, .itvl_min = 24, .itvl_max = 40,
                                                   .latency = 0, .supervision_timeout = 600, .min_ce_len = 0, .max_ce_len = 0 };
    int rc = ble_gap_connect(s_own_type, &p->addr, CONNECT_MS, &cp, gap_event, p);
    if (rc != 0) { p->state = P_IDLE; schedule_retry(p); scan_update(); return; }
    send_state(p, "connecting", NULL);
}

// Drop a link on the dongle's own initiative, and tell Rune why ({"t":"drop"}): otherwise all
// Rune sees is reason 0x216 (local host) with no cause.
static void drop_conn(uint16_t conn, const char *why, int rc) {
    struct ble_gap_conn_desc d;
    cJSON *o = cJSON_CreateObject();
    if (ble_gap_conn_find(conn, &d) == 0) { char a[18]; addr_str(&d.peer_id_addr, a); cJSON_AddStringToObject(o, "a", a); }
    cJSON_AddStringToObject(o, "why", why);
    cJSON_AddNumberToObject(o, "e", rc);
    proto_event("drop", o);
    ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
}

static void send_gatt(peer_t *p) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "a", p->a);
    cJSON *sv = cJSON_AddArrayToObject(o, "svcs");
    for (int s = 0; s < p->nsvc; s++) {
        cJSON *so = cJSON_CreateObject();
        cJSON_AddStringToObject(so, "u", p->svcs[s].uuid);
        cJSON *ca = cJSON_AddArrayToObject(so, "c");
        for (int c = 0; c < p->nchr; c++) {
            if (p->chrs[c].svc != s) continue;
            cJSON *co = cJSON_CreateObject();
            cJSON_AddStringToObject(co, "u", p->chrs[c].uuid);
            cJSON_AddNumberToObject(co, "p", p->chrs[c].props);   // BLE_GATT_CHR_PROP_* bits
            cJSON_AddItemToArray(ca, co);
        }
        cJSON_AddItemToArray(sv, so);
    }
    proto_event("gatt", o);
}

static int chr_cb(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_chr *chr, void *arg);

static void disc_next_service(peer_t *p) {
    while (p->disc_svc < p->nsvc) {
        svc_t *s = &p->svcs[p->disc_svc];
        if (ble_gattc_disc_all_chrs(p->conn, s->start, s->end, chr_cb, p) == 0) return;
        p->disc_svc++;
    }
    // Every service walked: end handles, then the board is ready.
    for (int i = 0; i < p->nchr; i++) {
        uint16_t end = p->svcs[p->chrs[i].svc].end;
        for (int j = 0; j < p->nchr; j++)
            if (p->chrs[j].svc == p->chrs[i].svc && p->chrs[j].def > p->chrs[i].def && p->chrs[j].def - 1 < end) end = p->chrs[j].def - 1;
        p->chrs[i].end = end;
    }
    p->state = P_READY;
    p->fails = 0;
    send_gatt(p);
    send_state(p, "connected", NULL);
    scan_update();
}

static int chr_cb(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_chr *chr, void *arg) {
    peer_t *p = arg;
    if (err->status == 0 && chr && p->nchr < MAX_CHRS) {
        chr_t *c = &p->chrs[p->nchr++];
        memset(c, 0, sizeof *c);
        uuid_str(&chr->uuid.u, c->uuid);
        c->svc = p->disc_svc; c->props = chr->properties; c->def = chr->def_handle; c->val = chr->val_handle;
        return 0;
    }
    if (err->status == BLE_HS_EDONE) { p->disc_svc++; disc_next_service(p); }
    // A failed walk (the link timing out, 2026-11-29) used to count as done: the board was then
    // reported ready with characteristics missing, and Rune said it had no Sigil control service.
    // Drop it and let the retry discover it again, as a failed service walk already does.
    else if (err->status != 0) drop_conn(conn, "characteristic discovery failed", err->status);
    return 0;
}

static int svc_cb(uint16_t conn, const struct ble_gatt_error *err, const struct ble_gatt_svc *svc, void *arg) {
    peer_t *p = arg;
    if (err->status == 0 && svc) {
        if (p->nsvc < MAX_SVCS) {
            svc_t *s = &p->svcs[p->nsvc++];
            uuid_str(&svc->uuid.u, s->uuid); s->start = svc->start_handle; s->end = svc->end_handle;
        }
        return 0;
    }
    if (err->status == BLE_HS_EDONE) { p->disc_svc = 0; disc_next_service(p); }
    else drop_conn(conn, "service discovery failed", err->status);   // drop, retry later
    return 0;
}

static int mtu_cb(uint16_t conn, const struct ble_gatt_error *err, uint16_t mtu, void *arg) {
    peer_t *p = arg;
    p->nsvc = p->nchr = 0;
    int rc = ble_gattc_disc_all_svcs(conn, svc_cb, p);
    if (rc != 0) drop_conn(conn, "could not start service discovery", rc);
    return 0;
}

// ---------------------------------------------------------------- GATT operations

static bool needs_security(int status) {
    return status == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_AUTHEN) || status == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_ENC) ||
           status == BLE_HS_ATT_ERR(BLE_ATT_ERR_INSUFFICIENT_KEY_SZ);
}

static void run_pending(peer_t *p);

static int write_cb(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg) {
    peer_t *p = arg;
    if (!p->used || p->pend == OP_NONE) return 0;
    // Not encrypted yet: pair (or re-encrypt with the stored bond), then try once more.
    if (needs_security(err->status) && !p->pend_retried) {
        p->pend_retried = true;
        if (ble_gap_security_initiate(conn) == 0) return 0;
    }
    const char *type = p->pend == OP_SUB ? "sub" : "wr";
    send_reply(type, p, p->chrs[p->pend_chr].uuid, p->pend_id, err->status);
    pend_clear(p);
    return 0;
}

static void run_pending(peer_t *p) {
    if (p->pend == OP_NONE) return;
    chr_t *c = &p->chrs[p->pend_chr];
    uint16_t h = p->pend == OP_SUB ? c->cccd : c->val;
    int rc;
    if (p->pend == OP_WRITE && !p->pend_rsp) {
        rc = ble_gattc_write_no_rsp_flat(p->conn, h, p->pend_data, p->pend_len);
        send_reply("wr", p, c->uuid, p->pend_id, rc);
        pend_clear(p);
        return;
    }
    rc = ble_gattc_write_flat(p->conn, h, p->pend_data, p->pend_len, write_cb, p);
    if (rc) { send_reply(p->pend == OP_SUB ? "sub" : "wr", p, c->uuid, p->pend_id, rc); pend_clear(p); }
}

static int dsc_cb(uint16_t conn, const struct ble_gatt_error *err, uint16_t chr_val, const struct ble_gatt_dsc *dsc, void *arg) {
    peer_t *p = arg;
    if (p->pend != OP_SUB) return 0;
    chr_t *c = &p->chrs[p->pend_chr];
    if (err->status == 0 && dsc) {
        if (ble_uuid_u16(&dsc->uuid.u) == BLE_GATT_DSC_CLT_CFG_UUID16) c->cccd = dsc->handle;
        return 0;
    }
    if (c->cccd) run_pending(p);
    else { send_reply("sub", p, c->uuid, p->pend_id, BLE_HS_ENOENT); pend_clear(p); }
    return 0;
}

static int read_cb(uint16_t conn, const struct ble_gatt_error *err, struct ble_gatt_attr *attr, void *arg) {
    peer_t *p = peer_by_conn(conn);
    int idx = (int)(intptr_t)arg & 0xffff, id = (int)((intptr_t)arg >> 16);
    if (!p || idx >= p->nchr) return 0;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "a", p->a);
    cJSON_AddStringToObject(o, "ch", p->chrs[idx].uuid);
    if (id) cJSON_AddNumberToObject(o, "id", id);
    cJSON_AddBoolToObject(o, "ok", err->status == 0);
    if (err->status == 0 && attr && attr->om) {
        static uint8_t buf[512]; uint16_t n = 0;   // static: keep it off the host task's stack
        ble_hs_mbuf_to_flat(attr->om, buf, sizeof buf, &n);
        char *d = b64_encode(buf, n);
        if (d) { cJSON_AddStringToObject(o, "d", d); free(d); }
    } else cJSON_AddNumberToObject(o, "e", err->status);
    proto_event("rd", o);
    return 0;
}

// ---------------------------------------------------------------- GAP events

static int gap_event(struct ble_gap_event *ev, void *arg) {
    peer_t *p;
    switch (ev->type) {
    case BLE_GAP_EVENT_DISC:
        on_adv(&ev->disc);
        return 0;
    case BLE_GAP_EVENT_DISC_COMPLETE:
        update_status();
        return 0;
    case BLE_GAP_EVENT_CONNECT:
        p = arg;
        if (!p || !p->used) { if (ev->connect.status == 0) drop_conn(ev->connect.conn_handle, "no slot wants this link", 0); return 0; }
        if (ev->connect.status != 0) {
            p->state = P_IDLE; schedule_retry(p);
            send_state(p, p->want ? "waiting" : "off", "connect failed");
        } else {
            p->conn = ev->connect.conn_handle;
            p->state = P_DISCOVERING;
            ble_gattc_exchange_mtu(p->conn, mtu_cb, p);
        }
        scan_update();
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        p = peer_by_conn(ev->disconnect.conn.conn_handle);
        if (!p) return 0;
        p->state = P_IDLE; p->passkey_wait = false; p->numcmp = false;
        if (p->pend != OP_NONE) { send_reply(p->pend == OP_SUB ? "sub" : "wr", p, p->chrs[p->pend_chr].uuid, p->pend_id, BLE_HS_ENOTCONN); pend_clear(p); }
        {
            char why[24]; snprintf(why, sizeof why, "reason 0x%03x", ev->disconnect.reason);
            if (p->want) { p->fails = 0; schedule_retry(p); send_state(p, "waiting", why); }
            else { send_state(p, "off", NULL); p->used = false; }
        }
        scan_update();
        return 0;
    case BLE_GAP_EVENT_ENC_CHANGE:
        p = peer_by_conn(ev->enc_change.conn_handle);
        if (!p) return 0;
        p->passkey_wait = false; p->numcmp = false;
        update_status();
        if (ev->enc_change.status == 0) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "a", p->a);
            proto_event("secure", o);
            run_pending(p);
        } else {
            // Pairing failed or timed out (no code typed in 30 s). Tell Rune, so it stops holding
            // commands and takes its prompt down. SMP is over on this link, so drop it: the retry
            // connects again and pairing starts over with a new code.
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "a", p->a);
            cJSON_AddBoolToObject(o, "ok", false);
            cJSON_AddNumberToObject(o, "e", ev->enc_change.status);
            proto_event("secure", o);
            if (p->pend != OP_NONE) {
                send_reply(p->pend == OP_SUB ? "sub" : "wr", p, p->chrs[p->pend_chr].uuid, p->pend_id, ev->enc_change.status);
                pend_clear(p);
            }
            // The board lost our keys (key missing): forget its bond so the next link pairs fresh.
            if (ev->enc_change.status == BLE_HS_ERR_HCI_BASE + BLE_ERR_PINKEY_MISSING) {
                struct ble_gap_conn_desc desc;
                if (ble_gap_conn_find(p->conn, &desc) == 0) ble_store_util_delete_peer(&desc.peer_id_addr);
            }
            drop_conn(p->conn, "pairing failed", ev->enc_change.status);
        }
        return 0;
    case BLE_GAP_EVENT_PASSKEY_ACTION:
        p = peer_by_conn(ev->passkey.conn_handle);
        if (ev->passkey.params.action == BLE_SM_IOACT_INPUT) {
            // Screened Sigil boards show a 6-digit code: Rune asks the person for it.
            if (p) { p->passkey_wait = true; cJSON *o = cJSON_CreateObject(); cJSON_AddStringToObject(o, "a", p->a); proto_event("passkey", o); update_status(); }
        } else if (ev->passkey.params.action == BLE_SM_IOACT_NUMCMP) {
            // Numeric comparison (a board with a screen and buttons, or a Flipper): the board and
            // Rune show this number, and the person confirms on both. Never accepted here.
            if (p) {
                p->passkey_wait = true; p->numcmp = true;
                cJSON *o = cJSON_CreateObject(); cJSON_AddStringToObject(o, "a", p->a);
                cJSON_AddNumberToObject(o, "n", ev->passkey.params.numcmp); cJSON_AddStringToObject(o, "m", "confirm");
                proto_event("passkey", o); update_status();
            } else {
                struct ble_sm_io io = { .action = BLE_SM_IOACT_NUMCMP, .numcmp_accept = 0 };
                ble_sm_inject_io(ev->passkey.conn_handle, &io);
            }
        }
        return 0;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        // The board forgot us (reflashed or unpaired): drop the old bond and pair again.
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &desc) == 0) ble_store_util_delete_peer(&desc.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    case BLE_GAP_EVENT_NOTIFY_RX: {
        p = peer_by_conn(ev->notify_rx.conn_handle);
        if (!p) return 0;
        int idx = -1;
        for (int i = 0; i < p->nchr; i++) if (p->chrs[i].val == ev->notify_rx.attr_handle) { idx = i; break; }
        if (idx < 0) return 0;
        static uint8_t buf[512]; uint16_t n = 0;   // static: keep it off the host task's stack
        ble_hs_mbuf_to_flat(ev->notify_rx.om, buf, sizeof buf, &n);
        char *d = b64_encode(buf, n);
        if (!d) return 0;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "a", p->a);
        cJSON_AddStringToObject(o, "ch", p->chrs[idx].uuid);
        cJSON_AddStringToObject(o, "d", d);
        free(d);
        proto_event("ntf", o);
        return 0;
    }
    default:
        return 0;
    }
}

// ---------------------------------------------------------------- commands from Rune

static int num(const cJSON *m, const char *k, int dflt) { const cJSON *v = cJSON_GetObjectItem(m, k); return cJSON_IsNumber(v) ? v->valueint : dflt; }
static const char *str(const cJSON *m, const char *k) { const cJSON *v = cJSON_GetObjectItem(m, k); return cJSON_IsString(v) ? v->valuestring : NULL; }
static bool flag(const cJSON *m, const char *k, bool dflt) { const cJSON *v = cJSON_GetObjectItem(m, k); return cJSON_IsBool(v) ? cJSON_IsTrue(v) : dflt; }

#ifdef RL_BUNDLE
#include "esp_ota_ops.h"
// T-Dongle bundle: Rune Link and sigil-sense share the flash (app partitions "runelink" and
// "sigil"). "mode" switches to sigil-sense, the Wi-Fi/Bluetooth node: boot it, restart.
static void switch_to_node(void) {
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, "sigil");
    cJSON *o = cJSON_CreateObject();
    esp_err_t e = p ? esp_ota_set_boot_partition(p) : ESP_ERR_NOT_FOUND;
    cJSON_AddStringToObject(o, "to", "node"); cJSON_AddBoolToObject(o, "ok", e == ESP_OK);
    if (e != ESP_OK) cJSON_AddStringToObject(o, "e", esp_err_to_name(e));
    proto_event("mode", o);
    if (e != ESP_OK) return;
    vTaskDelay(pdMS_TO_TICKS(300));                  // let the answer reach Rune first
    esp_restart();
}
#endif

static void cmd_hello(void) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "fw", "rune-link");
    cJSON_AddStringToObject(o, "ver", RUNE_LINK_VERSION);
    cJSON_AddStringToObject(o, "board", RL_BOARD);
    cJSON_AddStringToObject(o, "chip", CONFIG_IDF_TARGET);
    cJSON_AddNumberToObject(o, "max", RL_MAX_PEERS);
#ifdef RL_BUNDLE
    cJSON_AddBoolToObject(o, "bundle", true);       // can switch to sigil-sense ({"c":"mode","to":"node"})
#endif
    static const char *why[] = { "unknown", "power-on", "external", "software", "panic", "int-wdt", "task-wdt", "wdt", "deep-sleep", "brownout", "sdio", "usb", "jtag", "efuse", "power-glitch", "cpu-lockup" };
    esp_reset_reason_t r = esp_reset_reason();
    cJSON_AddStringToObject(o, "rst", (unsigned)r < sizeof why / sizeof why[0] ? why[r] : "other");
    cJSON_AddNumberToObject(o, "up", (double)(esp_timer_get_time() / 1000000));
    uint8_t mac[6]; esp_read_mac(mac, ESP_MAC_BT);
    char m[18]; snprintf(m, sizeof m, "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    cJSON_AddStringToObject(o, "mac", m);
    proto_event("hello", o);
}

static void cmd_links(void) {
    cJSON *o = cJSON_CreateObject();
    cJSON *l = cJSON_AddArrayToObject(o, "l");
    static const char *names[] = { "waiting", "connecting", "connecting", "connected" };
    for (int i = 0; i < RL_MAX_PEERS; i++) {
        peer_t *p = &s_peers[i];
        if (!p->used) continue;
        cJSON *e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "a", p->a);
        cJSON_AddStringToObject(e, "s", names[p->state]);
        if (p->name[0]) cJSON_AddStringToObject(e, "n", p->name);
        cJSON_AddItemToArray(l, e);
    }
    proto_event("links", o);
}

static void cmd_bonds(void) {
    ble_addr_t addrs[CONFIG_BT_NIMBLE_MAX_BONDS]; int n = 0;
    ble_store_util_bonded_peers(addrs, &n, CONFIG_BT_NIMBLE_MAX_BONDS);
    cJSON *o = cJSON_CreateObject();
    cJSON *l = cJSON_AddArrayToObject(o, "l");
    char a[18];
    for (int i = 0; i < n; i++) { addr_str(&addrs[i], a); cJSON_AddItemToArray(l, cJSON_CreateString(a)); }
    proto_event("bonds", o);
}

static void cmd_connect(const cJSON *m) {
    const char *a = str(m, "a");
    ble_addr_t addr;
    if (!addr_parse(a, (uint8_t)num(m, "at", BLE_ADDR_PUBLIC), &addr)) { proto_event("err", NULL); return; }
    peer_t *p = peer_by_addr(a);
    if (!p) {
        for (int i = 0; i < RL_MAX_PEERS && !p; i++) if (!s_peers[i].used) p = &s_peers[i];
        if (!p) { cJSON *o = cJSON_CreateObject(); cJSON_AddStringToObject(o, "a", a); cJSON_AddStringToObject(o, "e", "all link slots in use"); proto_event("state", o); return; }
        memset(p, 0, sizeof *p);
        p->used = true;
        addr_str(&addr, p->a);
    }
    p->addr = addr;
    p->want = true;
    const char *n = str(m, "n");
    if (n) snprintf(p->name, sizeof p->name, "%s", n);
    if (p->state == P_READY) { send_gatt(p); send_state(p, "connected", NULL); return; }
    if (p->state == P_IDLE) {
        p->fails = 0; p->retry_at = 0;
        int64_t now = esp_timer_get_time();
        // Heard lately: it is here, dial now. Otherwise the tick dials it in turn, after a few seconds
        // of listening (Rune asks for every remembered board at once when it starts).
        if (p->heard_at && now - p->heard_at < HEARD_US) try_connect(p);
        else {
            if (s_blind_at < now + 3 * 1000 * 1000) s_blind_at = now + 3 * 1000 * 1000;
            send_state(p, "waiting", NULL);
            scan_update();
        }
    }
}

static void cmd_disconnect(const cJSON *m) {
    const char *a = str(m, "a");
    peer_t *p = a ? peer_by_addr(a) : NULL;
    bool forget = flag(m, "forget", false);
    if (forget && a) { ble_addr_t ad; if (addr_parse(a, BLE_ADDR_PUBLIC, &ad)) { ble_store_util_delete_peer(&ad); ad.type = BLE_ADDR_RANDOM; ble_store_util_delete_peer(&ad); } }
    if (!p) { if (a) { cJSON *o = cJSON_CreateObject(); cJSON_AddStringToObject(o, "a", a); cJSON_AddStringToObject(o, "s", "off"); proto_event("state", o); } return; }
    p->want = false;
    if (p->state == P_CONNECTING) { ble_gap_conn_cancel(); p->state = P_IDLE; }
    if (p->state == P_IDLE) { send_state(p, "off", NULL); p->used = false; update_status(); return; }
    drop_conn(p->conn, "asked to disconnect", 0);   // "off" follows on the disconnect event
}

static void cmd_gatt_op(const cJSON *m, const char *c) {
    peer_t *p = peer_by_addr(str(m, "a") ? str(m, "a") : "");
    const char *ch = str(m, "ch");
    int id = num(m, "id", 0);
    const char *type = !strcmp(c, "read") ? "rd" : !strcmp(c, "sub") ? "sub" : "wr";
    if (!p || p->state != P_READY) { send_reply(type, p, ch, id, BLE_HS_ENOTCONN); return; }
    int idx = chr_find(p, ch);
    if (idx < 0) { send_reply(type, p, ch, id, BLE_HS_ENOENT); return; }
    if (!strcmp(c, "read")) {
        int rc = ble_gattc_read(p->conn, p->chrs[idx].val, read_cb, (void *)(intptr_t)(idx | (id << 16)));
        if (rc) send_reply("rd", p, ch, id, rc);
        return;
    }
    if (p->pend != OP_NONE) { send_reply(type, p, ch, id, BLE_HS_EBUSY); return; }   // Rune waits for each reply
    if (!strcmp(c, "sub")) {
        chr_t *cc = &p->chrs[idx];
        bool on = flag(m, "on", true);
        uint16_t v = !on ? 0 : (cc->props & BLE_GATT_CHR_PROP_NOTIFY) ? 1 : 2;   // notify, else indicate
        p->pend = OP_SUB; p->pend_chr = idx; p->pend_id = id; p->pend_rsp = true;
        p->pend_data = malloc(2); p->pend_data[0] = v & 0xff; p->pend_data[1] = v >> 8; p->pend_len = 2;
        if (cc->cccd) run_pending(p);
        else if (ble_gattc_disc_all_dscs(p->conn, cc->val, cc->end, dsc_cb, p) != 0) { send_reply("sub", p, ch, id, BLE_HS_EUNKNOWN); pend_clear(p); }
        return;
    }
    size_t len = 0;
    const char *d = str(m, "d");
    uint8_t *data = d ? b64_decode(d, &len) : NULL;
    if (!data) { send_reply("wr", p, ch, id, BLE_HS_EINVAL); return; }
    p->pend = OP_WRITE; p->pend_chr = idx; p->pend_id = id; p->pend_data = data; p->pend_len = len;
    p->pend_rsp = flag(m, "rsp", (p->chrs[idx].props & BLE_GATT_CHR_PROP_WRITE) != 0);
    run_pending(p);
}

static void handle_cmd(const cJSON *m) {
    const char *c = str(m, "c");
    if (!c) return;
    if (!strcmp(c, "hello")) cmd_hello();
    else if (!strcmp(c, "ping")) { cJSON *o = cJSON_CreateObject(); cJSON_AddNumberToObject(o, "n", s_status.connected); proto_event("pong", o); }
    else if (!strcmp(c, "scan")) {
        s_scan_want = flag(m, "on", true);
        int ms = num(m, "ms", 0);
        s_scan_until = s_scan_want && ms > 0 ? esp_timer_get_time() + (int64_t)ms * 1000 : 0;
        scan_update();
    }
    else if (!strcmp(c, "connect")) cmd_connect(m);
    else if (!strcmp(c, "disconnect")) cmd_disconnect(m);
    else if (!strcmp(c, "write") || !strcmp(c, "read") || !strcmp(c, "sub")) cmd_gatt_op(m, c);
    else if (!strcmp(c, "passkey")) {
        peer_t *p = peer_by_addr(str(m, "a") ? str(m, "a") : "");
        const cJSON *code = cJSON_GetObjectItem(m, "code");
        if (!p || !p->passkey_wait) return;
        p->passkey_wait = false;
        if (p->numcmp) {
            // The answer to a numeric comparison: "ok":true confirms, anything else refuses.
            p->numcmp = false;
            struct ble_sm_io io = { .action = BLE_SM_IOACT_NUMCMP, .numcmp_accept = flag(m, "ok", false) ? 1 : 0 };
            ble_sm_inject_io(p->conn, &io);
        } else if (cJSON_IsNumber(code) && code->valueint >= 0 && code->valueint <= 999999) {
            struct ble_sm_io io = { .action = BLE_SM_IOACT_INPUT, .passkey = (uint32_t)code->valueint };
            ble_sm_inject_io(p->conn, &io);
        } else ble_gap_terminate(p->conn, BLE_ERR_AUTH_FAIL);   // cancelled
        update_status();
    }
    else if (!strcmp(c, "links")) cmd_links();
    else if (!strcmp(c, "mode")) {
#ifdef RL_BUNDLE
        if (str(m, "to") && !strcmp(str(m, "to"), "node")) { switch_to_node(); return; }
#endif
        cJSON *o = cJSON_CreateObject(); cJSON_AddBoolToObject(o, "ok", false); cJSON_AddStringToObject(o, "e", "not a bundle build");
        proto_event("mode", o);
    }
    else if (!strcmp(c, "bonds")) cmd_bonds();
    else if (!strcmp(c, "unbond")) { ble_addr_t ad; const char *a = str(m, "a");
        if (addr_parse(a, BLE_ADDR_PUBLIC, &ad)) { ble_store_util_delete_peer(&ad); ad.type = BLE_ADDR_RANDOM; ble_store_util_delete_peer(&ad); }
        cmd_bonds(); }
    else { cJSON *o = cJSON_CreateObject(); cJSON_AddStringToObject(o, "c", c); proto_event("unknown", o); }
}

// Commands arrive on the USB task; run them on the NimBLE host task.
typedef struct { struct ble_npl_event ev; cJSON *msg; } cmd_ev_t;
static void cmd_ev_run(struct ble_npl_event *ev) {
    cmd_ev_t *c = ble_npl_event_get_arg(ev);
    if (s_synced) handle_cmd(c->msg);
    else proto_event("busy", NULL);
    cJSON_Delete(c->msg);
    // The event came from NimBLE's fixed pool: hand it back, or the pool runs dry and the
    // next ble_npl_event_init asserts.
    ble_npl_event_deinit(&c->ev);
    free(c);
}
void link_cmd(const cJSON *msg) {
    cmd_ev_t *c = calloc(1, sizeof *c);
    if (!c) return;
    c->msg = cJSON_Duplicate(msg, 1);
    ble_npl_event_init(&c->ev, cmd_ev_run, c);
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &c->ev);
}

// ---------------------------------------------------------------- startup and the tick

static void tick(struct ble_npl_event *ev) {
    int64_t now = esp_timer_get_time();
    // One connection attempt at a time. Boards heard advertising lately go first (the freshest);
    // the others are dialled blind in turn, and only while no heard board waits.
    if (!connecting_any()) {
        peer_t *best = NULL;
        bool heard_waiting = false;
        for (int i = 0; i < RL_MAX_PEERS; i++) {
            peer_t *p = &s_peers[i];
            if (!p->used || !p->want || p->state != P_IDLE) continue;
            bool heard = p->heard_at && now - p->heard_at < HEARD_US;
            if (!heard) continue;
            heard_waiting = true;
            if (now >= p->retry_at && (!best || p->heard_at > best->heard_at)) best = p;
        }
        if (!best && !heard_waiting && now >= s_blind_at) {
            for (int k = 0; k < RL_MAX_PEERS; k++) {
                int i = (s_rr + k) % RL_MAX_PEERS;
                peer_t *p = &s_peers[i];
                if (p->used && p->want && p->state == P_IDLE && now >= p->retry_at) { best = p; s_rr = (i + 1) % RL_MAX_PEERS; s_blind_at = now + BLIND_GAP_US; break; }
            }
        }
        if (best) try_connect(best);
    }
    scan_update();
    ble_npl_callout_reset(&s_tick, ble_npl_time_ms_to_ticks32(500));
}

static void on_sync(void) {
    // Listen first: boards that are on get heard (and linked) before any blind dial ties up the radio.
    s_blind_at = esp_timer_get_time() + 5 * 1000 * 1000;
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_type);
    s_synced = true;
    ble_npl_callout_reset(&s_tick, ble_npl_time_ms_to_ticks32(500));
    cmd_hello();   // tells Rune the Link (re)started: it re-sends its board list
}
static void on_reset(int reason) { s_synced = false; }

static void host_task(void *param) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void link_ble_start(void) {
    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    // Keyboard + display (Rune is both): with a board that has a screen and buttons, Secure
    // Connections uses numeric comparison (confirm the same number on Rune and the board); a board
    // that can only display still gets its code typed in Rune; screenless boards pair on their own.
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_KEYBOARD_DISPLAY;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_att_set_preferred_mtu(517);
    ble_store_config_init();
    ble_npl_callout_init(&s_tick, nimble_port_get_dflt_eventq(), tick, NULL);
    nimble_port_freertos_init(host_task);
}
