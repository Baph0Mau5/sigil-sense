#include "sdkconfig.h"
#include "ble_ctl.h"

#if !CONFIG_BT_ENABLED || !CONFIG_BT_NIMBLE_ROLE_PERIPHERAL
void ble_ctl_init(ble_ctl_cmd_fn fn, bool has_screen) { (void)fn; (void)has_screen; }
void ble_ctl_register(void) {}
void ble_ctl_on_sync(void) {}
void ble_ctl_stop(void) {}
void ble_ctl_send(const char *json, int len) { (void)json; (void)len; }
bool ble_ctl_connected(void) { return false; }
bool ble_ctl_stream(void) { return false; }
void ble_ctl_set_stream(bool on) { (void)on; }
uint32_t ble_ctl_passkey(void) { return 0; }
bool ble_ctl_comparing(void) { return false; }
bool ble_ctl_pairing_open(void) { return false; }
int ble_ctl_bond_count(void) { return 0; }
void ble_ctl_unpair_all(void) {}
void ble_ctl_emit_bonds(void (*emit)(const char *line, int len)) { (void)emit; }
#else

#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "sigil_proto.h"
#include "ota.h"
#include "esp_timer.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

void ble_store_config_init(void);                  // NimBLE's NVS bond store (no public header)

static const char *TAG = "ble_ctl";

// 53494749-4c53-454e-5345-00000000000x, little-endian as NimBLE wants it
#define SIGIL_UUID(last) BLE_UUID128_INIT(last, 0x00, 0x00, 0x00, 0x00, 0x00, 0x45, 0x53, \
                                          0x4e, 0x45, 0x53, 0x4c, 0x49, 0x47, 0x49, 0x53)
static const ble_uuid128_t SVC_UUID = SIGIL_UUID(0x00);
static const ble_uuid128_t CMD_UUID = SIGIL_UUID(0x01);
static const ble_uuid128_t EVT_UUID = SIGIL_UUID(0x02);
static const ble_uuid128_t OTA_UUID = SIGIL_UUID(0x03);   // firmware update chunks (ota.c)

#define CMD_MAX 280
typedef struct { char s[CMD_MAX]; } cmd_t;

static ble_ctl_cmd_fn s_cmd_fn;
static bool s_has_screen;
static QueueHandle_t s_cmdq;
static uint16_t s_evt_handle;
static volatile uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static volatile bool s_secure, s_subscribed, s_stream;
static volatile uint32_t s_passkey;
// Numeric comparison: s_passkey is the number Rune also shows; the person confirms it on Rune.
static volatile bool s_comparing;
static int64_t s_numcmp_us;
#define NUMCMP_TIMEOUT_US (30LL * 1000000)          // SMP gives up after 30 s anyway
static int s_bonds_at_connect;
static char s_name[16];

static int bond_count(void) {
    int n = 0;
    ble_store_util_count(BLE_STORE_OBJ_TYPE_PEER_SEC, &n);
    return n;
}
bool ble_ctl_pairing_open(void) { return esp_timer_get_time() < (int64_t)PAIR_WINDOW_S * 1000000; }

// ---- GATT ----
static int cmd_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg) {
    (void)conn; (void)attr; (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
    if (!s_secure) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;   // a bonded link only (see ENC_CHANGE)
    cmd_t c;
    uint16_t n = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, c.s, sizeof c.s - 1, &n) != 0) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    while (n && (c.s[n - 1] == '\n' || c.s[n - 1] == '\r')) n--;
    c.s[n] = 0;
    if (n && s_cmdq) xQueueSend(s_cmdq, &c, 0);       // run it outside the BLE host task
    return 0;
}
// OTA: one chunk of a firmware image per write (4-byte offset, then data), after "ota begin".
static int ota_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg) {
    (void)conn; (void)attr; (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
    if (!s_secure) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;   // a bonded link only (see ENC_CHANGE)
    static uint8_t buf[520];                           // the host task runs one access at a time
    uint16_t n = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof buf, &n) != 0) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    return ota_ble_chunk(buf, n);
}
static int evt_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg) {
    (void)conn; (void)attr; (void)ctxt; (void)arg;
    return BLE_ATT_ERR_READ_NOT_PERMITTED;            // notify only
}
static const struct ble_gatt_svc_def SVCS[] = {
    { .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &SVC_UUID.u,
      .characteristics = (struct ble_gatt_chr_def[]) {
          { .uuid = &CMD_UUID.u, .access_cb = cmd_access,
            .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC },
          { .uuid = &EVT_UUID.u, .access_cb = evt_access, .val_handle = &s_evt_handle,
            .flags = BLE_GATT_CHR_F_NOTIFY },
          { .uuid = &OTA_UUID.u, .access_cb = ota_access,
            .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC },
          { 0 } } },
    { 0 } };

