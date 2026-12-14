#include "ota.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "mbedtls/sha256.h"
#include "sigil_proto.h"
#include "upload.h"

static const char *TAG = "ota";
static ota_hooks_t H;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

// One update at a time, from Bluetooth chunks or the Wi-Fi download.
static esp_ota_handle_t s_h;
static const esp_partition_t *s_part;
static bool s_open;                 // esp_ota_begin done, not yet ended or aborted
static uint32_t s_size, s_have, s_next_report;
static uint8_t s_want[32];          // SHA-256 the image must have
static mbedtls_sha256_context s_sha;
static volatile bool s_busy;
static char s_net_ssid[33], s_net_pass[65];   // from "ota net", for the Wi-Fi way (RAM only)
// A Bluetooth update pauses wardriving (the radio is shared): until it ends, or 60 s without a chunk.
static volatile bool s_quiet;
static volatile int64_t s_last_us;
static void quiet(bool on) {
    if (on == s_quiet || !H.quiet) return;
    s_quiet = on;
    H.quiet(on);
    ESP_LOGI(TAG, "wardriving %s for the update", on ? "paused" : "resumed");
}

static void say(const char *state, const char *extra) {
    char line[200];
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"ota\",\"state\":\"%s\",\"have\":%lu,\"size\":%lu%s%s}\n",
                     state, (unsigned long)s_have, (unsigned long)s_size, extra ? "," : "", extra ? extra : "");
    if (H.emit) H.emit(line, n);
}
static void fail(const char *why) {
    char e[96]; snprintf(e, sizeof e, "\"e\":\"%s\"", why);
    ESP_LOGW(TAG, "update failed: %s", why);
    say("error", e);
}

static bool hex32(const char *s, uint8_t out[32]) {
    if (!s || strlen(s) < 64) return false;
    for (int i = 0; i < 32; i++) { unsigned v; if (sscanf(s + 2 * i, "%2x", &v) != 1) return false; out[i] = (uint8_t)v; }
    return true;
}
static int unhex(const char *s, char *out, size_t cap) {        // "6162" -> "ab"; -1 if malformed
    size_t n = strlen(s);
    if (n % 2 || n / 2 >= cap) return -1;
    for (size_t i = 0; i < n / 2; i++) { unsigned v; if (sscanf(s + 2 * i, "%2x", &v) != 1) return -1; out[i] = (char)v; }
    out[n / 2] = 0;
    return (int)(n / 2);
}

static void close_update(void) {
    quiet(false);
    if (s_open) { esp_ota_abort(s_h); s_open = false; }
    mbedtls_sha256_free(&s_sha);
}

// Start (or resume, same size and SHA-256) an update into the spare slot.
static bool begin(uint32_t size, const uint8_t want[32]) {
#ifdef SIGIL_BUNDLE
    (void)size; (void)want;
    fail("T-Dongle bundle: its spare slot holds Rune Link, so update it over USB");
    return false;
#endif
    if (s_open && size == s_size && !memcmp(want, s_want, 32)) { say("ready", "\"resume\":true"); return true; }
    close_update();
    s_part = esp_ota_get_next_update_partition(NULL);
    if (!s_part) { fail("no spare app slot (flashed with the old one-slot layout: update once over USB)"); return false; }
    if (size == 0 || size > s_part->size) { fail("image does not fit the app slot"); return false; }
    // Sequential writes: each 4 KB sector is erased as it is reached, not all 3 MB up front.
    esp_err_t e = esp_ota_begin(s_part, OTA_WITH_SEQUENTIAL_WRITES, &s_h);
    if (e != ESP_OK) { fail(esp_err_to_name(e)); return false; }
    s_open = true; s_size = size; s_have = 0; s_next_report = 65536;
    memcpy(s_want, want, 32);
    mbedtls_sha256_init(&s_sha); mbedtls_sha256_starts(&s_sha, 0);
    ESP_LOGI(TAG, "update of %lu bytes into %s", (unsigned long)size, s_part->label);
    say("ready", NULL);
    return true;
}

// Bytes at `off`. A repeat of what is already written is skipped (a resend after a lost answer).
static int put(uint32_t off, const uint8_t *d, size_t n) {
    if (!s_open) return -1;
    if (off + n <= s_have) return 0;                         // already have it
    if (off > s_have) return -2;                             // a gap: the sender has to go back
    size_t skip = s_have - off;
    d += skip; n -= skip;
    if (s_have + n > s_size) return -3;
    s_last_us = esp_timer_get_time();
    if (esp_ota_write(s_h, d, n) != ESP_OK) return -4;
    mbedtls_sha256_update(&s_sha, d, n);
    s_have += n;
    if (s_have >= s_next_report || s_have == s_size) { s_next_report += 65536; say("progress", NULL); }
    return 0;
}

