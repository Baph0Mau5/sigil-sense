// sigil-sense: passive RF sensor firmware for ESP32 / ESP32-C5 companion boards
// (Marauder-class, AWOK Dual C5, generic devkits). Sniffs Wi-Fi beacons/probes and
// BLE advertisements, reads an onboard GPS, and streams detections to the host over
// USB serial in the sigil line protocol. Scanning is RECEIVE-ONLY: no frames are ever
// transmitted. The one exception is an upload the user starts (upload.c), which stops
// scanning and joins a Wi-Fi network to send the SD card's log files.
//
// Requires ESP-IDF v5.4+ (ESP32-C5 support). Build with ./build.sh <target>.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/ringbuf.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#endif
#include "sdkconfig.h"

#include "sigil_proto.h"
#include "nmea.h"
#include "gps_i2c.h"
#include "lc76g.h"
#include "secparse.h"
#include "display.h"
#include "storage.h"
#include "upload.h"
#include "cluster.h"
#include "hop_plan.h"
#include "lora.h"
#include "lora_ui.h"
#include "detect.h"
#include "detect_ui.h"
#include "battery.h"
#include "status_led.h"
#include "board_i2c.h"
#include "board_io.h"
#include "ota.h"
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "ble_ctl.h"
#include "esp_heap_caps.h"

#if CONFIG_IDF_TARGET_ESP32C5
#define CHIP_NAME "esp32c5"
#define HAS_5GHZ  1
#else
#define CHIP_NAME CONFIG_IDF_TARGET
#define HAS_5GHZ  0
#endif

// ---- compile-time board wiring (override in sdkconfig / build.sh) ----
#ifndef SIGIL_GPS_UART
#define SIGIL_GPS_UART     1
#endif
#ifndef SIGIL_GPS_RX_PIN
#define SIGIL_GPS_RX_PIN   4      // adjust per board; -1 disables GPS
#endif
#ifndef SIGIL_GPS_TX_PIN
#define SIGIL_GPS_TX_PIN   -1
#endif
#ifndef SIGIL_GPS_BAUD
#define SIGIL_GPS_BAUD CONFIG_SIGIL_GPS_BAUD    // boards.conf can override the Kconfig default
#endif
#ifndef SIGIL_VERSION
#define SIGIL_VERSION "0.0"                 // set by CMake from firmware/sigil-sense/VERSION
#endif
#define FW_VERSION "sigil-sense/" SIGIL_VERSION
#ifdef SIGIL_GPS_LC76G
#define HAS_GPS 1                                // on the I2C bus (gps_i2c.c), not a UART
#else
#define HAS_GPS (SIGIL_GPS_RX_PIN >= 0)
#endif

// An I2C receiver plugs into a header, so it only counts once it has answered.
static bool gps_fitted(void) {
#ifdef SIGIL_GPS_LC76G
    return gps_i2c_present();
#else
    return HAS_GPS;
#endif
}

static nmea_t s_nmea;
static sigil_gps_t s_fix;            // most recent GPS fix (valid flag set when usable)
// Where s_fix came from. The board's own GPS wins; the phone's position (pushed over
// Bluetooth with "fix ...") is used when the board has none, and expires PHONE_STALE_US
// after the last update so rows are never stamped with an old place.
enum { FIX_NONE, FIX_OWN, FIX_PHONE };
static volatile int s_fix_src;
static int64_t s_phone_us;
#define PHONE_STALE_US (10 * 1000000LL)
static volatile int s_band = SIGIL_BAND_2G4;
static volatile int s_hop_ms = 250;       // used only once set by hand (s_hop_fixed)
static volatile bool s_hop_fixed;
// LoRa-only boards (boards.conf `loraonly`, Heltec V4): no Wi-Fi or Bluetooth scanning at all, and
// nothing can switch it on. Bluetooth stays up only to advertise the Rune control link.
#ifdef SIGIL_LORA_ONLY
#define SCAN_RADIOS 0
#else
#define SCAN_RADIOS 1
#endif
static volatile bool s_wifi_on = SCAN_RADIOS, s_ble_on = SCAN_RADIOS, s_nmea_pass = false;
// Wardrive stopped (no scanning, no logging). Boards with a screen power on stopped and are
// started by hand (Menu > WARDRIVE, the Live screen's centre button, or `scan` over serial or Bluetooth);
// screenless boards (nodes) start by themselves since nobody can press anything on them, unless
// the profile says `bootstop` (boards always driven from an app, e.g. the BFFB from the Flipper).
#if defined(SIGIL_TFT_DRIVER) || defined(SIGIL_BOOT_STOPPED)
#define BOOT_STOPPED true
#else
#define BOOT_STOPPED false
#endif
static volatile bool s_paused = BOOT_STOPPED;
static volatile int s_screen, s_menu_sel;
static volatile int s_up_sel = UI_UP_ALL;         // Upload screen: which service to send to       // on-device UI state
static volatile int s_log_sel, s_log_top;         // Logs screen: highlighted file, first one listed
static bool s_has_screen;                         // a display started
static volatile bool s_log_detail;                // Logs screen: showing one file
// Opened file's action bar: 0 = BACK / 1 = DELETE, or while confirming 0 = NO / 1 = YES.
static volatile int s_log_act;
static volatile bool s_log_confirm;
static char s_log_note[20];                       // brief message on the list ("DELETED 0020")
static int64_t s_log_note_us;
static volatile bool s_uploading;                // an upload has the radio: no scanning
#define WIFI_ACTIVE (SCAN_RADIOS && s_wifi_on && !s_paused && !s_uploading)
#define BLE_ACTIVE  (SCAN_RADIOS && s_ble_on && !s_paused && !s_uploading)
#ifndef SIGIL_BOARD
#define SIGIL_BOARD "esp32"
#endif
static volatile int s_gps_baud = SIGIL_GPS_BAUD;
static unsigned s_wifi_count, s_ble_count;      // frames / advertisements received
static unsigned s_wifi_uniq, s_ble_uniq;        // distinct devices seen since boot (approximate)
static unsigned s_dropped;                      // lines lost because the host read too slowly
static volatile int s_cur_ch = 1;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static int64_t s_boot_us;

// Per-second activity history for the on-device screen.
static uint16_t s_wifi_rate[UI_HIST], s_ble_rate[UI_HIST];
static unsigned s_wifi_prev, s_ble_prev;

// 2.4 GHz channels everywhere; add common 5 GHz channels on C5.
static const uint8_t CH_2G4[] = {1, 6, 11, 2, 7, 3, 8, 4, 9, 5, 10, 12, 13};
#if HAS_5GHZ
static const uint8_t CH_5G[] = {36, 40, 44, 48, 149, 153, 157, 161, 165};
#endif

// ---- output: callbacks queue whole lines; one low-priority task writes them out ----
// The radio callbacks must never block on the serial port: at 115200 baud a busy room
// produces more text than the port can carry, and a blocked callback stalls the radio.
static RingbufHandle_t s_out;

static void emit(const char *line, int len) {
    if (len <= 0 || !s_out) return;
    if (xRingbufferSend(s_out, line, len, 0) != pdTRUE) {
        portENTER_CRITICAL(&s_mux); s_dropped++; portEXIT_CRITICAL(&s_mux);
    }
}

// A connected phone gets the same status lines as the serial port, minus the per-capture
// lines (wifi/ble/nmea) unless it asked for them with "stream on": those come many times a
// second and would swamp the Bluetooth link.
static void ble_forward(const char *line, int len) {
    static const char P[] = SIGIL_PREFIX;
    const int pl = sizeof P - 1;
    if (len <= pl || memcmp(line, P, pl) != 0) return;     // only status lines, not ESP log output
    const char *j = line + pl; int jl = len - pl;
    if (!ble_ctl_stream() && (!strncmp(j, "{\"t\":\"wifi\"", 11) || !strncmp(j, "{\"t\":\"ble\"", 10) ||
                              !strncmp(j, "{\"t\":\"nmea\"", 11))) return;
    ble_ctl_send(j, jl);
}

static void writer_task(void *arg) {
    (void)arg;
    static char ln[1100]; int ll = 0;                  // the line being assembled for the phone
    for (;;) {
        size_t n = 0;
        char *p = xRingbufferReceiveUpTo(s_out, &n, pdMS_TO_TICKS(200), 1024);
        if (!p) continue;
        fwrite(p, 1, n, stdout);
        fflush(stdout);
        if (ble_ctl_connected()) {
            for (size_t i = 0; i < n; i++) {
                if (p[i] == '\n') { ble_forward(ln, ll); ll = 0; }
                else if (ll < (int)sizeof ln) ln[ll++] = p[i];
            }
        } else ll = 0;
        vRingbufferReturnItem(s_out, p);
    }
}

// ---- repeat suppression ----
// A beaconing AP or advertising tag is heard many times a second. Each device is reported
// when first seen and then at most once per SIGIL_REPORT_MS, so the host still gets fresh
// signal strengths without the stream outrunning the serial port.
#ifndef SIGIL_REPORT_MS
#define SIGIL_REPORT_MS 2000
#endif
#define SEEN_BUCKETS 256
#define SEEN_WAYS    4
typedef struct { uint8_t mac[6]; uint8_t kind; uint8_t used; uint32_t last_ms; } seen_t;
static seen_t s_seen[SEEN_BUCKETS][SEEN_WAYS];

#define SEEN_REPORT 1     // send this sighting to the host
#define SEEN_LOG    2     // offer this sighting to the SD log
// Every reported sighting is offered to the log; storage.c keeps the per-drive table that
// decides which become rows (logdedup.h). This small table only rate-limits, so a device it
// evicts and sees again costs nothing on the card.

// Decides what to do with one sighting. The table is finite, so a device that went quiet
// for a long time can be counted as new again.
static int seen_check(const uint8_t *mac, uint8_t kind, int rssi) {
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    uint32_t h = kind;
    for (int i = 0; i < 6; i++) h = h * 31u + mac[i];
    seen_t *b = s_seen[h % SEEN_BUCKETS];
    (void)rssi;
    int out = 0;
    portENTER_CRITICAL(&s_mux);
    int slot = 0;
    for (int i = 0; i < SEEN_WAYS; i++) {
        if (b[i].used && b[i].kind == kind && memcmp(b[i].mac, mac, 6) == 0) {
            if (now - b[i].last_ms >= SIGIL_REPORT_MS) { out |= SEEN_REPORT | SEEN_LOG; b[i].last_ms = now; }
            portEXIT_CRITICAL(&s_mux);
            return out;
        }
        if (!b[i].used) { slot = i; break; }
        if (b[i].last_ms < b[slot].last_ms) slot = i;      // otherwise evict the stalest
    }
    memcpy(b[slot].mac, mac, 6); b[slot].kind = kind; b[slot].used = 1; b[slot].last_ms = now;
    if (kind == 0) s_wifi_uniq++; else s_ble_uniq++;
    portEXIT_CRITICAL(&s_mux);
    return SEEN_REPORT | SEEN_LOG;
}