// ---- GAP ----
static void advertise(void);
static int gap_cb(struct ble_gap_event *ev, void *arg) {
    (void)arg;
    struct ble_gap_conn_desc d;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status != 0) { advertise(); break; }
        s_conn = ev->connect.conn_handle; s_secure = false; s_subscribed = false; s_stream = false;
        s_bonds_at_connect = bond_count();
        ble_gap_security_initiate(s_conn);            // ask for encryption at once (bonded phones: no prompt)
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        s_conn = BLE_HS_CONN_HANDLE_NONE; s_secure = false; s_subscribed = false; s_stream = false; s_passkey = 0;
        s_comparing = false;
        advertise();
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        if (ev->enc_change.status != 0 || ble_gap_conn_find(ev->enc_change.conn_handle, &d) != 0) break;
        // A bond that did not exist when the phone connected was just made. Outside the
        // pairing window that is not allowed: forget it and drop the phone.
        if (bond_count() > s_bonds_at_connect && !ble_ctl_pairing_open()) {
            ESP_LOGW(TAG, "pairing refused: window closed (power-cycle the board to pair a new phone)");
            ble_store_util_delete_peer(&d.peer_id_addr);
            ble_gap_terminate(ev->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            break;
        }
        // The control link must be bonded. A central that encrypts without bonding (it cleared the
        // bonding bit in its pairing request) would otherwise stay connected with s_secure false,
        // and the command and OTA writes do not re-check it. Drop it here so it never reaches them.
        if (d.sec_state.encrypted && !d.sec_state.bonded) {
            ESP_LOGW(TAG, "dropping an encrypted but unbonded link");
            ble_gap_terminate(ev->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            break;
        }
        s_secure = d.sec_state.encrypted && d.sec_state.bonded;
        s_passkey = 0; s_comparing = false;
        break;
    case BLE_GAP_EVENT_PASSKEY_ACTION:
        if (ev->passkey.params.action == BLE_SM_IOACT_DISP) {
            struct ble_sm_io pk = { .action = BLE_SM_IOACT_DISP, .passkey = esp_random() % 1000000 };
            s_passkey = pk.passkey ? pk.passkey : 1;  // 0 means "none" to the screen
            ESP_LOGI(TAG, "pairing code %06u", (unsigned)pk.passkey);   // also on the serial log
            ble_sm_inject_io(ev->passkey.conn_handle, &pk);
        } else if (ev->passkey.params.action == BLE_SM_IOACT_NUMCMP) {
            // Numeric comparison: the board says yes at once and shows the number until the
            // pairing ends; the person checks it against Rune and confirms there (Rune only, by the
            // user's choice). The pairing window still limits who can pair at all.
            uint32_t n = ev->passkey.params.numcmp;
            s_passkey = n ? n : 1;
            s_numcmp_us = esp_timer_get_time(); s_comparing = true;
            ESP_LOGI(TAG, "pairing: confirm %06u on Rune", (unsigned)n);
            struct ble_sm_io pk = { .action = BLE_SM_IOACT_NUMCMP, .numcmp_accept = 1 };
            ble_sm_inject_io(ev->passkey.conn_handle, &pk);
        }
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        // A phone we know paired again (it lost its copy of the bond): replace the old bond,
        // but only inside the window; otherwise keep the old one and refuse.
        if (!ble_ctl_pairing_open()) return BLE_GAP_REPEAT_PAIRING_IGNORE;
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) ble_store_util_delete_peer(&d.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.attr_handle == s_evt_handle) s_subscribed = ev->subscribe.cur_notify;
        break;
    case BLE_GAP_EVENT_MTU:
        break;
    default:
        break;
    }
    return 0;
}

static void advertise(void) {
    struct ble_hs_adv_fields f = { 0 };
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.uuids128 = (ble_uuid128_t *)&SVC_UUID; f.num_uuids128 = 1; f.uuids128_is_complete = 1;
    if (ble_gap_adv_set_fields(&f) != 0) return;
    struct ble_hs_adv_fields r = { 0 };               // the name goes in the scan response
    r.name = (const uint8_t *)s_name; r.name_len = strlen(s_name); r.name_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&r);
    struct ble_gap_adv_params p = { 0 };
    p.conn_mode = BLE_GAP_CONN_MODE_UND; p.disc_mode = BLE_GAP_DISC_MODE_GEN;
    p.itvl_min = 800; p.itvl_max = 1000;              // 0.5-0.6 s: easy on the radio the scan shares
    int rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER, &p, gap_cb, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) ESP_LOGW(TAG, "advertising failed (%d)", rc);
}