// Check the SHA-256 and the image, make it the boot app, restart.
static bool finish(void) {
    if (!s_open) { fail("no update under way"); return false; }
    if (s_have != s_size) { fail("image incomplete"); return false; }
    uint8_t got[32];
    mbedtls_sha256_finish(&s_sha, got);
    if (memcmp(got, s_want, 32)) { close_update(); fail("SHA-256 does not match: image damaged on the way"); return false; }
    esp_err_t e = esp_ota_end(s_h);                          // also checks the image itself (chip, segments)
    s_open = false;
    if (e != ESP_OK) { fail(e == ESP_ERR_OTA_VALIDATE_FAILED ? "not a valid image for this chip" : esp_err_to_name(e)); return false; }
    e = esp_ota_set_boot_partition(s_part);
    if (e != ESP_OK) { fail(esp_err_to_name(e)); return false; }
    say("done", "\"restart\":true");
    ESP_LOGI(TAG, "update written to %s: restarting", s_part->label);
    vTaskDelay(pdMS_TO_TICKS(500));                          // let the answer reach Rune
    esp_restart();
    return true;
}

int ota_ble_chunk(const uint8_t *data, size_t len) {
    if (len < 5) return 0x0D;                                // ATT "invalid attribute value length"
    uint32_t off = data[0] | data[1] << 8 | data[2] << 16 | (uint32_t)data[3] << 24;
    int r = put(off, data + 4, len - 4);
    if (r == -2) { char x[48]; snprintf(x, sizeof x, "\"gap\":%lu", (unsigned long)off); say("progress", x); }
    return r == 0 ? 0 : 0x0E;                                // ATT "unlikely error": Rune resends from "have"
}

// ---- Wi-Fi: download the image from Rune ----
#define BIT_IP   1
#define BIT_FAIL 2
static EventGroupHandle_t s_ev;
static volatile int s_tries;
static volatile bool s_joining;
static char s_url[160];

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg; (void)data;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) { xEventGroupSetBits(s_ev, BIT_IP); return; }
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED && s_joining) {
        if (++s_tries < 3) esp_wifi_connect(); else xEventGroupSetBits(s_ev, BIT_FAIL);
    }
}

static bool join_one(const char *ssid, const char *pass) {
    wifi_config_t wc = {0};
    strlcpy((char *)wc.sta.ssid, ssid, sizeof wc.sta.ssid);
    strlcpy((char *)wc.sta.password, pass, sizeof wc.sta.password);
    wc.sta.scan_method = WIFI_FAST_SCAN;
    xEventGroupClearBits(s_ev, BIT_IP | BIT_FAIL);
    s_tries = 0; s_joining = true;
    if (esp_wifi_set_config(WIFI_IF_STA, &wc) != ESP_OK || esp_wifi_connect() != ESP_OK) { s_joining = false; return false; }
    EventBits_t b = xEventGroupWaitBits(s_ev, BIT_IP | BIT_FAIL, pdFALSE, pdFALSE, pdMS_TO_TICKS(30000));
    if (b & BIT_IP) return true;
    s_joining = false; esp_wifi_disconnect(); vTaskDelay(pdMS_TO_TICKS(500));
    return false;
}

static bool join(void) {
    if (!s_ev) {
        s_ev = xEventGroupCreate();
        if (!s_ev) return false;
        esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_event, NULL);
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    }
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) return false;
    if (s_net_ssid[0]) return join_one(s_net_ssid, s_net_pass);        // the network Rune gave
    char ssid[33], pass[65];
    for (int i = 0; i < 4; i++) if (upload_saved_net(i, ssid, sizeof ssid, pass, sizeof pass) && join_one(ssid, pass)) return true;
    return false;
}

static void wifi_task(void *arg) {
    (void)arg;
    // Bluetooth and wardriving give up the radio (upload.c's handover), so Rune hears nothing more
    // until the board restarts with the new image, or comes back after a failure.
    if (H.radio) H.radio(true);
    bool ok = false;
    char *buf = malloc(4096);
    esp_http_client_handle_t c = NULL;
    if (!buf) { ESP_LOGE(TAG, "out of memory"); goto out; }
    if (!join()) { ESP_LOGE(TAG, "no Wi-Fi network joined"); goto out; }
    esp_http_client_config_t cfg = { .url = s_url, .timeout_ms = 20000, .buffer_size = 4096 };
    c = esp_http_client_init(&cfg);
    if (!c || esp_http_client_open(c, 0) != ESP_OK) { ESP_LOGE(TAG, "could not reach Rune at %s", s_url); goto out; }
    int64_t len = esp_http_client_fetch_headers(c);
    if (esp_http_client_get_status_code(c) != 200 || len != (int64_t)s_size) { ESP_LOGE(TAG, "download refused (HTTP %d, %lld bytes)", esp_http_client_get_status_code(c), (long long)len); goto out; }
    while (s_have < s_size) {
        int n = esp_http_client_read(c, buf, 4096);
        if (n <= 0) { ESP_LOGE(TAG, "download stopped at %lu", (unsigned long)s_have); goto out; }
        if (put(s_have, (const uint8_t *)buf, n) != 0) { ESP_LOGE(TAG, "write failed"); goto out; }
    }
    ok = true;
out:
    if (c) { esp_http_client_close(c); esp_http_client_cleanup(c); }
    free(buf);
    if (ok) finish();                                        // restarts on success
    // Failed: leave Wi-Fi, give the radio back, and say why once Bluetooth is up again.
    close_update();
    s_joining = false; esp_wifi_disconnect(); esp_wifi_set_mode(WIFI_MODE_STA);
    if (H.radio) H.radio(false);
    s_busy = false;
    vTaskDelay(pdMS_TO_TICKS(3000));
    fail(ok ? "image check failed" : "Wi-Fi update failed (see the board's serial log)");
    vTaskDelete(NULL);
}