// ---- Wi-Fi promiscuous callback: beacons and probe responses only ----
typedef struct __attribute__((packed)) {
    uint16_t fc; uint16_t dur; uint8_t a1[6], a2[6], a3[6]; uint16_t seq;
} wifi_hdr_t;

static void mac_str(const uint8_t *m, char *out) {
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static void wifi_cb(void *buf, wifi_promiscuous_pkt_type_t type) {
    if (type != WIFI_PKT_MGMT || !WIFI_ACTIVE) return;
    const wifi_promiscuous_pkt_t *pkt = buf;
    const uint8_t *p = pkt->payload;
    uint16_t fc = p[0] | (p[1] << 8);
    uint8_t subtype = (fc >> 4) & 0xf;
    // Anti-surveillance matching sees every management frame (probe requests and deauths too).
    detect_wifi_frame(p, pkt->rx_ctrl.sig_len, pkt->rx_ctrl.rssi, pkt->rx_ctrl.channel);
    if (subtype != 8 && subtype != 5) return;        // 8=beacon, 5=probe response
    if (pkt->rx_ctrl.sig_len < 36) return;

    const wifi_hdr_t *h = (const wifi_hdr_t *)p;
    portENTER_CRITICAL(&s_mux); s_wifi_count++; portEXIT_CRITICAL(&s_mux);
    int act = seen_check(h->a3, 0, pkt->rx_ctrl.rssi);
    if (!act) return;
    const uint8_t *fixed = p + 24;                   // mgmt header
    uint16_t caps = fixed[10] | (fixed[11] << 8);
    const uint8_t *tagged = fixed + 12;
    int tlen = pkt->rx_ctrl.sig_len - 24 - 12 - 4;   // minus header, fixed params, FCS
    if (tlen < 0) tlen = 0;

    char ssid[33] = {0};
    for (int i = 0; i + 1 < tlen;) {                 // first SSID element (id 0)
        uint8_t id = tagged[i], el = tagged[i + 1];
        if (i + 2 + el > tlen) break;
        if (id == 0) { int c = el > 32 ? 32 : el; memcpy(ssid, tagged + i + 2, c); ssid[c] = 0; break; }
        i += 2 + el;
    }
    const char *enc = wifi_security(caps, tagged, tlen);

    char mac[18]; mac_str(h->a3, mac);               // BSSID
    sigil_gps_t snap;
    portENTER_CRITICAL(&s_mux); snap = s_fix; portEXIT_CRITICAL(&s_mux);

    if (act & SEEN_LOG) storage_log(false, mac, ssid, enc, pkt->rx_ctrl.channel, pkt->rx_ctrl.rssi, &snap);
    if (act & SEEN_REPORT) {
        char line[320];
        emit(line, sigil_fmt_wifi(line, sizeof line, mac, ssid, pkt->rx_ctrl.channel,
                                 pkt->rx_ctrl.rssi, enc, snap.valid ? &snap : NULL));
        // As a cluster node, also stream this capture to the core (no-op in any other role).
        cluster_feed_wifi(h->a3, ssid, pkt->rx_ctrl.channel, pkt->rx_ctrl.rssi,
                          cl_enc_code(enc), snap.valid ? &snap : NULL);
    }
}

// ---- channel hopping task ----
// Channels set for this board on its own ("chans 1,6,11,36"); empty = hop the band's table.
static uint8_t s_chans[CL_MAX_CHANS];
static volatile int s_chans_n;
static void chans_load(void) {
    nvs_handle_t h; size_t sz = sizeof s_chans;
    if (nvs_open("sigil", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, "chans", s_chans, &sz) == ESP_OK) s_chans_n = (int)sz;
        nvs_close(h);
    }
}
static void chans_save(void) {
    nvs_handle_t h;
    if (nvs_open("sigil", NVS_READWRITE, &h) != ESP_OK) return;
    if (s_chans_n) nvs_set_blob(h, "chans", s_chans, s_chans_n); else nvs_erase_key(h, "chans");
    nvs_commit(h); nvs_close(h);
}
static void emit_chans(void) {
    char line[200];
    int k = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"chans\",\"mode\":\"%s\",\"chans\":[", s_chans_n ? "manual" : "auto");
    for (int i = 0; i < s_chans_n; i++) k += snprintf(line + k, sizeof line - k, "%s%u", i ? "," : "", s_chans[i]);
    k += snprintf(line + k, sizeof line - k, "]}\n");
    emit(line, k);
}

// Build the hop cycle for the current source: a hand-set list (as given), else the band
// table(s), with 1/6/11 visited twice per pass (hop_plan.c).
static int build_hop_cycle(uint8_t *out, int cap) {
    if (s_chans_n) return hop_build_cycle(s_chans, s_chans_n, false, out, cap);
#if HAS_5GHZ
    if (s_band == SIGIL_BAND_5G) return hop_build_cycle(CH_5G, sizeof CH_5G, false, out, cap);
    if (s_band == SIGIL_BAND_DUAL) {
        uint8_t both[HOP_MAX];
        int n = hop_merge(CH_2G4, sizeof CH_2G4, CH_5G, sizeof CH_5G, both, sizeof both);
        return hop_build_cycle(both, n, true, out, cap);
    }
#endif
    return hop_build_cycle(CH_2G4, sizeof CH_2G4, true, out, cap);
}

static void hop_task(void *arg) {
    (void)arg;
    uint8_t cyc[HOP_MAX];
    int cn = 0, i = 0;
    for (;;) {
        // When part of a cluster, the cluster task owns the Wi-Fi channel (a core parks on
        // the home channel; a node hops its assigned slice), so the standalone hopper stands
        // down to avoid fighting it.
        if (cluster_owns_channel()) { s_cur_ch = cluster_home_channel(); cn = 0; vTaskDelay(pdMS_TO_TICKS(HOP_PARK_MS)); continue; }
        if (i >= cn) { cn = build_hop_cycle(cyc, sizeof cyc); i = 0; }   // a new pass picks up list/band changes
        if (cn == 0) { vTaskDelay(pdMS_TO_TICKS(HOP_PARK_MS)); continue; }
        uint8_t ch = cyc[i++];
        if (WIFI_ACTIVE && esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE) == ESP_OK) s_cur_ch = ch;
        // Dwell: a hop time set by hand wins; otherwise by speed (hop_plan.h).
        int dwell = s_hop_ms;
        if (!s_hop_fixed) {
            sigil_gps_t g;
            portENTER_CRITICAL(&s_mux); g = s_fix; portEXIT_CRITICAL(&s_mux);
            dwell = hop_dwell_ms(cn, g.valid, g.speed_mps);
        }
        vTaskDelay(pdMS_TO_TICKS(dwell));
    }
}

// ---- BLE passive scan (NimBLE) ----
#if CONFIG_BT_ENABLED
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"

static int ble_gap_cb(struct ble_gap_event *event, void *arg) {
    (void)arg;
    if (event->type != BLE_GAP_EVENT_DISC || !BLE_ACTIVE) return 0;
    const struct ble_gap_disc_desc *d = &event->disc;
    uint8_t raw[6];
    for (int i = 0; i < 6; i++) raw[i] = d->addr.val[5 - i];
    portENTER_CRITICAL(&s_mux); s_ble_count++; portEXIT_CRITICAL(&s_mux);
    // Another Sigil board (it advertises our control service): not a find, not a tracker, and
    // not worth a row on anyone's card or a record to the core.
    if (sigil_adv_is_board(d->data, d->length_data)) return 0;
    detect_ble_adv(raw, d->data, d->length_data, d->rssi);   // anti-surveillance matching sees every advert
    int act = seen_check(raw, 1, d->rssi);
    if (!act) return 0;
    char mac[18];
    snprintf(mac, sizeof mac, "%02X:%02X:%02X:%02X:%02X:%02X",
             d->addr.val[5], d->addr.val[4], d->addr.val[3], d->addr.val[2], d->addr.val[1], d->addr.val[0]);

    char name[33] = {0};
    struct ble_hs_adv_fields f;
    if (ble_hs_adv_parse_fields(&f, d->data, d->length_data) == 0 && f.name_len) {
        int c = f.name_len > 32 ? 32 : f.name_len;
        memcpy(name, f.name, c); name[c] = 0;
    }
    const char *at = d->addr.type == BLE_ADDR_RANDOM ? "random" : "public";
    sigil_gps_t snap;
    portENTER_CRITICAL(&s_mux); snap = s_fix; portEXIT_CRITICAL(&s_mux);

    if (act & SEEN_LOG) storage_log(true, mac, name, NULL, 0, d->rssi, &snap);
    if (act & SEEN_REPORT) {
        char line[320];
        emit(line, sigil_fmt_ble(line, sizeof line, mac, name, d->rssi, at, snap.valid ? &snap : NULL));
        cluster_feed_ble(raw, name, d->rssi, snap.valid ? &snap : NULL);
    }
    return 0;
}

static void ble_on_sync(void) {
    ble_ctl_on_sync();                // advertise the control service
    if (!SCAN_RADIOS) return;         // LoRa-only: the link, no scan
    struct ble_gap_disc_params p = {0};
    p.passive = 1;                    // never transmit scan requests
    p.filter_duplicates = 0;
    // Listen half the time (50 ms in every 100 ms) so Wi-Fi, which shares the radio,
    // still gets air time.
    p.itvl = 160; p.window = 80;
    ble_gap_disc(BLE_OWN_ADDR_PUBLIC, BLE_HS_FOREVER, &p, ble_gap_cb, NULL);
}
static void ble_host_task(void *param) { (void)param; nimble_port_run(); nimble_port_freertos_deinit(); }
#endif