// ---- outgoing status ----
void ble_ctl_send(const char *json, int len) {
    uint16_t conn = s_conn;
    if (conn == BLE_HS_CONN_HANDLE_NONE || !s_secure || !s_subscribed || len <= 0) return;
    static char buf[1100];                             // only the writer task sends
    if (len > (int)sizeof buf - 1) len = sizeof buf - 1;
    memcpy(buf, json, len);
    buf[len++] = '\n';                                 // the receiver splits the stream on newlines
    int chunk = ble_att_mtu(conn) - 3;
    if (chunk < 20) chunk = 20;
    for (int off = 0; off < len; off += chunk) {
        int n = len - off < chunk ? len - off : chunk;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(buf + off, n);
        if (!om || ble_gatts_notify_custom(conn, s_evt_handle, om) != 0) return;   // link busy: drop the rest
    }
}
bool ble_ctl_connected(void) { return s_conn != BLE_HS_CONN_HANDLE_NONE && s_secure; }
bool ble_ctl_stream(void) { return s_stream; }
void ble_ctl_set_stream(bool on) { s_stream = on; }
uint32_t ble_ctl_passkey(void) {
    // A comparison nobody confirmed on Rune: SMP has failed it by now, so take the number down.
    if (s_comparing && esp_timer_get_time() - s_numcmp_us > NUMCMP_TIMEOUT_US) { s_comparing = false; s_passkey = 0; }
    return s_passkey;
}
bool ble_ctl_comparing(void) { (void)ble_ctl_passkey(); return s_comparing; }

// ---- setup ----
static void cmd_task(void *arg) {
    (void)arg;
    cmd_t c;
    for (;;) if (xQueueReceive(s_cmdq, &c, portMAX_DELAY) == pdTRUE && s_cmd_fn) s_cmd_fn(c.s);
}

void ble_ctl_init(ble_ctl_cmd_fn fn, bool has_screen) {
    // Other boards recognise us by this UUID (sigil_adv_is_board): the two copies must agree.
    if (memcmp(SVC_UUID.value, SIGIL_SVC_UUID_LE, 16)) ESP_LOGE(TAG, "service UUID differs from SIGIL_SVC_UUID_LE");
    s_cmd_fn = fn; s_has_screen = has_screen;
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(s_name, sizeof s_name, "Sigil-%02X%02X", mac[4], mac[5]);   // same ID the cluster uses
    s_cmdq = xQueueCreate(4, sizeof(cmd_t));
    xTaskCreate(cmd_task, "ble_cmd", 6144, NULL, 5, NULL);
}

void ble_ctl_register(void) {
    // Screen: display + yes/no. With Rune (KeyboardDisplay) and Secure Connections that is numeric
    // comparison: both show a number and the person confirms on Rune; the board says yes itself.
    // A central that can only type (an older Rune Link) still gets a code to type. Screenless: no code.
    ble_hs_cfg.sm_io_cap = s_has_screen ? BLE_SM_IO_CAP_DISP_YES_NO : BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = s_has_screen;                // a checked pairing when there is a screen to check it on
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(s_name);
    if (ble_gatts_count_cfg(SVCS) != 0 || ble_gatts_add_svcs(SVCS) != 0) ESP_LOGE(TAG, "GATT setup failed");
    ble_store_config_init();
    ble_att_set_preferred_mtu(247);
}

void ble_ctl_on_sync(void) { advertise(); }

int ble_ctl_bond_count(void) { return bond_count(); }
void ble_ctl_unpair_all(void) {
    uint16_t c = s_conn;
    if (c != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(c, BLE_ERR_REM_USER_CONN_TERM);
    ble_store_clear();
}
void ble_ctl_emit_bonds(void (*emit)(const char *line, int len)) {
    char line[96];
    int n = snprintf(line, sizeof line, "@SIGIL {\"t\":\"bonds\",\"count\":%d,\"pair_open\":%s}\n",
                     bond_count(), ble_ctl_pairing_open() ? "true" : "false");
    emit(line, n);
}

void ble_ctl_stop(void) {
    ble_gap_adv_stop();
    uint16_t c = s_conn;
    if (c != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(c, BLE_ERR_REM_USER_CONN_TERM);
}
#endif
