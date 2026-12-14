#include "detect.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "storage.h"

static const char *TAG = "detect";
#define MAX_DET 64
#define THROTTLE_SLOTS 128
#define THROTTLE_MS 2000              // the same device reaches the task at most this often
#define REALERT_S (30 * 60)           // a device gone this long raises the eye again on return
#define MAX_WATCH 12
#define WATCH_LEN 32

typedef struct {
    uint8_t kind;                     // 0 hit, 1 beacon (evil-twin check)
    uint8_t mac[6]; bool ble; int8_t rssi; uint8_t ch; bool privacy;
    char name[33];
    ds_hit_t hit;
} item_t;

static detect_hooks_t s_h;
static QueueHandle_t s_q;
static SemaphoreHandle_t s_mx;
static det_t *s_det;
static int s_n;
static int s_unseen; static bool s_unseen_high;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static struct { uint32_t key, ms; } s_thr[THROTTLE_SLOTS];
static ds_deauth_t s_deauth;
static char s_watch[MAX_WATCH][WATCH_LEN];
static volatile int s_watch_n;
static uint8_t s_hunt_mac[6]; static volatile bool s_hunting, s_hunt_ble;
static volatile int s_hunt_rssi = -127, s_hunt_best = -127; static volatile int64_t s_hunt_us;
// Evil twin: SSID hash -> first BSSID heard and whether it was encrypted.
#define TWIN_SLOTS 128
static struct { uint32_t ssid; uint8_t bssid[6]; bool privacy, used; } s_twin[TWIN_SLOTS];

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }
static uint32_t now_s(void) { return (uint32_t)(esp_timer_get_time() / 1000000); }
static uint32_t key_of(const uint8_t *mac, uint8_t type) {
    uint32_t h = 2166136261u ^ type;
    for (int i = 0; i < 6; i++) { h ^= mac[i]; h *= 16777619u; }
    return h ? h : 1;
}
// True if this device may go to the task now (rate limit per device and type).
static bool throttle(const uint8_t *mac, uint8_t type) {
    uint32_t k = key_of(mac, type), t = now_ms();
    int slot = (int)(k % THROTTLE_SLOTS);
    bool ok;
    portENTER_CRITICAL(&s_lock);
    ok = s_thr[slot].key != k || t - s_thr[slot].ms >= THROTTLE_MS;
    if (ok) { s_thr[slot].key = k; s_thr[slot].ms = t; }
    portEXIT_CRITICAL(&s_lock);
    return ok;
}
static void hunt_feed(const uint8_t *mac, bool ble, int rssi) {
    if (!s_hunting || s_hunt_ble != ble || memcmp(mac, s_hunt_mac, 6)) return;
    s_hunt_rssi = rssi; s_hunt_us = esp_timer_get_time();
    if (rssi > s_hunt_best) s_hunt_best = rssi;
}
static void push(uint8_t kind, const uint8_t *mac, bool ble, int rssi, int ch, const char *name, const ds_hit_t *h, bool privacy) {
    if (!s_q) return;
    item_t it = { .kind = kind, .ble = ble, .rssi = (int8_t)(rssi < -127 ? -127 : rssi), .ch = (uint8_t)ch, .privacy = privacy };
    memcpy(it.mac, mac, 6);
    if (name) strlcpy(it.name, name, sizeof it.name);
    if (h) it.hit = *h;
    xQueueSend(s_q, &it, 0);
}
static bool watch_hit(const uint8_t *mac, const char *name, ds_hit_t *h) {
    int n = s_watch_n;
    for (int i = 0; i < n; i++) {
        char p[WATCH_LEN];
        portENTER_CRITICAL(&s_lock); memcpy(p, s_watch[i], WATCH_LEN); portEXIT_CRITICAL(&s_lock);
        if (p[0] && ds_watch_match(p, mac, name)) {
            memset(h, 0, sizeof *h);
            h->type = DT_WATCH; h->conf = DS_HIGH;
            snprintf(h->label, sizeof h->label, "Watch #%d", i + 1);
            snprintf(h->why, sizeof h->why, "%.23s", p);
            return true;
        }
    }
    return false;
}