// ---- upload support: hand the radio over, and give it back ----
static void radio_handover(bool take) {
    cluster_suspend(take);               // the cluster must not touch the radio during an upload
    if (take) {
        s_uploading = true;
        vTaskDelay(pdMS_TO_TICKS(s_hop_ms + 50));       // let the hop task see the flag
        esp_wifi_set_promiscuous(false);
#if CONFIG_BT_ENABLED
        // Bluetooth is shut down completely: the secure connection needs its memory.
        ble_ctl_stop();
        ble_gap_disc_cancel();
        if (nimble_port_stop() == 0) nimble_port_deinit();
#endif
    } else {
        if (SCAN_RADIOS) {                              // LoRa-only boards never capture Wi-Fi
            wifi_promiscuous_filter_t filt = { .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT };
            esp_wifi_set_promiscuous(true);
            esp_wifi_set_promiscuous_filter(&filt);
        }
#if CONFIG_BT_ENABLED
        if (nimble_port_init() == ESP_OK) {
            ble_ctl_register();
            ble_hs_cfg.sync_cb = ble_on_sync;
            nimble_port_freertos_init(ble_host_task);
        }
#endif
        s_uploading = false;
    }
}
// A Bluetooth firmware update (ota.c): Wi-Fi capture, hopping and the board's own Bluetooth scan
// pause so the update link has the radio; Bluetooth stays up.
static void radio_quiet(bool on) {
    cluster_suspend(on);
    if (on) {
        s_uploading = true;
        vTaskDelay(pdMS_TO_TICKS(s_hop_ms + 50));       // let the hop task see the flag
        esp_wifi_set_promiscuous(false);
#if CONFIG_BT_ENABLED
        ble_gap_disc_cancel();
#endif
    } else {
        if (SCAN_RADIOS) {                              // LoRa-only boards never capture Wi-Fi
            wifi_promiscuous_filter_t filt = { .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT };
            esp_wifi_set_promiscuous(true);
            esp_wifi_set_promiscuous_filter(&filt);
        }
        s_uploading = false;
    }
}
static void gps_now(char *out, size_t cap) {
    sigil_gps_t g;
    portENTER_CRITICAL(&s_mux); g = s_fix; portEXIT_CRITICAL(&s_mux);
    if (!g.valid || g.year < 2020) { if (cap) out[0] = 0; return; }   // no current fix: no time rather than an old one
    snprintf(out, cap, "%04d-%02d-%02d %02d:%02d:%02d", g.year, g.mon, g.day, g.hour, g.min, g.sec);
}

// ---- cluster hooks (see cluster.c) ----
static bool cl_get_fix(sigil_gps_t *out) {
    portENTER_CRITICAL(&s_mux); *out = s_fix; portEXIT_CRITICAL(&s_mux);
    return out->valid;
}
static void cl_counts(uint16_t *w, uint16_t *b) {
    portENTER_CRITICAL(&s_mux); unsigned wu = s_wifi_uniq, bu = s_ble_uniq; portEXIT_CRITICAL(&s_mux);
    *w = wu > 65535 ? 65535 : (uint16_t)wu;
    *b = bu > 65535 ? 65535 : (uint16_t)bu;
}
// Core: write one capture received from a node to our SD card. The row is timestamped
// from our own GPS clock; it keeps the node's position if the node had its own fix,
// otherwise it is stamped with our position.
static void cl_store_remote(const cluster_rec_t *r) {
    if (s_paused) return;                            // stopped: nothing is logged, nodes' finds included
    sigil_gps_t snap;
    portENTER_CRITICAL(&s_mux); snap = s_fix; portEXIT_CRITICAL(&s_mux);
    if (r->has_pos) { snap.lat = r->lat_e7 / 1e7; snap.lon = r->lon_e7 / 1e7; snap.valid = true; }
    // A node on older firmware still passes on sightings of our own boards: drop the cluster's own.
    if (cluster_is_member(r->mac)) return;
    char mac[18]; mac_str(r->mac, mac);
    storage_log(r->ble, mac, r->ssid, r->ble ? NULL : cl_enc_name(r->enc), r->channel, r->rssi, &snap);
}
static const cluster_hooks_t s_cl_hooks = {
    .emit = emit, .get_fix = cl_get_fix, .store_remote = cl_store_remote, .counts = cl_counts,
};

// ---- GPS reader ----
// A fix is only used while the receiver keeps confirming it. Without this, losing the fix
// (indoors, a garage) or the GPS going quiet left the last position marked valid, and every
// later row was stamped with that old place and time.
#define GPS_STALE_US (5 * 1000000LL)

// ---- clock from GPS ----
// The ESP has no battery clock, so every boot starts in 1970 and the SD card's files were
// dated 1979/1980. Each fix with a date sets the system clock (FatFs stamps files from it)
// when it is off by 2 s or more. FAT dates carry no zone: Linux reads them as UTC,
// Windows/macOS as local time. The clock runs in SIGIL_TZ, UTC by default, which also
// matches the CSV rows' UTC times. A POSIX TZ
// string such as "PST8PDT,M3.2.0,M11.1.0" gives local dates for Windows/macOS instead.
#ifndef SIGIL_TZ
#define SIGIL_TZ "UTC0"
#endif
static void clock_from_gps(const sigil_gps_t *g) {
    int64_t t = nmea_epoch(g);
    if (t < 0) return;
    struct timeval now; gettimeofday(&now, NULL);
    int64_t d = t - (int64_t)now.tv_sec;
    if (d > -2 && d < 2) return;
    struct timeval tv = { .tv_sec = (time_t)t, .tv_usec = 0 };
    settimeofday(&tv, NULL);
    static bool told;
    if (!told) { told = true; ESP_LOGI("clock", "set from GPS: %04d-%02d-%02d %02d:%02d:%02d UTC",
                                       g->year, g->mon, g->day, g->hour, g->min, g->sec); }
}
#if HAS_GPS                                      // the reader's helpers: only on boards with a GPS
static int64_t s_fix_us;                         // when the last valid fix arrived
static bool gps_fix_cb(const sigil_gps_t *g, void *ctx) {
    (void)ctx;
    static int64_t lock_start;                      // when the current unbroken fix began
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    if (!(s_fix_src == FIX_OWN && s_fix.valid)) lock_start = now;
    s_fix = *g;
    int64_t held = (now - lock_start) / 1000000;
    s_fix.held_s = held > 65535 ? 65535 : (uint16_t)held;
    s_fix_us = now; s_fix_src = FIX_OWN;
    portEXIT_CRITICAL(&s_mux);
    if (g->valid) clock_from_gps(g);
    char line[200];
    emit(line, sigil_fmt_gps(line, sizeof line, g));
    return true;
}
#endif

// The GPS port is not taken on trust. Pins and baud rates in boards.conf come from other
// firmware and are not checked on every board, and some modules are left at another rate by
// the last firmware that ran. So if no well-formed NMEA arrives, the reader steps through
// the usual baud rates, then tries the board's TX pin as the receive pin (TX/RX swapped in
// the wiring notes), until a receiver answers. What worked is saved and tried first next boot.
#define GPS_PROBE_MS   2500                      // listen this long on each setting
#define GPS_QUIET_MS   10000                     // a working receiver silent this long: search again
static volatile bool s_gps_data;                 // well-formed NMEA is arriving
static volatile int s_gps_view;                  // satellites in view (GSV)
static volatile int s_gps_rx_pin = SIGIL_GPS_RX_PIN;
static volatile bool s_gps_probe;                // host asked to search again

#if SIGIL_GPS_RX_PIN >= 0
static const int GPS_BAUDS[] = { 115200, 9600, 38400, 57600, 230400, 460800, 4800 };
#define GPS_NBAUD ((int)(sizeof GPS_BAUDS / sizeof GPS_BAUDS[0]))
static void gps_save(int pin, int baud) {
    nvs_handle_t h;
    if (nvs_open("sigil", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i32(h, "gps_pin", pin); nvs_set_i32(h, "gps_baud", baud); nvs_commit(h); nvs_close(h);
    }
}
static void gps_load(int *pin, int *baud) {
    nvs_handle_t h; int32_t p = *pin, b = *baud;
    if (nvs_open("sigil", NVS_READONLY, &h) == ESP_OK) { nvs_get_i32(h, "gps_pin", &p); nvs_get_i32(h, "gps_baud", &b); nvs_close(h); }
    if (p == SIGIL_GPS_RX_PIN || p == SIGIL_GPS_TX_PIN) *pin = p;   // only pins this board allows
    if (b >= 1200 && b <= 921600) *baud = b;
}
#endif
static void gps_emit_status(const char *ev) {
    char line[200];
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"gpsstat\",\"ev\":\"%s\",\"data\":%s,\"rx\":%d,\"baud\":%d,"
                     "\"lines\":%u,\"view\":%d,\"fix\":%s,\"src\":\"%s\"}\n", ev, s_gps_data ? "true" : "false", s_gps_rx_pin, s_gps_baud,
                     s_nmea.lines, s_gps_view, s_fix.valid ? "true" : "false",
                     s_fix_src == FIX_OWN ? "gps" : s_fix_src == FIX_PHONE ? "phone" : "none");
    emit(line, n);
}

#if HAS_GPS
// Text from the receiver, whichever way it came: passed on to the host if asked, then parsed.
static char s_raw[100]; static size_t s_rawlen;  // current sentence, for passthrough
static void gps_take(const uint8_t *rx, int n) {
    for (int i = 0; i < n && s_nmea_pass; i++) {   // raw passthrough: host logs the track
        if (rx[i] == '\n' || rx[i] == '\r') {
            if (s_rawlen) { s_raw[s_rawlen] = 0; char l[200]; emit(l, sigil_fmt_nmea(l, sizeof l, s_raw)); s_rawlen = 0; }
        } else if (s_rawlen < sizeof s_raw - 1) s_raw[s_rawlen++] = (char)rx[i];
    }
    nmea_feed(&s_nmea, (const char *)rx, n, gps_fix_cb, NULL);
}
// Stops using a fix the receiver no longer confirms.
static void gps_expire(int64_t now) {
    bool lost = false;
    portENTER_CRITICAL(&s_mux);
    if (s_fix_src == FIX_OWN && s_fix.valid && (!s_nmea.fix.valid || now - s_fix_us > GPS_STALE_US)) {
        s_fix.valid = false; s_fix.fix = 0; s_fix_src = FIX_NONE; lost = true;
    }
    portEXIT_CRITICAL(&s_mux);
    if (lost) {                                 // tell the host the fix is gone
        sigil_gps_t g;
        portENTER_CRITICAL(&s_mux); g = s_fix; portEXIT_CRITICAL(&s_mux);
        char line[200];
        emit(line, sigil_fmt_gps(line, sizeof line, &g));
    }
}
#endif