bool ota_busy(void) { return s_busy; }

void ota_command(const char *a) {
    while (*a == ' ') a++;
    if (!strncmp(a, "begin ", 6)) {
        unsigned long size = 0; char sha[80] = {0}; uint8_t want[32];
        if (sscanf(a + 6, "%lu %79s", &size, sha) != 2 || !hex32(sha, want)) { fail("usage: ota begin <size> <sha256>"); return; }
        s_busy = begin(size, want);
        if (s_busy) { s_last_us = esp_timer_get_time(); quiet(true); }   // Bluetooth way: give the link the radio
    } else if (!strcmp(a, "end")) {
        finish(); s_busy = false;
    } else if (!strcmp(a, "abort")) {
        close_update(); s_busy = false; say("aborted", NULL);
    } else if (!strncmp(a, "net ", 4)) {
        char hs[80] = {0}, hp[140] = {0};
        int k = sscanf(a + 4, "%79s %139s", hs, hp);
        if (k < 1 || unhex(hs, s_net_ssid, sizeof s_net_ssid) < 1 || (k == 2 && unhex(hp, s_net_pass, sizeof s_net_pass) < 0)) { s_net_ssid[0] = 0; fail("usage: ota net <ssid hex> [<password hex>]"); return; }
        if (k == 1) s_net_pass[0] = 0;
        say("net", NULL);                                    // never echoes the network
    } else if (!strncmp(a, "wifi ", 5)) {
        unsigned long size = 0; char sha[80] = {0}; uint8_t want[32];
        if (sscanf(a + 5, "%159s %lu %79s", s_url, &size, sha) != 3 || strncmp(s_url, "http://", 7) || !hex32(sha, want)) { fail("usage: ota wifi <http url> <size> <sha256>"); return; }
        if (!begin(size, want)) return;
        s_busy = true;
        say("wifi", NULL);
        if (xTaskCreate(wifi_task, "ota_wifi", 6144, NULL, 4, NULL) != pdPASS) { close_update(); s_busy = false; fail("out of memory"); }
    } else if (!strcmp(a, "status") || !*a) {
        const esp_partition_t *run = esp_ota_get_running_partition();
        char x[96]; snprintf(x, sizeof x, "\"running\":\"%s\",\"slots\":%s", run ? run->label : "?", esp_ota_get_next_update_partition(NULL) ? "2" : "1");
        say(s_open ? "progress" : "idle", x);
    } else fail("ota: begin | end | abort | status | net | wifi");
}

// A new image counts as good once it has run for 30 s; until then a reset rolls it back.
static void confirm_cb(void *arg) {
    (void)arg;
    if (esp_ota_mark_app_valid_cancel_rollback() == ESP_OK) { ESP_LOGI(TAG, "new image confirmed"); say("confirmed", NULL); }
}

// Rune went away in the middle of a Bluetooth update: wardrive again (the part written stays, so a
// later "ota begin" with the same image resumes).
static void idle_cb(void *arg) {
    (void)arg;
    if (s_quiet && esp_timer_get_time() - s_last_us > 60LL * 1000000) { quiet(false); s_busy = false; }
}

void ota_init(const ota_hooks_t *h) {
    if (h) H = *h;
    static esp_timer_handle_t it;
    const esp_timer_create_args_t ia = { .callback = idle_cb, .name = "ota_idle" };
    if (esp_timer_create(&ia, &it) == ESP_OK) esp_timer_start_periodic(it, 10LL * 1000000);
    (void)s_lock;
    esp_ota_img_states_t st;
    const esp_partition_t *run = esp_ota_get_running_partition();
    if (run && esp_ota_get_state_partition(run, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(TAG, "running a new image from %s: confirming it in 30 s", run->label);
        static esp_timer_handle_t t;
        const esp_timer_create_args_t ta = { .callback = confirm_cb, .name = "ota_ok" };
        if (esp_timer_create(&ta, &t) == ESP_OK) esp_timer_start_once(t, 30LL * 1000000);
    }
}