// ---- callbacks ----
void detect_wifi_frame(const uint8_t *p, int len, int rssi, int ch) {
    if (len < 24 || !s_q) return;
    uint16_t fc = (uint16_t)(p[0] | p[1] << 8);
    if (((fc >> 2) & 3) != 0) return;                     // management frames only
    uint8_t sub = (fc >> 4) & 0xF;
    const uint8_t *a1 = p + 4, *a2 = p + 10;
    hunt_feed(a2, false, rssi);
    if (sub == 12 || sub == 10) {                         // deauthentication / disassociation
        static const uint8_t bc[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
        bool b = !memcmp(a1, bc, 6);
        bool flood;
        portENTER_CRITICAL(&s_lock); flood = ds_deauth_feed(&s_deauth, a2, b, now_ms()); portEXIT_CRITICAL(&s_lock);
        if (flood) {
            ds_hit_t h = { .type = DT_DEAUTH, .conf = DS_MED };
            snprintf(h.label, sizeof h.label, "Deauth flood");
            snprintf(h.why, sizeof h.why, b ? "BROADCAST" : "ONE SENDER");
            push(0, a2, false, rssi, ch, NULL, &h, false);
        }
        return;
    }
    if (sub != 8 && sub != 5 && sub != 4) return;         // beacon, probe response, probe request
    // Tagged elements start after the fixed fields (none in a probe request).
    int off = 24 + (sub == 4 ? 0 : 12);
    int tlen = len - off - 4;                             // minus FCS
    if (tlen < 0) return;
    const uint8_t *ies = p + off;
    char ssid[33] = "";
    for (int i = 0; i + 1 < tlen;) {
        uint8_t id = ies[i], el = ies[i + 1];
        if (i + 2 + el > tlen) break;
        if (id == 0) { int c = el > 32 ? 32 : el; for (int k = 0; k < c; k++) ssid[k] = (ies[i + 2 + k] >= 32 && ies[i + 2 + k] < 127) ? (char)ies[i + 2 + k] : '?'; ssid[c] = 0; break; }
        i += 2 + el;
    }
    ds_hit_t h;
    bool found = watch_hit(a2, ssid, &h) || ds_wifi_mac(a2, &h) || ds_ssid(ssid, &h) ||
                 (sub == 8 && ds_wifi_ies(ies, (size_t)tlen, &h));
    if (found && throttle(a2, h.type)) push(0, a2, false, rssi, ch, ssid, &h, false);
    if (sub == 8 && ssid[0] && throttle(a2, 0xEE)) {      // every beacon now and then: evil-twin check
        bool privacy = (p[24 + 10] | p[24 + 11] << 8) & 0x10;
        push(1, p + 16, false, rssi, ch, ssid, NULL, privacy);
    }
}

void detect_ble_adv(const uint8_t mac[6], const uint8_t *adv, int len, int rssi) {
    if (!s_q || len <= 0) return;
    hunt_feed(mac, true, rssi);
    char name[33] = "";
    for (int i = 0; i + 1 < len;) {                       // complete / short local name
        uint8_t l = adv[i];
        if (!l || i + 1 + l > len) break;
        if ((adv[i + 1] == 0x09 || adv[i + 1] == 0x08) && l > 1) {
            int c = l - 1 > 32 ? 32 : l - 1;
            for (int k = 0; k < c; k++) name[k] = (adv[i + 2 + k] >= 32 && adv[i + 2 + k] < 127) ? (char)adv[i + 2 + k] : '?';
            name[c] = 0;
            break;
        }
        i += 1 + l;
    }
    ds_hit_t h;
    if ((watch_hit(mac, name, &h) || ds_ble(adv, (size_t)len, name, &h)) && throttle(mac, h.type))
        push(0, mac, true, rssi, 0, name, &h, false);
}

// ---- the task ----
static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
    char line[400];
    va_list ap; va_start(ap, fmt);
    int k = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (k > 0 && k < (int)sizeof line && s_h.emit) s_h.emit(line, k);
}
static void clean(char *o, size_t cap, const char *s, char bad) {
    size_t k = 0;
    for (; *s && k + 1 < cap; s++) o[k++] = (*s == bad || *s == '\\' || (unsigned char)*s < 32) ? ' ' : *s;
    o[k] = 0;
}
// A detection worth telling the user about: serial line, SD row, and (if serious) the eye.
static void announce(det_t *e, const char *ev) {
    char name[40], label[30];
    clean(name, sizeof name, e->name, '"'); clean(label, sizeof label, e->label, '"');
    say("@SIGIL {\"t\":\"detect\",\"ev\":\"%s\",\"type\":\"%s\",\"conf\":%u,\"label\":\"%s\",\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\","
        "\"radio\":\"%s\",\"name\":\"%s\",\"rssi\":%d,\"count\":%u,\"following\":%s}\n",
        ev, ds_type_name(e->type), e->conf, label, e->mac[0], e->mac[1], e->mac[2], e->mac[3], e->mac[4], e->mac[5],
        e->ble ? "ble" : "wifi", name, e->rssi, e->count, e->following ? "true" : "false");
    sigil_gps_t g;
    bool fix = s_h.fix && s_h.fix(&g) && g.valid;
    char pos[64] = ",,", utc[40] = "", obj[48] = ",";
    if (fix) snprintf(pos, sizeof pos, "%.6f,%.6f,%.1f", g.lat, g.lon, g.hdop);
    if (fix && g.year >= 2020) snprintf(utc, sizeof utc, "%04d-%02d-%02d %02d:%02d:%02d", g.year, g.mon, g.day, g.hour, g.min, g.sec);
    if (e->has_pos) snprintf(obj, sizeof obj, "%.6f,%.6f", e->lat, e->lon);
    char row[400];
    clean(name, sizeof name, e->name, ','); clean(label, sizeof label, e->label, ',');
    char why[30]; clean(why, sizeof why, e->why, ',');
    static const char *const CONF[] = { "low", "med", "high" };
    int k = snprintf(row, sizeof row, "%s,%s,%s,%s,%s,%s,%02X:%02X:%02X:%02X:%02X:%02X,%s,%s,%d,%u,%u,%s,%.0f,%s\n",
                     utc, pos, ds_type_name(e->type), CONF[e->conf % 3], label, why, e->mac[0], e->mac[1], e->mac[2], e->mac[3],
                     e->mac[4], e->mac[5], e->ble ? "ble" : "wifi", name, e->rssi, e->ch, e->count, e->following ? "yes" : "no",
                     (double)e->span_m, obj);
    if (k > 0 && k < (int)sizeof row) storage_detect(row);
}
static void raise_eye(det_t *e) {
    e->alert = true;
    s_unseen++;
    if (e->conf == DS_HIGH) s_unseen_high = true;
}
static det_t *slot_for(const uint8_t *mac, uint8_t type, bool *fresh) {
    for (int i = 0; i < s_n; i++) if (s_det[i].type == type && !memcmp(s_det[i].mac, mac, 6)) { *fresh = false; return &s_det[i]; }
    *fresh = true;
    if (s_n < MAX_DET) return &s_det[s_n++];
    int old = -1;                                          // full: drop the stalest that is not following
    for (int i = 0; i < s_n; i++) if (!s_det[i].following && (old < 0 || s_det[i].last_s < s_det[old].last_s)) old = i;
    return &s_det[old < 0 ? 0 : old];
}
static void handle_hit(const item_t *it) {
    uint32_t t = now_s();
    sigil_gps_t g;
    bool fix = s_h.fix && s_h.fix(&g) && g.valid;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool fresh;
    det_t *e = slot_for(it->mac, it->hit.type, &fresh);
    bool came_back = !fresh && t - e->last_s >= REALERT_S;
    if (fresh) {
        memset(e, 0, sizeof *e);
        memcpy(e->mac, it->mac, 6); e->ble = it->ble; e->type = it->hit.type;
        e->first_s = t; e->best = -127;
    }
    e->conf = it->hit.conf;
    strlcpy(e->label, it->hit.label, sizeof e->label);
    strlcpy(e->why, it->hit.why, sizeof e->why);
    if (it->name[0]) strlcpy(e->name, it->name, sizeof e->name);
    e->rssi = it->rssi; if (it->rssi > e->best) e->best = it->rssi;
    e->ch = it->ch; e->last_s = t; e->count++;
    if (it->hit.has_pos) { e->has_pos = true; e->lat = it->hit.lat; e->lon = it->hit.lon; }
    if (fix) { e->heard_fix = true; e->my_lat = g.lat; e->my_lon = g.lon; }
    const char *ev = NULL;
    if (ds_is_tracker(e->type) && fix) {                   // is it following us?
        if (ds_follow_feed(&e->fol, g.lat, g.lon, t)) { e->following = true; raise_eye(e); ev = "following"; }
        e->places = e->fol.places; e->span_m = e->fol.span_m;
    }
    if (!ev && (fresh || came_back)) {
        ev = fresh ? "new" : "back";
        if (ds_alerts(e->type)) raise_eye(e);
    }
    det_t copy = *e;
    xSemaphoreGive(s_mx);
    if (ev) announce(&copy, ev);
}
static void handle_beacon(const item_t *it) {
    uint32_t h = 2166136261u;
    for (const char *c = it->name; *c; c++) { h ^= (uint8_t)*c; h *= 16777619u; }
    int slot = (int)(h % TWIN_SLOTS);
    if (!s_twin[slot].used || s_twin[slot].ssid != h) {     // first BSSID for this name (or a collision: replace)
        s_twin[slot].used = true; s_twin[slot].ssid = h; memcpy(s_twin[slot].bssid, it->mac, 6); s_twin[slot].privacy = it->privacy;
        return;
    }
    if (!memcmp(s_twin[slot].bssid, it->mac, 6) || s_twin[slot].privacy == it->privacy) return;
    // Same network name, another access point, and one is open while the other is encrypted.
    item_t x = *it;
    x.kind = 0;
    memset(&x.hit, 0, sizeof x.hit);
    x.hit.type = DT_EVILTWIN; x.hit.conf = DS_HIGH;
    snprintf(x.hit.label, sizeof x.hit.label, "%s twin", it->privacy ? "Locked" : "Open");
    snprintf(x.hit.why, sizeof x.hit.why, "%02X:%02X:%02X:%02X:%02X:%02X", s_twin[slot].bssid[0], s_twin[slot].bssid[1],
             s_twin[slot].bssid[2], s_twin[slot].bssid[3], s_twin[slot].bssid[4], s_twin[slot].bssid[5]);
    handle_hit(&x);
}
static void task(void *arg) {
    (void)arg;
    item_t it;
    for (;;) if (xQueueReceive(s_q, &it, portMAX_DELAY) == pdTRUE) { if (it.kind) handle_beacon(&it); else handle_hit(&it); }
}