#ifdef SIGIL_GPS_LC76G
static void emit_info(void);
// The I2C receiver: no pins or baud rates to search, gps_i2c.c looks for it and reads it.
static void gps_i2c_loop(void) {
    static uint8_t rx[LC76G_READ_MAX];
    unsigned seen = 0;
    int64_t last_data = 0;
    bool fitted = false;
    nmea_init(&s_nmea);
    for (;;) {
        if (s_gps_probe) { s_gps_probe = false; gps_i2c_rescan(); }
        int n = gps_i2c_read(rx, sizeof rx);
        if (n == LC76G_SKIPPED) { s_nmea.len = 0; s_rawlen = 0; }   // the rest of that sentence is gone
        if (n > 0) gps_take(rx, n);
        int64_t now = esp_timer_get_time();
        if (gps_i2c_present() != fitted) { fitted = !fitted; emit_info(); }   // Rune shows "no GPS on board" from this
        if (s_nmea.lines != seen) {
            seen = s_nmea.lines; last_data = now;
            if (!s_gps_data) { s_gps_data = true; gps_emit_status("found"); }
        }
        s_gps_view = nmea_in_view(&s_nmea);
        if (s_gps_data && now - last_data > GPS_QUIET_MS * 1000LL) {
            s_gps_data = false;
            memset(s_nmea.view, 0, sizeof s_nmea.view);
            gps_emit_status("lost");
        }
        gps_expire(now);
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
#endif

static void gps_task(void *arg) {
    (void)arg;
#ifdef SIGIL_GPS_LC76G
    gps_i2c_loop();
#elif SIGIL_GPS_RX_PIN >= 0
    int pin = SIGIL_GPS_RX_PIN, baud = s_gps_baud;
    gps_load(&pin, &baud);
    s_gps_rx_pin = pin; s_gps_baud = baud;
    uart_config_t uc = { .baud_rate = baud, .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT };
    uart_driver_install(SIGIL_GPS_UART, 1024, 0, 0, NULL, 0);
    uart_param_config(SIGIL_GPS_UART, &uc);
    // TX only on the board's own pins; when listening on the TX pin, transmit nowhere.
    uart_set_pin(SIGIL_GPS_UART, pin == SIGIL_GPS_RX_PIN ? SIGIL_GPS_TX_PIN : -1, pin, -1, -1);
    nmea_init(&s_nmea);
    static uint8_t rx[256];
    int cur_baud = baud;
    // Search order: every baud on the RX pin, then every baud on the TX pin.
    const int npins = SIGIL_GPS_TX_PIN >= 0 && SIGIL_GPS_TX_PIN != SIGIL_GPS_RX_PIN ? 2 : 1;
    int step = -1;                                // position in the search; -1 = saved/default setting
    unsigned seen = 0;
    int64_t last_data = 0, since = esp_timer_get_time();
    bool locked = false;
    for (;;) {
        if (s_gps_baud != cur_baud) {             // the host set a rate: try it now, search from there
            uart_set_baudrate(SIGIL_GPS_UART, s_gps_baud); cur_baud = s_gps_baud;
            since = esp_timer_get_time(); locked = false;
        }
        int n = uart_read_bytes(SIGIL_GPS_UART, rx, sizeof rx, pdMS_TO_TICKS(200));
        gps_take(rx, n);
        int64_t now = esp_timer_get_time();
        if (s_nmea.lines != seen) {               // the receiver is talking on this setting
            seen = s_nmea.lines; last_data = now;
            if (!locked) {
                locked = true; s_gps_data = true;
                gps_save(pin, cur_baud);
                gps_emit_status("found");
            }
        }
        s_gps_view = nmea_in_view(&s_nmea);
        if (locked && now - last_data > GPS_QUIET_MS * 1000LL) {   // went quiet: unplugged, or reset to another rate
            locked = false; s_gps_data = false; since = now;
            memset(s_nmea.view, 0, sizeof s_nmea.view);
            gps_emit_status("lost");
        }
        if (s_gps_probe) { s_gps_probe = false; locked = false; s_gps_data = false; since = now - GPS_PROBE_MS * 1000LL; }
        if (!locked && now - since > GPS_PROBE_MS * 1000LL) {     // nothing here: next setting
            step = (step + 1) % (GPS_NBAUD * npins);
            pin = step / GPS_NBAUD ? SIGIL_GPS_TX_PIN : SIGIL_GPS_RX_PIN;
            cur_baud = GPS_BAUDS[step % GPS_NBAUD];
            uart_set_pin(SIGIL_GPS_UART, pin == SIGIL_GPS_RX_PIN ? SIGIL_GPS_TX_PIN : -1, pin, -1, -1);
            uart_set_baudrate(SIGIL_GPS_UART, cur_baud);
            uart_flush_input(SIGIL_GPS_UART);
            s_nmea.len = 0;
            s_gps_rx_pin = pin; s_gps_baud = cur_baud;
            since = now;
        }
        gps_expire(now);
    }
#else
    vTaskDelete(NULL);
#endif
}

// ---- host command reader (stdin over USB serial) ----
static void save_band(int b) {
    nvs_handle_t h;
    if (nvs_open("sigil", NVS_READWRITE, &h) == ESP_OK) { nvs_set_i32(h, "band", b); nvs_commit(h); nvs_close(h); }
}
// Band a board scans until one is saved (boards.conf "band" column).
#ifndef SIGIL_DEFAULT_BAND
#define SIGIL_DEFAULT_BAND SIGIL_BAND_2G4
#endif
static int load_band(void) {
    nvs_handle_t h; int32_t b = SIGIL_DEFAULT_BAND;
    if (nvs_open("sigil", NVS_READONLY, &h) == ESP_OK) { nvs_get_i32(h, "band", &b); nvs_close(h); }
#if !HAS_5GHZ
    b = SIGIL_BAND_2G4;                              // no 5 GHz radio: whatever was asked for
#endif
    return b >= SIGIL_BAND_2G4 && b <= SIGIL_BAND_DUAL ? b : SIGIL_DEFAULT_BAND;
}

// Start or stop the wardrive. Each start after a stop begins a new log file, so every run is
// its own file; tells a connected host.
static void drive_set(bool run) {
    if (run == !s_paused) return;
    if (run) storage_new_file();
    s_paused = !run;
    char line[64];
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"drive\",\"run\":%s}\n", run ? "true" : "false");
    emit(line, n);
}

// Start / stop from the board's own screen and buttons. On autostart-with-core boards the
// device can start the wardrive but not stop it (a host `stop` can); elsewhere it toggles.
static void ui_drive_toggle(void) {
#ifdef SIGIL_AUTOSTART_CORE
    if (!s_paused) return;
#endif
    drive_set(s_paused);
}

static void apply_cmd(const sigil_cmd_t *c) {
    char line[256];
    switch (c->kind) {
        case SIGIL_CMD_SCAN: s_wifi_on = SCAN_RADIOS && c->wifi; s_ble_on = SCAN_RADIOS && c->ble; drive_set(true); break;
        case SIGIL_CMD_STOP: drive_set(false); break;
        case SIGIL_CMD_BAND: s_band = c->band; save_band(c->band); break;
        case SIGIL_CMD_HOP:  if (c->hop_ms >= 50 && c->hop_ms <= 2000) { s_hop_ms = c->hop_ms; s_hop_fixed = true; } break;
        case SIGIL_CMD_GPSBAUD: s_gps_baud = c->gps_baud; break;
        case SIGIL_CMD_NMEA_PASS: s_nmea_pass = c->on; break;
        case SIGIL_CMD_ID:
            emit(line, sigil_fmt_hello(line, sizeof line, FW_VERSION, CHIP_NAME, s_band, gps_fitted()));
            return;
        default: return;
    }
    emit(line, sigil_fmt_hello(line, sizeof line, FW_VERSION, CHIP_NAME, s_band, gps_fitted()));
}

// SD card state for the host: `sd` (bare word) asks for it; it is also sent with each stat.
static void emit_sd(bool with_row) {
    static const char *const names[] = { "none", "ready", "logging", "error" };
    int st, file; unsigned rows;
    storage_status(&st, &file, &rows);
    if (st == STORAGE_NONE && !with_row) return;
    char line[420];
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"sd\",\"state\":\"%s\",\"on\":%s,\"file\":%d,\"rows\":%u",
                     names[st & 3], storage_enabled() ? "true" : "false", file, rows);
    if (with_row) {
        char last[256], q[300];
        storage_last_row(last, sizeof last);
        if (sigil_json_quote(q, sizeof q, last) > 0) n += snprintf(line + n, sizeof line - n, ",\"last\":%s", q);
    }
    n += snprintf(line + n, sizeof line - n, "}\n");
    emit(line, n);
}

// `set <key> <value>` stores an upload setting (wifi_ssid, wifi_pass, wigle_name,
// wigle_token, wdg_key, wardrift_key) in the card's settings file; an empty value clears
// it. The reply names the key
// and never repeats the value.
static void cmd_set(char *arg) {
    char *val = strchr(arg, ' ');
    if (val) *val++ = 0; else val = "";
    int r = upload_set(arg, val);
    char line[96];
    int n = r == 0 ? snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"cfg\",\"ok\":false,\"err\":\"unknown key\"}\n")
                   : snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"cfg\",\"key\":\"%s\",\"ok\":%s,\"set\":%s}\n",
                              arg, r > 0 ? "true" : "false", r > 0 && *val ? "true" : "false");
    emit(line, n);
}
// `upload` sends to every service with a key; `upload wigle|wdg|wardrift` to one;
// `upload retry` / `upload retry wigle|wdg|wardrift` resend only the files whose last
// upload failed; `upload test` joins the network and checks the keys without sending;
// `upload status` only reports.
static void cmd_upload(const char *arg) {
    while (*arg == ' ') arg++;
    unsigned mask = 0, flags = 0;
    if (!strncmp(arg, "retry", 5) && (arg[5] == 0 || arg[5] == ' ')) {
        flags = UPLOAD_RETRY;
        for (arg += 5; *arg == ' '; arg++) {}
    }
    // "upload <service> <n>" sends only log file n to that service.
    char word[16] = ""; int file = 0;
    sscanf(arg, "%15s %d", word, &file);
    if (!*arg) mask = 0;
    else if (!strcmp(word, "wigle")) mask = 1u << UP_WIGLE;
    else if (!strcmp(word, "wdg")) mask = 1u << UP_WDG;
    else if (!strcmp(word, "wardrift")) mask = 1u << UP_WARDRIFT;
    else if (!strcmp(word, "test") && !flags) mask = UPLOAD_TEST;
    else { upload_emit_status(); return; }
    bool ok = file > 0 && !flags && mask != UPLOAD_TEST ? upload_start_file(mask, file) : upload_start(mask | flags);
    if (!ok) upload_emit_status();
}

// `role` reports the cluster role; `role off|core|node` changes it (saved in NVS);
// `cluster` reports link status. The reply is a cluster status line.
static void cmd_cluster(const char *arg) {
    while (*arg == ' ') arg++;
    if (!strcmp(arg, "off")) cluster_set_role(CLUSTER_OFF);
    else if (!strcmp(arg, "core")) cluster_set_role(CLUSTER_CORE);
    else if (!strcmp(arg, "node")) cluster_set_role(CLUSTER_NODE);
    cluster_stat_t st;
    cluster_stat(&st);
    const char *rn = st.role == CLUSTER_CORE ? "core" : st.role == CLUSTER_NODE ? "node" : "off";
    char line[400];
    int n = snprintf(line, sizeof line,
        SIGIL_PREFIX "{\"t\":\"cluster\",\"id\":\"%s\",\"role\":\"%s\",\"linked\":%s,\"nodes\":%u,\"home\":%u,"
        "\"rx\":%u,\"tx\":%u,\"drop\":%u",
        st.self_id, rn, st.linked ? "true" : "false", st.node_count, st.home_ch, st.rx_recs, st.tx_recs, st.tx_drops);
    if (st.core_id[0]) n += snprintf(line + n, sizeof line - n, ",\"core\":\"%s\"", st.core_id);
    if (st.role == CLUSTER_CORE) {                  // the linked nodes: ID, records, seconds since heard
        cluster_node_info_t nl[CL_MAX_NODES];
        int k = cluster_nodes(nl, CL_MAX_NODES);
        n += snprintf(line + n, sizeof line - n, ",\"list\":[");
        for (int i = 0; i < k && n < (int)sizeof line - 48; i++)
            n += snprintf(line + n, sizeof line - n, "%s{\"id\":\"%s\",\"rx\":%u,\"age\":%u}", i ? "," : "", nl[i].id, nl[i].rx_recs, nl[i].age_s);
        n += snprintf(line + n, sizeof line - n, "]");
    }
    n += snprintf(line + n, sizeof line - n, "}\n");
    emit(line, n);
}

// What the status LED should show (status_led.c calls this ~20 times a second).
static void led_state(led_state_t *o) {
    upload_status_t up; upload_status(&up);
    cluster_stat_t cl; cluster_stat(&cl);
    if (up.state == UPLOAD_WIFI || up.state == UPLOAD_SENDING) o->status = LED_ST_UPLOAD;
    else if (s_paused) o->status = LED_ST_PAUSED;
    else if (cl.role == CLUSTER_CORE) o->status = LED_ST_CORE;
    else if (cl.role == CLUSTER_NODE) o->status = cl.linked ? LED_ST_NODE_PAIRED : LED_ST_NODE_SEARCH;
    else o->status = LED_ST_SOLO;
    battery_t b; battery_get(&b);
    o->batt_present = b.present; o->batt_pct = b.pct; o->charging = b.charging;
#ifdef SIGIL_LED_BREATHE
    o->breathe = true;
#endif
}

static void emit_battery(void) {
    battery_t b; battery_get(&b);
    char line[120];
    int n = b.present
        ? snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"batt\",\"present\":true,\"pct\":%d,\"mv\":%d,\"charging\":%s}\n",
                   b.pct, b.mv, b.charging ? "true" : "false")
        : snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"batt\",\"present\":false,\"mv\":%d}\n", b.mv);
    emit(line, n);
}

// Internal RAM: free now, the lowest it has been since boot, and the largest single block
// (what a big allocation such as a TLS session or the BLE stack can actually get).
static void emit_mem(void) {
    char line[200];
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"mem\",\"free\":%u,\"min\":%u,\"largest\":%u,\"psram\":%u}\n",
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                     (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    emit(line, n);
}

// "fix <lat> <lon> <alt_m> <accuracy_m> <unix_seconds>": the phone's position, sent about
// once a second by a connected phone or computer. Ignored while the board's own GPS has a fix.
static void cmd_fix(const char *a) {
    double lat, lon, alt, acc; long long t;
    if (sscanf(a, "%lf %lf %lf %lf %lld", &lat, &lon, &alt, &acc, &t) != 5) return;
    if (lat < -90 || lat > 90 || lon < -180 || lon > 180 || (lat == 0 && lon == 0) || t < 1577836800LL) return;   // 2020+
    sigil_gps_t g = { 0 };
    g.lat = lat; g.lon = lon; g.alt = alt; g.valid = true; g.fix = 3;
    g.hdop = acc > 0 ? acc / 5.0 : 0;                 // rough: phones report metres, not DOP
    time_t tt = (time_t)t; struct tm tm; gmtime_r(&tt, &tm);
    g.year = tm.tm_year + 1900; g.mon = tm.tm_mon + 1; g.day = tm.tm_mday;
    g.hour = tm.tm_hour; g.min = tm.tm_min; g.sec = tm.tm_sec;
    static int64_t lock_start;                      // when the phone's current unbroken fix began
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_mux);
    if (!(s_fix_src == FIX_OWN && s_fix.valid)) {
        if (!(s_fix_src == FIX_PHONE && s_fix.valid)) lock_start = now;
        int64_t held = (now - lock_start) / 1000000;
        g.held_s = held > 65535 ? 65535 : (uint16_t)held;
        s_fix = g; s_fix_src = FIX_PHONE; s_phone_us = now;
    }
    portEXIT_CRITICAL(&s_mux);
    clock_from_gps(&g);                             // the phone's clock is good even when our GPS has the fix
}

// "assign <ID> auto|1,6,11": a core's channel plan for one node.
static void cmd_assign(char *a) {
    static const char *const why[] = { "", "not a core", "no such node", "bad channel list" };
    char *sp = strchr(a, ' ');
    int r = sp ? (*sp = 0, cluster_assign_set(a, sp + 1)) : CL_ASSIGN_BAD_LIST;
    if (r == CL_ASSIGN_OK) { cluster_emit_assign(); return; }
    char line[120];
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"assign\",\"ok\":false,\"why\":\"%s\"}\n", why[r]);
    emit(line, n);
}
// "chans auto|1,6,11,36": this board's own channels when it is not in a cluster.
static void cmd_chans(const char *a) {
    uint8_t ch[CL_MAX_CHANS];
    int n = strcmp(a, "auto") ? cl_parse_chans(a, ch) : 0;
    if (n < 0) { char line[80]; int k = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"chans\",\"ok\":false}\n"); emit(line, k); return; }
    for (int i = 0; i < n; i++) if (ch[i] > 14 && !HAS_5GHZ) { n = -1; break; }    // no 5 GHz radio
    if (n < 0) return;
    memcpy(s_chans, ch, n); s_chans_n = n;
    chans_save();
    emit_chans();
}

// What this board is, for a connected phone or computer: type, ID, firmware and which parts it has.
#ifdef SIGIL_BUNDLE
#include "esp_ota_ops.h"
// T-Dongle bundle: sigil-sense and Rune Link share the flash (app partitions "sigil" and
// "runelink"). "mode link" switches to Rune Link, the BLE relay for Rune: boot it, restart.
static void switch_to_link(void) {
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, "runelink");
    esp_err_t e = p ? esp_ota_set_boot_partition(p) : ESP_ERR_NOT_FOUND;
    char line[96];
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"mode\",\"to\":\"link\",\"ok\":%s}\n", e == ESP_OK ? "true" : "false");
    emit(line, n);
    if (e != ESP_OK) { ESP_LOGE("mode", "no Rune Link partition (%s)", esp_err_to_name(e)); return; }
    vTaskDelay(pdMS_TO_TICKS(300));
    esp_restart();
}
#define SIGIL_BUNDLE_JSON ",\"bundle\":true"
#else
#define SIGIL_BUNDLE_JSON ""
#endif
// Which build is running (first 16 hex of its ELF SHA-256): Rune compares it with the image it has.
static const char *app_id(void) {
    static char id[17];
    if (!id[0]) esp_app_get_elf_sha256(id, sizeof id);
    return id;
}
// The flash has a spare app slot, so over-the-air updates work (not on the old one-slot layout).
static bool ota_slots(void) {
#ifdef SIGIL_BUNDLE
    return false;                                   // the bundle's other slot holds Rune Link
#else
    return esp_ota_get_next_update_partition(NULL) != NULL;
#endif
}
static void emit_info(void) {
    cluster_stat_t cl; cluster_stat(&cl);
    static const char *const role[] = { "off", "core", "node" };
    static const char *const band[] = { "2g4", "5g", "dual" };
    char line[400];
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"info\",\"board\":\"%s\",\"id\":\"%s\",\"fw\":\"%s\",\"chip\":\"%s\","
        "\"screen\":%s,\"sd\":%s,\"gps\":%s,\"5g\":%s,\"band\":\"%s\",\"role\":\"%s\",\"pair_open\":%s,\"app\":\"%s\",\"ota\":%s" SIGIL_BUNDLE_JSON "}\n",
        SIGIL_BOARD, cl.self_id, FW_VERSION, CHIP_NAME, s_has_screen ? "true" : "false",
        storage_present() ? "true" : "false", gps_fitted() ? "true" : "false", HAS_5GHZ ? "true" : "false",
        band[s_band % 3], role[cl.role % 3], ble_ctl_pairing_open() ? "true" : "false", app_id(), ota_slots() ? "true" : "false");
    emit(line, n);
}

// One command line, from the serial console or the phone (Bluetooth): the same commands
// either way. The phone's arrive on the ble_cmd task.
static void handle_line(char *line) {
                sigil_cmd_t c;
                if (!strcmp(line, "sd")) emit_sd(true);
                else if (!strncmp(line, "set ", 4)) cmd_set(line + 4);
                else if (!strcmp(line, "upload") || !strncmp(line, "upload ", 7)) cmd_upload(line + 6);
                else if (!strcmp(line, "logs")) upload_emit_logs();
                else if (!strncmp(line, "logget ", 7)) { char *e; long no = strtol(line + 7, &e, 10); upload_emit_log_get((int)no, strtol(e, NULL, 10)); }
                else if (!strncmp(line, "log ", 4)) upload_emit_log(atoi(line + 4));
                else if (!strncmp(line, "logdel ", 7)) upload_emit_log_delete(atoi(line + 7));
                else if (!strcmp(line, "cluster")) cmd_cluster("");
                else if (!strcmp(line, "gps")) gps_emit_status("status");
                else if (!strcmp(line, "gps scan")) s_gps_probe = true;
                else if (!strcmp(line, "batt")) emit_battery();
                else if (!strcmp(line, "mem")) emit_mem();
                else if (!strcmp(line, "info")) emit_info();
                else if (!strcmp(line, "ota") || !strncmp(line, "ota ", 4)) ota_command(line + 3);
#ifdef SIGIL_BUNDLE
                else if (!strcmp(line, "mode link")) switch_to_link();
#endif
                else if (!strcmp(line, "lora") || !strncmp(line, "lora ", 5)) lora_command(line + 4);
                else if (!strcmp(line, "detect") || !strncmp(line, "detect ", 7) || !strcmp(line, "watch") || !strncmp(line, "watch ", 6)) detect_command(line);
                else if (!strncmp(line, "fix ", 4)) cmd_fix(line + 4);
                else if (!strcmp(line, "assign")) cluster_emit_assign();
                else if (!strncmp(line, "assign ", 7)) cmd_assign(line + 7);
                else if (!strcmp(line, "chans")) emit_chans();
                else if (!strncmp(line, "chans ", 6)) cmd_chans(line + 6);
                else if (!strcmp(line, "bonds")) ble_ctl_emit_bonds(emit);
                else if (!strcmp(line, "unpair")) { ble_ctl_unpair_all(); ble_ctl_emit_bonds(emit); }
                else if (!strcmp(line, "stream on")) ble_ctl_set_stream(true);
                else if (!strcmp(line, "stream off")) ble_ctl_set_stream(false);
                else if (!strncmp(line, "role", 4) && (line[4] == 0 || line[4] == ' ')) cmd_cluster(line + 4);
                else if (sigil_parse_cmd(line, &c)) apply_cmd(&c);
}

static void stdin_task(void *arg) {
    (void)arg;
    char line[280]; size_t len = 0; int ch;
    for (;;) {
        ch = getchar();
        if (ch == EOF) { vTaskDelay(pdMS_TO_TICKS(20)); continue; }   // only if the driver is absent
        if (ch == '\n' || ch == '\r') {
            if (len) { line[len] = 0; handle_line(line); len = 0; }
        } else if (len < sizeof line - 1) {
            line[len++] = (char)ch;
        } else len = 0;
    }
}