static void watch_load(void) {
    nvs_handle_t h;
    size_t sz = sizeof s_watch;
    if (nvs_open("sigil", NVS_READONLY, &h) != ESP_OK) return;
    if (nvs_get_blob(h, "watch", s_watch, &sz) == ESP_OK) {
        int n = 0;
        while (n < MAX_WATCH && s_watch[n][0]) n++;
        s_watch_n = n;
    }
    nvs_close(h);
}
static void watch_save(void) {
    nvs_handle_t h;
    if (nvs_open("sigil", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, "watch", s_watch, sizeof s_watch);
    nvs_commit(h); nvs_close(h);
}

void detect_start(const detect_hooks_t *hooks) {
    s_h = *hooks;
    s_mx = xSemaphoreCreateMutex();
    s_det = heap_caps_calloc(MAX_DET, sizeof *s_det, MALLOC_CAP_SPIRAM);
    if (!s_det) s_det = calloc(MAX_DET, sizeof *s_det);
    s_q = xQueueCreate(10, sizeof(item_t));
    if (!s_mx || !s_det || !s_q) { ESP_LOGE(TAG, "no memory"); s_q = NULL; return; }
    watch_load();
    xTaskCreate(task, "detect", 4096, NULL, 3, NULL);
    ESP_LOGI(TAG, "anti-surveillance detection on, %d watch patterns", s_watch_n);
}

void detect_unseen(int *count, bool *high) { *count = s_unseen; *high = s_unseen_high; }
void detect_mark_seen(void) { s_unseen = 0; s_unseen_high = false; }
int detect_count(void) { return s_n; }
bool detect_at(int i, det_t *out) {
    if (!s_mx || i < 0 || i >= s_n) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    // i-th most recently heard: following trackers and alerts first, then the rest by time.
    static uint8_t order[MAX_DET];
    int n = s_n;
    for (int k = 0; k < n; k++) order[k] = (uint8_t)k;
    for (int a = 1; a < n; a++) {
        uint8_t v = order[a]; int b = a - 1;
        uint32_t kv = s_det[v].last_s + (s_det[v].alert ? 0x40000000u : 0) + (s_det[v].following ? 0x80000000u : 0);
        while (b >= 0) {
            const det_t *o = &s_det[order[b]];
            uint32_t ko = o->last_s + (o->alert ? 0x40000000u : 0) + (o->following ? 0x80000000u : 0);
            if (ko >= kv) break;
            order[b + 1] = order[b]; b--;
        }
        order[b + 1] = v;
    }
    bool ok = i < n;
    if (ok) *out = s_det[order[i]];
    xSemaphoreGive(s_mx);
    return ok;
}
bool detect_find(const uint8_t mac[6], uint8_t type, det_t *out) {
    if (!s_mx) return false;
    xSemaphoreTake(s_mx, portMAX_DELAY);
    bool ok = false;
    for (int i = 0; i < s_n && !ok; i++) if (s_det[i].type == type && !memcmp(s_det[i].mac, mac, 6)) { *out = s_det[i]; ok = true; }
    xSemaphoreGive(s_mx);
    return ok;
}
void detect_hunt(const uint8_t mac[6], bool ble) {
    s_hunting = false;
    if (!mac) return;
    memcpy(s_hunt_mac, mac, 6); s_hunt_ble = ble;
    s_hunt_rssi = -127; s_hunt_best = -127; s_hunt_us = 0;
    s_hunting = true;
}
bool detect_hunt_read(int *rssi, uint32_t *age_ms, int *best) {
    if (!s_hunting) return false;
    *rssi = s_hunt_rssi; *best = s_hunt_best;
    *age_ms = s_hunt_us ? (uint32_t)((esp_timer_get_time() - s_hunt_us) / 1000) : UINT32_MAX;
    return true;
}

void detect_command(const char *line) {
    if (!strcmp(line, "detect")) {
        det_t e;
        for (int i = 0; detect_at(i, &e); i++) {
            char name[40], label[30];
            clean(name, sizeof name, e.name, '"'); clean(label, sizeof label, e.label, '"');
            say("@SIGIL {\"t\":\"det\",\"type\":\"%s\",\"conf\":%u,\"label\":\"%s\",\"mac\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"radio\":\"%s\","
                "\"name\":\"%s\",\"rssi\":%d,\"best\":%d,\"count\":%u,\"age\":%u,\"alert\":%s,\"following\":%s,\"places\":%u,\"span_m\":%.0f}\n",
                ds_type_name(e.type), e.conf, label, e.mac[0], e.mac[1], e.mac[2], e.mac[3], e.mac[4], e.mac[5], e.ble ? "ble" : "wifi",
                name, e.rssi, e.best, e.count, (unsigned)(now_s() - e.last_s), e.alert ? "true" : "false", e.following ? "true" : "false",
                e.places, (double)e.span_m);
        }
        say("@SIGIL {\"t\":\"detstat\",\"devices\":%d,\"unseen\":%d,\"watch\":%d}\n", s_n, s_unseen, s_watch_n);
        return;
    }
    if (!strcmp(line, "detect clear")) {
        xSemaphoreTake(s_mx, portMAX_DELAY); s_n = 0; xSemaphoreGive(s_mx);
        detect_mark_seen();
        say("@SIGIL {\"t\":\"detstat\",\"devices\":0,\"unseen\":0,\"watch\":%d}\n", s_watch_n);
        return;
    }
    if (!strcmp(line, "watch")) {
        for (int i = 0; i < s_watch_n; i++) say("@SIGIL {\"t\":\"watch\",\"n\":%d,\"pattern\":\"%s\"}\n", i + 1, s_watch[i]);
        if (!s_watch_n) say("@SIGIL {\"t\":\"watch\",\"n\":0}\n");
        return;
    }
    if (!strncmp(line, "watch add ", 10)) {
        const char *p = line + 10;
        if (!ds_watch_valid(p) || strlen(p) >= WATCH_LEN || strchr(p, '"') || s_watch_n >= MAX_WATCH) {
            say("@SIGIL {\"t\":\"watch\",\"error\":\"need 2+ fixed characters, under %d long, at most %d patterns\"}\n", WATCH_LEN, MAX_WATCH);
            return;
        }
        portENTER_CRITICAL(&s_lock); strlcpy(s_watch[s_watch_n], p, WATCH_LEN); s_watch_n++; portEXIT_CRITICAL(&s_lock);
        watch_save();
        say("@SIGIL {\"t\":\"watch\",\"added\":\"%s\",\"count\":%d}\n", p, s_watch_n);
        return;
    }
    if (!strncmp(line, "watch del ", 10)) {
        int n = atoi(line + 10);
        if (n < 1 || n > s_watch_n) { say("@SIGIL {\"t\":\"watch\",\"error\":\"no pattern %d\"}\n", n); return; }
        portENTER_CRITICAL(&s_lock);
        for (int i = n - 1; i + 1 < s_watch_n; i++) memcpy(s_watch[i], s_watch[i + 1], WATCH_LEN);
        s_watch_n--; memset(s_watch[s_watch_n], 0, WATCH_LEN);
        portEXIT_CRITICAL(&s_lock);
        watch_save();
        say("@SIGIL {\"t\":\"watch\",\"deleted\":%d,\"count\":%d}\n", n, s_watch_n);
        return;
    }
    say("@SIGIL {\"t\":\"detect\",\"error\":\"detect | detect clear | watch | watch add <pattern> | watch del <n>\"}\n");
}