static void stat_task(void *arg) {
    (void)arg;
    for (unsigned tick = 1;; tick++) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        storage_set_node(cluster_role() == CLUSTER_NODE);   // node logs get the "*" duplicate mark
        portENTER_CRITICAL(&s_mux);
        if (s_fix_src == FIX_PHONE && esp_timer_get_time() - s_phone_us > PHONE_STALE_US) {
            s_fix.valid = false; s_fix.fix = 0; s_fix_src = FIX_NONE;     // the phone went quiet
        }
        portEXIT_CRITICAL(&s_mux);
        portENTER_CRITICAL(&s_mux);
        unsigned w = s_wifi_count, b = s_ble_count;
        memmove(s_wifi_rate, s_wifi_rate + 1, sizeof s_wifi_rate - sizeof s_wifi_rate[0]);
        memmove(s_ble_rate, s_ble_rate + 1, sizeof s_ble_rate - sizeof s_ble_rate[0]);
        unsigned dw = w - s_wifi_prev, db = b - s_ble_prev;
        s_wifi_rate[UI_HIST - 1] = dw > 65535 ? 65535 : dw;
        s_ble_rate[UI_HIST - 1] = db > 65535 ? 65535 : db;
        s_wifi_prev = w; s_ble_prev = b;
        portEXIT_CRITICAL(&s_mux);
#ifdef SIGIL_AUTOSTART_CORE
        // This board starts itself the first time it pairs with a core, then keeps going
        // (only a host `stop` stops it). Once per boot, so a host's stop is respected.
        {
            static bool done;
            cluster_stat_t cs; cluster_stat(&cs);
            if (!done && cs.role == CLUSTER_NODE && cs.linked) { done = true; drive_set(true); }
        }
#endif
        if (tick % 3 == 0) {
            char line[128];
            unsigned up = (unsigned)((esp_timer_get_time() - s_boot_us) / 1000000);
            emit(line, sigil_fmt_stat(line, sizeof line, w, b, up, s_cur_ch, !s_paused));
            emit_sd(false);
        }
    }
}

// "2026-11-15 00:12:01" -> "11-15 00:12"; empty if the time is not known.
static void short_time(char *out, size_t cap, const char *when) {
    if (strlen(when) >= 16) snprintf(out, cap, "%.11s", when + 5); else if (cap) out[0] = 0;
}

// Logs screen: the visible part of the file list, and the opened file if there is one.
static void ui_stats_logs(ui_stats_t *u) {
    upload_logs_sum_t sum;
    upload_log_t rows[UI_LOG_ROWS];
    upload_logs(0, NULL, 0, &sum);
    int sel = s_log_sel, top = s_log_top;
    if (sel >= sum.total) sel = sum.total - 1;
    if (sel < 0) sel = 0;
    if (top > sel) top = sel;
    if (top < sel - UI_LOG_ROWS + 1) top = sel - UI_LOG_ROWS + 1;
    s_log_sel = sel; s_log_top = top;
    u->log_total = sum.total; u->log_err = sum.errors; u->log_wait = sum.waiting;
    u->log_sel = sel; u->log_top = top;
    u->log_n = upload_logs(top, rows, UI_LOG_ROWS, NULL);
    for (int i = 0; i < u->log_n; i++) {
        u->log_row[i].no = rows[i].no; u->log_row[i].bytes = rows[i].bytes; u->log_row[i].node = rows[i].node;
        for (int k = 0; k < 3; k++) u->log_row[i].st[k] = rows[i].st[k];
    }
    u->log_detail = s_log_detail;
    u->log_act = s_log_act; u->log_confirm = s_log_confirm;
    if (s_log_note[0] && esp_timer_get_time() - s_log_note_us < 3000000LL) strlcpy(u->log_note, s_log_note, sizeof u->log_note);
    if (!s_log_detail) return;
    static upload_log_detail_t d;                   // only the display task comes through here
    upload_log_detail(&d);
    upload_log_t opened;                            // the list entry of the open file, for its node mark
    u->log_d_node = upload_logs(s_log_sel, &opened, 1, NULL) == 1 && opened.node && opened.no == d.no;
    u->log_d_no = d.no; u->log_d_bytes = d.bytes; u->log_d_rows = d.rows; u->log_d_loading = !d.loaded;
    short_time(u->log_d_date, sizeof u->log_d_date, d.first);
    for (int k = 0; k < 3; k++) {
        char *note = u->log_d_note[k];
        size_t cap = sizeof u->log_d_note[k];
        u->log_d_st[k] = d.svc[k].state;
        note[0] = 0;
        if (d.svc[k].state == UPLOG_SENT) short_time(note, cap, d.svc[k].when);
        else if (d.svc[k].state == UPLOG_ERROR && d.svc[k].result[0]) {
            const char *r = d.svc[k].result;
            if (!strcmp(r, "bad_key")) snprintf(note, cap, "BAD KEY %d", d.svc[k].http);
            else if (!strcmp(r, "too_big")) snprintf(note, cap, "TOO BIG");
            else if (!strcmp(r, "rate_limited")) snprintf(note, cap, "RATE LIMITED");
            else if (d.svc[k].http > 0) snprintf(note, cap, "HTTP %d", d.svc[k].http);
            else snprintf(note, cap, "NO CONNECTION");
        }
    }
}

// Logs screen: shows the highlighted file's details.
static void log_open_selected(void) {
    upload_log_t e;
    if (upload_logs(s_log_sel, &e, 1, NULL) != 1) return;
    upload_log_open(e.no);
    s_log_detail = true;
    s_log_act = 0; s_log_confirm = false;
}

// The opened file's action: BACK, or DELETE behind a NO/YES confirmation (NO first).
static void log_action(void) {
    if (!s_log_confirm) {
        if (s_log_act == 0) s_log_detail = false;           // BACK
        else { s_log_confirm = true; s_log_act = 0; }       // DELETE: ask first, NO selected
        return;
    }
    s_log_confirm = false;
    if (s_log_act == 0) { s_log_act = 1; return; }          // NO: back to the file, DELETE still selected
    upload_log_t e;
    if (upload_logs(s_log_sel, &e, 1, NULL) != 1) { s_log_detail = false; return; }
    int r = upload_log_delete(e.no);
    static const char *const why[] = { "DELETED %04d", "UPLOAD RUNNING", "NO SD CARD", "FILE GONE", "DELETE FAILED" };
    snprintf(s_log_note, sizeof s_log_note, why[r], e.no % 10000);
    s_log_note_us = esp_timer_get_time();
    if (r == UPDEL_OK || r == UPDEL_MISSING) s_log_detail = false;   // back to the list
}

// Snapshot for the on-device screen.
// Screen lock state (see ui_touch below).
#define DOUBLE_TAP_US  (400 * 1000LL)
#define UNLOCK_TAPS    5
#define UNLOCK_GAP_US  (1500 * 1000LL)
#define LOCK_HINT_US   (2500 * 1000LL)
static bool s_locked;
static int s_unlock_n;
static int64_t s_unlock_last_us, s_lock_hint_us;
static int s_lock_msg;                               // what the hint shows: UI_LOCK_*
static void ui_touch_tick(void);
static void ui_stats(ui_stats_t *u) {
    ui_touch_tick();
    u->locked = s_locked; u->unlock_n = s_unlock_n;
    u->pair_code = ble_ctl_passkey();
    u->pair_confirm = ble_ctl_comparing();
    u->lock_msg = esp_timer_get_time() - s_lock_hint_us < LOCK_HINT_US ? s_lock_msg : UI_LOCK_NONE;
    uint16_t wr[UI_HIST], br[UI_HIST];
    portENTER_CRITICAL(&s_mux);
    u->wifi_uniq = s_wifi_uniq; u->wifi_pkts = s_wifi_count;
    u->ble_uniq = s_ble_uniq;   u->ble_pkts = s_ble_count;
    u->gps_fix = s_fix.valid; u->sats = s_fix.sats; u->lat = s_fix.lat; u->lon = s_fix.lon;
    u->gps_time = s_fix.year >= 2020; u->hour = s_fix.hour; u->min = s_fix.min; u->sec = s_fix.sec;
    u->dropped = s_dropped;
    memcpy(wr, s_wifi_rate, sizeof wr); memcpy(br, s_ble_rate, sizeof br);
    portEXIT_CRITICAL(&s_mux);
    u->uptime_s = (unsigned)((esp_timer_get_time() - s_boot_us) / 1000000);
    u->channel = s_cur_ch; u->band = s_band;
    u->scanning = WIFI_ACTIVE || BLE_ACTIVE;
    u->stopped = s_paused;
#ifdef SIGIL_AUTOSTART_CORE
    u->auto_core = true;
#endif
    u->wifi_on = s_wifi_on; u->ble_on = s_ble_on;
    u->screen = s_screen; u->menu_sel = s_menu_sel;
    storage_status(&u->sd_state, &u->sd_file, &u->sd_rows);
    u->sd_enabled = storage_enabled();
    u->gps_present = gps_fitted() || s_fix_src == FIX_PHONE;
    u->gps_phone = s_fix_src == FIX_PHONE;
    u->gps_data = s_gps_data || s_fix_src == FIX_PHONE; u->gps_view = s_gps_view;
    upload_status_t up;
    upload_status(&up);
    u->up_wifi = up.wifi_set; strlcpy(u->up_ssid, up.ssid, sizeof u->up_ssid);
    for (int i = 0; i < 3; i++) { u->up_svc[i] = up.svc[i]; u->up_sent[i] = up.sent[i]; }
    u->up_pending = up.pending; u->up_retry = up.failed_files; u->up_sel = s_up_sel;
    u->up_busy = up.state == UPLOAD_WIFI || up.state == UPLOAD_SENDING;
    u->up_failed = up.state == UPLOAD_FAILED;
    strlcpy(u->up_msg, up.msg, sizeof u->up_msg);
    ui_stats_logs(u);
    if (s_screen == UI_SCREEN_DETECT) {            // looking at the list is what clears the eye
        static ui_det_t det_ui;
        detect_ui_fill(&det_ui);
        u->det = &det_ui;
        detect_mark_seen();
    }
    detect_unseen(&u->det_unseen, &u->det_high);
    battery_t bat; battery_get(&bat);
    u->batt_present = bat.present; u->batt_pct = bat.pct; u->batt_charging = bat.charging; u->batt_mv = bat.mv;
#ifdef SIGIL_LORA_CS
    static ui_lora_t lora_ui;                       // static: too big for the display task's stack (~6 KB, LoRa boards only)
    if (lora_present()) {
        if (s_screen == UI_SCREEN_LORA) lora_ui_fill(&lora_ui);
        u->lora = &lora_ui;
    }
#endif
    cluster_stat_t cl;
    cluster_stat(&cl);
    u->cl_role = cl.role; u->cl_linked = cl.linked; u->cl_nodes = cl.node_count;
    u->cl_home = cl.home_ch; u->cl_rx = cl.rx_recs; u->cl_tx = cl.tx_recs; u->cl_drop = cl.tx_drops;
    memcpy(u->cl_id, cl.self_id, sizeof u->cl_id);
    memcpy(u->cl_core_id, cl.core_id, sizeof u->cl_core_id);
    cluster_node_info_t nodes[UI_CL_LIST];
    u->cl_list_n = cluster_nodes(nodes, UI_CL_LIST);
    for (int i = 0; i < u->cl_list_n; i++) {
        memcpy(u->cl_list[i].id, nodes[i].id, sizeof u->cl_list[i].id);
        u->cl_list[i].rx = nodes[i].rx_recs; u->cl_list[i].age = nodes[i].age_s;
    }
    unsigned wmax = 8, bmax = 8;                    // bars are relative to the recent peak
    for (int i = 0; i < UI_HIST; i++) { if (wr[i] > wmax) wmax = wr[i]; if (br[i] > bmax) bmax = br[i]; }
    for (int i = 0; i < UI_HIST; i++) {
        u->wifi_hist[i] = (uint8_t)(wr[i] * 255u / wmax);
        u->ble_hist[i]  = (uint8_t)(br[i] * 255u / bmax);
    }
}

// Five-way switch. Left/right change screen; on the live screen the centre button pauses
// and resumes scanning; on the menu up/down move and centre changes the selected item.
// Moves to the previous (dir -1) or next (dir +1) screen.
static void leave_screen(void) {
    if (s_screen == UI_SCREEN_LORA) lora_ui_leave();          // a chat or the spectrum lets go of the radio
    if (s_screen == UI_SCREEN_DETECT) detect_ui_leave();      // stop hunting
}
static void goto_screen(int screen) {
    leave_screen();
    s_screen = screen;
    s_log_detail = false; s_log_confirm = false;
}
static void change_screen(int dir) {
    leave_screen();
    s_screen = (s_screen + (dir < 0 ? UI_SCREEN_COUNT - 1 : 1)) % UI_SCREEN_COUNT;
    if (s_screen == UI_SCREEN_LORA && !lora_present())
        s_screen = (s_screen + (dir < 0 ? UI_SCREEN_COUNT - 1 : 1)) % UI_SCREEN_COUNT;
    s_log_detail = false; s_log_confirm = false;
    if (s_screen == UI_SCREEN_LOGS) upload_logs_refresh();   // read the card afresh
}

#ifdef SIGIL_BTN_THREE
// Three-button boards: after changing screen, highlight the new screen's last row (arrived
// with UP) or its first row (arrived with DOWN or a held SELECT).
static void three_land(bool last) {
    switch (s_screen) {
    case UI_SCREEN_MENU:   s_menu_sel = last ? UI_MENU_COUNT - 1 : 0; break;
    case UI_SCREEN_UPLOAD: s_up_sel = last ? UI_UP_ROWS - 1 : 0; break;
    case UI_SCREEN_DETECT: detect_ui_land(last); break;
    case UI_SCREEN_LOGS: {
        upload_logs_sum_t sum;
        upload_logs(0, NULL, 0, &sum);
        s_log_sel = last && sum.total > 0 ? sum.total - 1 : 0;
        if (!last) s_log_top = 0;                                             // s_log_top follows when listed
        break;
    }
    default: break;
    }
}
#endif

static void ui_button(int btn) {
#ifdef SIGIL_BTN_THREE
    // Three-button boards (the user's layout): UP / DOWN move one row; past the top row UP
    // goes to the previous screen and lands on its last row, past the bottom row DOWN goes
    // to the next screen and lands on its first row (screens without rows just change).
    // Tap SELECT = open / act on the row; double-tap SELECT (BTN_BACK) = back one menu:
    // out of a detail view, or to the previous screen; hold SELECT (BTN_SCREEN) = next
    // screen, landing on its first row, so long lists need not be scrolled through.
    if (btn == BTN_SCREEN) { change_screen(1); three_land(false); return; }
    if (btn == BTN_BACK) {
        if (s_screen == UI_SCREEN_LOGS && s_log_detail) { s_log_detail = false; s_log_confirm = false; return; }
        if (s_screen == UI_SCREEN_DETECT && detect_ui_button(BTN_LEFT)) return;      // details/hunt: back
        if (s_screen == UI_SCREEN_LORA && lora_ui_button(BTN_LEFT)) return;          // sub-view: back
        change_screen(-1);
        return;
    }
    if (btn == BTN_UP || btn == BTN_DOWN) {
        bool up = btn == BTN_UP;
        int d = up ? -1 : 1;
        switch (s_screen) {
        case UI_SCREEN_MENU:
            if (up ? s_menu_sel > 0 : s_menu_sel + 1 < UI_MENU_COUNT) { s_menu_sel = s_menu_sel + d; return; }
            break;
        case UI_SCREEN_UPLOAD:
            if (up ? s_up_sel > 0 : s_up_sel + 1 < UI_UP_ROWS) { s_up_sel = s_up_sel + d; return; }
            break;
        case UI_SCREEN_DETECT:
            if (detect_ui_move(up)) return;
            break;
        case UI_SCREEN_LOGS: {
            if (s_log_detail) { s_log_act = !s_log_act; return; }             // BACK <-> DELETE
            upload_logs_sum_t sum;
            upload_logs(0, NULL, 0, &sum);
            if (up ? s_log_sel > 0 : s_log_sel + 1 < sum.total) { s_log_sel = s_log_sel + d; return; }
            break;
        }
        default: break;                           // LoRa's lists never end, so it just changes screen
        }
        change_screen(d);
        three_land(up);                           // UP lands on the last row, DOWN on the first
        return;
    }
#endif
    if (s_screen == UI_SCREEN_DETECT) {
        // The Detect list, details and hunt take the buttons first; one-button boards: tap =
        // down the list (past the end: next screen), hold = open/hunt, double tap = back.
        int b = btn == BTN_SELECT ? BTN_CENTER : btn == BTN_BACK ? BTN_LEFT : btn == BTN_NEXT ? BTN_DOWN : btn;
        if (btn != BTN_SCREEN && detect_ui_button(b)) return;
        if (btn == BTN_NEXT || btn == BTN_SCREEN) { change_screen(1); return; }
        if (btn == BTN_BACK) { change_screen(-1); return; }
    }
    // One-button boards: a tap steps down a list screen's rows and, after the last row,
    // goes on to the next screen (elsewhere a tap is simply the next screen); a double tap
    // goes back a screen; a hold acts like the centre button; a long hold is the next
    // screen from anywhere. Arriving on a list puts the highlight on its first row, so taps
    // walk through every row and then move on.
    if (btn == BTN_SELECT) btn = BTN_CENTER;
    else if (btn == BTN_SCREEN || btn == BTN_BACK || btn == BTN_NEXT) {
        bool next_row = false;
        if (btn == BTN_NEXT) {
            if (s_screen == UI_SCREEN_MENU) next_row = s_menu_sel + 1 < UI_MENU_COUNT;
            else if (s_screen == UI_SCREEN_UPLOAD) next_row = s_up_sel + 1 < UI_UP_ROWS;
            else if (s_screen == UI_SCREEN_LOGS && s_log_detail) { s_log_act = !s_log_act; return; }   // tap toggles the action
            else if (s_screen == UI_SCREEN_LOGS) {
                upload_logs_sum_t sum;
                upload_logs(0, NULL, 0, &sum);
                next_row = s_log_sel + 1 < sum.total;
            }
        }
        if (next_row) btn = BTN_DOWN;
        else {
            change_screen(btn == BTN_BACK ? -1 : 1);
            s_menu_sel = 0; s_up_sel = 0; s_log_sel = 0; s_log_top = 0;
            return;
        }
    }
    if (s_screen == UI_SCREEN_LORA && lora_ui_button(btn)) return;   // its own lists, chat and views
    if (btn == BTN_LEFT || btn == BTN_RIGHT) {
        // An opened log's bar is laid out left/right, so there left/right pick BACK or
        // DELETE (NO or YES while confirming) instead of changing screen.
        if (s_screen == UI_SCREEN_LOGS && s_log_detail) { s_log_act = btn == BTN_RIGHT; return; }
        change_screen(btn == BTN_LEFT ? -1 : 1);
        return;
    }
    if (s_screen == UI_SCREEN_LOGS) {
        // List: up/down move, centre opens the file. Opened file: centre does what the bar
        // has selected (left/right choose it, above).
        if (s_log_detail) {
            if (btn == BTN_CENTER) log_action();
            return;
        }
        if (btn == BTN_UP && s_log_sel > 0) s_log_sel = s_log_sel - 1;
        if (btn == BTN_DOWN) s_log_sel = s_log_sel + 1;              // clamped when the list is read
        if (btn == BTN_CENTER) log_open_selected();
        return;
    }
    if (s_screen == UI_SCREEN_LIVE) {
        if (btn == BTN_CENTER) ui_drive_toggle();       // start / stop
        return;
    }
    if (s_screen == UI_SCREEN_CLUSTER) {
        // Centre cycles the role OFF -> CORE -> NODE -> OFF, so a screened board joins a
        // cluster without a phone or computer. The change is saved on the board.
        if (btn == BTN_CENTER) cluster_set_role((cluster_role() + 1) % 3);
        return;
    }
    if (s_screen == UI_SCREEN_UPLOAD) {
        if (btn == BTN_UP)   s_up_sel = (s_up_sel + UI_UP_ROWS - 1) % UI_UP_ROWS;
        if (btn == BTN_DOWN) s_up_sel = (s_up_sel + 1) % UI_UP_ROWS;
        if (btn == BTN_CENTER) upload_start(s_up_sel == UI_UP_RETRY ? UPLOAD_RETRY : s_up_sel == UI_UP_ALL ? 0 : 1u << s_up_sel);
        return;
    }
    if (s_screen != UI_SCREEN_MENU) return;
    if (btn == BTN_UP)   { s_menu_sel = (s_menu_sel + UI_MENU_COUNT - 1) % UI_MENU_COUNT; return; }
    if (btn == BTN_DOWN) { s_menu_sel = (s_menu_sel + 1) % UI_MENU_COUNT; return; }
    if (btn != BTN_CENTER) return;
    switch (s_menu_sel) {
        case UI_MENU_DRIVE:   ui_drive_toggle(); break;
        case UI_MENU_WIFI:    s_wifi_on = SCAN_RADIOS && !s_wifi_on; break;
        case UI_MENU_BLE:     s_ble_on = SCAN_RADIOS && !s_ble_on; break;
        case UI_MENU_BAND:
#if HAS_5GHZ
            s_band = (s_band + 1) % 3; save_band(s_band);
#endif
            break;
        case UI_MENU_SDLOG:   storage_set_enabled(!storage_enabled()); break;
        case UI_MENU_NEWFILE: storage_new_file(); break;
    }
    char line[160];                                 // tell a connected host what changed
    emit(line, sigil_fmt_hello(line, sizeof line, FW_VERSION, CHIP_NAME, s_band, gps_fitted()));
}

// Keyboard (T-Deck): keys go to the LoRa chat while one is open; otherwise they drive the
// menus (display.c maps W A S D, Enter, Backspace).
static bool ui_key(int ch) {
    if (s_screen == UI_SCREEN_LORA && lora_ui_key(ch)) return true;
    if (ch == 'e' || ch == 'E') { goto_screen(UI_SCREEN_DETECT); return true; }   // E: what the eye saw
    return false;
}

// Touch screens: the left and right edges change screen, a menu row is selected and
// changed by tapping it, and a tap in the middle of the live screen pauses or resumes.
static void ui_touch_act(int x, int y) {
    if (ui_eye_at(x, y) && s_screen != UI_SCREEN_DETECT) { goto_screen(UI_SCREEN_DETECT); return; }   // the header eye
    if (s_screen == UI_SCREEN_DETECT && detect_ui_touch(x, y)) return;
    if (s_screen == UI_SCREEN_LORA && lora_ui_touch(x, y)) return;
    if (s_screen == UI_SCREEN_MENU && x > UI_W / 6 && x < UI_W - UI_W / 6) {
        int row = ui_menu_row_at(y);
        if (row >= 0) { s_menu_sel = row; ui_button(BTN_CENTER); }
        return;
    }
    if (s_screen == UI_SCREEN_LOGS && !s_log_detail && x > UI_W / 6 && x < UI_W - UI_W / 6) {
        int row = ui_log_row_at(y);                 // tap a file to open it
        upload_logs_sum_t sum;
        upload_logs(0, NULL, 0, &sum);
        if (row >= 0 && s_log_top + row < sum.total) { s_log_sel = s_log_top + row; ui_button(BTN_CENTER); }
        return;
    }
    if (s_screen == UI_SCREEN_LOGS && s_log_detail) {
        if (y >= UI_H - 16) { s_log_act = x >= UI_W / 2; log_action(); }   // the two buttons on the bar
        else if (x < UI_W / 4) change_screen(-1);
        else if (x >= UI_W - UI_W / 4) change_screen(1);
        return;                                     // elsewhere on an opened file: nothing
    }
    if (s_screen == UI_SCREEN_UPLOAD && x > UI_W / 6 && x < UI_W - UI_W / 6) {
        int row = ui_upload_row_at(y);              // tap a service row to send to it
        if (row >= 0) { s_up_sel = row; ui_button(BTN_CENTER); }
        return;                                     // a tap in a guard band is ignored
    }
    if (x < UI_W / 4) ui_button(BTN_LEFT);
    else if (x >= UI_W - UI_W / 4) ui_button(BTN_RIGHT);
    else ui_button(BTN_CENTER);
}

// Screen lock (touch screens). A double tap in the centre third of the screen locks it;
// while locked every tap is ignored except as a count toward unlocking, and five taps (no
// more than UNLOCK_GAP_US apart) unlock it. A single tap in the centre is held back for
// DOUBLE_TAP_US to see whether a second follows; taps elsewhere act at once.
static bool s_tap_pend;                              // a centre tap waiting to see if it is a double
static int s_tap_x, s_tap_y;
static int64_t s_tap_us;

static bool in_centre(int x, int y) {
    return x >= UI_W / 3 && x < UI_W - UI_W / 3 && y >= UI_H / 3 && y < UI_H - UI_H / 3;
}
// Called every frame: a held-back centre tap with no second tap after it acts now.
static void ui_touch_tick(void) {
    if (s_tap_pend && esp_timer_get_time() - s_tap_us >= DOUBLE_TAP_US) {
        s_tap_pend = false;
        ui_touch_act(s_tap_x, s_tap_y);
    }
}
static void ui_touch(int x, int y, int rawx, int rawy) {
    char line[96];
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"touch\",\"x\":%d,\"y\":%d,\"rx\":%d,\"ry\":%d}\n", x, y, rawx, rawy);
    emit(line, n);
    int64_t now = esp_timer_get_time();
    if (s_locked) {
        if (now - s_unlock_last_us > UNLOCK_GAP_US) s_unlock_n = 0;   // too slow: start counting again
        s_unlock_last_us = now;
        s_lock_hint_us = now;
        if (++s_unlock_n >= UNLOCK_TAPS) { s_locked = false; s_unlock_n = 0; s_lock_msg = UI_LOCK_UNLOCKED; }
        else s_lock_msg = UI_LOCK_LOCKED;
        return;
    }
    if (in_centre(x, y)) {
        if (s_tap_pend && now - s_tap_us < DOUBLE_TAP_US) {       // second centre tap: lock
            s_tap_pend = false;
            s_locked = true; s_unlock_n = 0; s_lock_hint_us = now; s_lock_msg = UI_LOCK_LOCKED;
            return;
        }
        s_tap_pend = true; s_tap_x = x; s_tap_y = y; s_tap_us = now;
        return;
    }
    if (s_tap_pend) { s_tap_pend = false; ui_touch_act(s_tap_x, s_tap_y); }   // earlier centre tap first
    ui_touch_act(x, y);
}

// Route stdin/stdout through the interrupt-driven console driver, so writes sleep
// instead of spinning and getchar() blocks until a byte arrives.
static void console_init(void) {
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    usb_serial_jtag_driver_config_t c = { .tx_buffer_size = 4096, .rx_buffer_size = 256 };
    if (usb_serial_jtag_driver_install(&c) == ESP_OK) usb_serial_jtag_vfs_use_driver();
#else
    if (uart_driver_install(CONFIG_ESP_CONSOLE_UART_NUM, 256, 4096, 0, NULL, 0) == ESP_OK)
        uart_vfs_dev_use_driver(CONFIG_ESP_CONSOLE_UART_NUM);
#endif
}

void app_main(void) {
    s_boot_us = esp_timer_get_time();
    setenv("TZ", SIGIL_TZ, 1); tzset();             // zone of the SD card's file dates (see SIGIL_TZ)
    board_power_on();
    board_expander_on();                            // I/O-expander rails (Wio Tracker L2: GNSS, SD); no-op elsewhere
    console_init();
    s_out = xRingbufferCreate(8192, RINGBUF_TYPE_BYTEBUF);
    xTaskCreate(writer_task, "out", 3072, NULL, 2, NULL);
    // Settings storage. A board that ran other firmware can have leftovers here that
    // this layout cannot read; in that case start with a clean settings area.
    if (nvs_flash_init() != ESP_OK) { nvs_flash_erase(); nvs_flash_init(); }
    s_band = load_band();
    static const detect_hooks_t dh = { .emit = emit, .fix = cl_get_fix };
    detect_start(&dh);                              // before the radios start feeding it
    detect_ui_init(cl_get_fix);
    s_fix.valid = false;

    esp_event_loop_create_default();
    // The station's network interface (used only by uploads) must exist before Wi-Fi starts:
    // it is brought up by the "station started" event, which fires once, here at boot. Made
    // later, in the first upload, it never came up, DHCP failed and the first packet crashed
    // the board (fixed 2026-11-15).
    esp_netif_init();
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    // Station mode (not connected) so ESP-NOW is available for clustering; promiscuous
    // sniffing works the same as under NULL mode. Power save off so the radio never naps
    // and misses frames or cluster traffic.
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_start();
    esp_wifi_set_ps(WIFI_PS_NONE);
    if (SCAN_RADIOS) {                              // LoRa-only boards never capture Wi-Fi
        esp_wifi_set_promiscuous(true);
        wifi_promiscuous_filter_t filt = { .filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT };
        esp_wifi_set_promiscuous_filter(&filt);
        esp_wifi_set_promiscuous_rx_cb(&wifi_cb);
    }

    char line[160];
    emit(line, sigil_fmt_hello(line, sizeof line, FW_VERSION, CHIP_NAME, s_band, gps_fitted()));
#if defined(SIGIL_I2C_SDA) && defined(SIGIL_I2C_SCL)
    board_i2c_bus();                                // create the shared I2C bus before any task uses it
#endif
    const bool spi_ok = board_spi_init();
#ifdef SIGIL_SD_MMC_CLK
    const bool sd_bus = true;                       // SDMMC card: its own host, no SPI bus needed
#else
    const bool sd_bus = spi_ok;
#endif
    if (sd_bus) {
        storage_start(SIGIL_BOARD, FW_VERSION);     // mount the card before the display uses the bus
        static const upload_hooks_t hooks = { .emit = emit, .radio = radio_handover, .now = gps_now };
        upload_init(&hooks);
    }
#ifdef SIGIL_OLED_SSD1306
    if (true) {                                     // I2C OLED: no SPI bus needed
#else
    if (spi_ok) {
#endif
        s_has_screen = display_start(ui_stats, ui_button, ui_touch);
        display_set_key_fn(ui_key);
    }
#ifdef SIGIL_LORA_SCLK
    const bool lora_bus = true;                     // the radio has its own SPI bus (Wio Tracker L2)
#else
    const bool lora_bus = spi_ok;                   // the radio shares the screen's bus (T-Deck)
#endif
    if (lora_bus) {
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        static const lora_hooks_t lh = { .emit = emit, .fix = cl_get_fix };
        if (lora_start(&lh, mac)) lora_ui_init(cl_get_fix);   // boards with an SX1262
    }

    // Over-the-air updates (Bluetooth from Rune, or Wi-Fi download from Rune); also confirms a new image.
    static const ota_hooks_t oh = { .emit = emit, .radio = radio_handover, .quiet = radio_quiet };
    ota_init(&oh);

    // Node-cluster transport. caps = what this board can contribute to a cluster.
    uint8_t caps = CL_CAP_2G4;
#if HAS_5GHZ
    caps |= CL_CAP_5G;
#endif
    if (HAS_GPS) caps |= CL_CAP_GPS;
    cluster_init(&s_cl_hooks, 0x0100, caps);     // fw 1.0
    battery_start();                             // both are no-ops on boards without the parts
    status_led_start(led_state);

    chans_load();
    if (SCAN_RADIOS) xTaskCreate(hop_task, "hop", 2048, NULL, 4, NULL);
    xTaskCreate(gps_task, "gps", 4096, NULL, 5, NULL);
    xTaskCreate(stdin_task, "cmd", 6144, NULL, 5, NULL);
    xTaskCreate(stat_task, "stat", 4608, NULL, 3, NULL);

#if CONFIG_BT_ENABLED
    ble_ctl_init(handle_line, s_has_screen);
    nimble_port_init();
    ble_ctl_register();
    ble_hs_cfg.sync_cb = ble_on_sync;
    nimble_port_freertos_init(ble_host_task);
#endif
}
