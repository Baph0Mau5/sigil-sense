#include "detect_ui.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "display.h"
#include "detect.h"
#include "esp_timer.h"

static bool (*s_fix)(sigil_gps_t *out);
static int s_view = UI_DET_LIST, s_sel, s_top, s_kv_top, s_kv_n;
static uint8_t s_mac[6], s_type;             // the opened detection
static bool s_ble;
static float s_ema;                           // hunt: smoothed signal, and what it was ~3 s ago
static float s_ema_then; static int64_t s_then_us;

void detect_ui_init(bool (*fix)(sigil_gps_t *out)) { s_fix = fix; }
void detect_ui_leave(void) { detect_hunt(NULL, false); s_view = UI_DET_LIST; }

static void open_selected(void) {
    det_t e;
    if (!detect_at(s_sel, &e)) return;
    memcpy(s_mac, e.mac, 6); s_type = e.type; s_ble = e.ble;
    s_view = UI_DET_ITEM; s_kv_top = 0;
}
static void back(void) {
    if (s_view == UI_DET_HUNT) { detect_hunt(NULL, false); s_view = UI_DET_ITEM; }
    else s_view = UI_DET_LIST;
}
static void start_hunt(void) {
    detect_hunt(s_mac, s_ble);
    s_ema = -127; s_ema_then = -127; s_then_us = esp_timer_get_time();
    s_view = UI_DET_HUNT;
}

bool detect_ui_button(int btn) {
    switch (s_view) {
    case UI_DET_LIST:
        if (btn == BTN_UP) { if (s_sel > 0) s_sel--; return true; }
        if (btn == BTN_DOWN) { if (s_sel + 1 >= detect_count()) return false; s_sel++; return true; }
        if (btn == BTN_CENTER) { open_selected(); return true; }
        return false;                                  // left/right: other screens
    case UI_DET_ITEM:
        if (btn == BTN_UP && s_kv_top > 0) s_kv_top--;
        else if (btn == BTN_DOWN) s_kv_top++;
        else if (btn == BTN_CENTER || btn == BTN_RIGHT) start_hunt();
        else if (btn == BTN_LEFT) back();
        return true;
    case UI_DET_HUNT:
        if (btn == BTN_LEFT || btn == BTN_CENTER) back();
        return true;
    }
    return false;
}
bool detect_ui_touch(int x, int y) {
    bool edge_l = x < UI_W / 6, edge_r = x >= UI_W - UI_W / 6;
    if (s_view == UI_DET_LIST) {
        if (edge_l || edge_r) return false;
        int r = ui_det_row_at(y);
        if (r >= 0) { s_sel = s_top + r; open_selected(); }
        return true;
    }
    if (edge_l) { back(); return true; }
    if (s_view == UI_DET_ITEM) {
        if (y >= UI_H - 14) start_hunt();
        else if (y < UI_H / 2) { if (s_kv_top > 0) s_kv_top--; }
        else s_kv_top++;
    } else back();
    return true;
}

// ---- filling ----
static uint8_t type_c(const det_t *e) {
    if (e->following) return UI_LC_PINK;
    if (e->type == DT_CAMERA || e->type == DT_RING || e->type == DT_MESH) return UI_LC_GREY;   // informational
    if (ds_is_tracker(e->type)) return UI_LC_BLUE;
    if (e->type >= DT_SKIMMER && e->type <= DT_EVILTWIN) return UI_LC_VOLT;
    return UI_LC_PINK;
}
static void ago(char *o, size_t cap, uint32_t s) {
    if (s < 60) snprintf(o, cap, "%uS", (unsigned)s);
    else if (s < 3600) snprintf(o, cap, "%uM", (unsigned)(s / 60));
    else snprintf(o, cap, "%uH", (unsigned)(s / 3600));
}
static void kv(ui_det_t *u, const char *k, const char *v, int c) {
    int w = (k && *k ? UI_W - UI_LORA_KV_X : UI_W - 8) - 2;
    bool first = true;
    while (u->kv_n < UI_DET_KV) {
        char line[30];
        size_t n = 0;
        line[0] = 0;
        while (v[n] && n + 1 < sizeof line) { line[n] = v[n]; line[n + 1] = 0; if (ui_ptext_w(line) > w) { line[n] = 0; break; } n++; }
        snprintf(u->kv[u->kv_n].k, sizeof u->kv[0].k, "%s", first && k ? k : "");
        snprintf(u->kv[u->kv_n].v, sizeof u->kv[0].v, "%s", line);
        u->kv[u->kv_n].c = (uint8_t)c;
        u->kv_n++; first = false;
        v += n;
        if (!*v || !n) break;
    }
}
static uint32_t now_s(void) { return (uint32_t)(esp_timer_get_time() / 1000000); }

void detect_ui_fill(ui_det_t *u) {
    memset(u, 0, sizeof *u);
    u->view = s_view;
    if (s_view == UI_DET_LIST) {
        u->total = detect_count();
        if (s_sel >= u->total) s_sel = u->total ? u->total - 1 : 0;
        if (s_sel < s_top) s_top = s_sel;
        if (s_sel >= s_top + UI_LIST_VIS) s_top = s_sel - UI_LIST_VIS + 1;
        u->sel = s_sel; u->top = s_top;
        det_t e;
        for (int i = 0; i < UI_LIST_VIS && detect_at(s_top + i, &e); i++) {
            snprintf(u->row[i].tag, sizeof u->row[i].tag, "%s", ds_type_name(e.type));
            snprintf(u->row[i].name, sizeof u->row[i].name, "%.29s", e.name[0] && e.type != DT_DEAUTH ? e.name : e.label);
            if (e.following) snprintf(u->row[i].right, sizeof u->row[i].right, "FOLLOW");
            else snprintf(u->row[i].right, sizeof u->row[i].right, "%d", e.rssi);
            u->row[i].tag_c = type_c(&e);
            u->row[i].alert = e.alert || e.following;
            u->n = i + 1;
        }
        return;
    }
    det_t e;
    if (!detect_find(s_mac, s_type, &e)) { s_view = UI_DET_LIST; u->view = UI_DET_LIST; return; }
    if (s_view == UI_DET_HUNT) {
        snprintf(u->hunt_name, sizeof u->hunt_name, "%.11s %.17s", ds_type_name(e.type), e.name[0] ? e.name : e.label);
        int r, best; uint32_t age;
        if (detect_hunt_read(&r, &age, &best)) {
            u->hunt_live = age < 4000;
            u->hunt_rssi = r; u->hunt_best = best;
            if (u->hunt_live) {
                s_ema = s_ema <= -126 ? (float)r : s_ema * 0.7f + r * 0.3f;
                int64_t t = esp_timer_get_time();
                if (t - s_then_us > 3000000) { s_ema_then = s_ema; s_then_us = t; }
                float dlt = s_ema - s_ema_then;
                u->hunt_trend = s_ema_then <= -126 ? 0 : dlt > 3 ? 1 : dlt < -3 ? -1 : 0;
            }
        }
        return;
    }
    // one detection
    char b[64], a[12];
    static const char *const CONF[] = { "LOW", "MED", "HIGH" };
    snprintf(u->title, sizeof u->title, "%s", ds_type_name(e.type));
    if (e.following) kv(u, "ALERT", "FOLLOWING YOU", UI_LC_PINK);
    snprintf(b, sizeof b, "%s (%s)", e.label, CONF[e.conf % 3]);
    kv(u, "WHAT", b, UI_LC_WHITE);
    if (e.name[0] && e.type != DT_DEAUTH) kv(u, e.ble ? "NAME" : "SSID", e.name, UI_LC_WHITE);
    kv(u, "MATCH", e.why, UI_LC_GREY);
    snprintf(b, sizeof b, "%02X:%02X:%02X:%02X:%02X:%02X", e.mac[0], e.mac[1], e.mac[2], e.mac[3], e.mac[4], e.mac[5]);
    kv(u, "MAC", b, UI_LC_VOLT);
    if (e.ble) snprintf(b, sizeof b, "BLUETOOTH"); else snprintf(b, sizeof b, "WIFI CH %u", e.ch);
    kv(u, "RADIO", b, UI_LC_WHITE);
    snprintf(b, sizeof b, "%d DBM, BEST %d", e.rssi, e.best);
    kv(u, "RSSI", b, e.rssi > -70 ? UI_LC_PINK : UI_LC_WHITE);
    ago(a, sizeof a, now_s() - e.last_s);
    snprintf(b, sizeof b, "%ux, LAST %s AGO", e.count, a);
    kv(u, "SEEN", b, UI_LC_WHITE);
    ago(a, sizeof a, now_s() - e.first_s);
    snprintf(b, sizeof b, "%s AGO", a);
    kv(u, "FIRST", b, UI_LC_GREY);
    if (ds_is_tracker(e.type)) {
        if (e.places) snprintf(b, sizeof b, "%u PLACES, %.1f KM", e.places, e.span_m / 1000.0);
        else snprintf(b, sizeof b, "NEEDS GPS");
        kv(u, "MOVED", b, e.following ? UI_LC_PINK : UI_LC_WHITE);
    }
    if (e.has_pos) {
        snprintf(b, sizeof b, "%.5f %.5f", e.lat, e.lon);
        kv(u, "AT", b, UI_LC_WHITE);
        sigil_gps_t g;
        if (s_fix && s_fix(&g) && g.valid) {
            const double k = M_PI / 180.0;
            double dl = (e.lat - g.lat) * k, dn = (e.lon - g.lon) * k;
            double h = sin(dl / 2) * sin(dl / 2) + cos(g.lat * k) * cos(e.lat * k) * sin(dn / 2) * sin(dn / 2);
            double m = 2 * 6371000.0 * atan2(sqrt(h), sqrt(1 - h));
            if (m < 1000) snprintf(b, sizeof b, "%.0f M", m); else snprintf(b, sizeof b, "%.1f KM", m / 1000);
            kv(u, "DIST", b, UI_LC_VOLT);
        }
    }
    int max_top = UI_KV_WRAP ? u->kv_n - 1 : u->kv_n - UI_KV_VIS;
    if (s_kv_top > max_top) s_kv_top = max_top;
    if (s_kv_top < 0) s_kv_top = 0;
    u->kv_top = s_kv_top;
    s_kv_n = u->kv_n;
}
bool detect_ui_move(bool up) {
    if (s_view == UI_DET_LIST) {
        if (up) { if (s_sel == 0) return false; s_sel--; }
        else { if (s_sel + 1 >= detect_count()) return false; s_sel++; }
        return true;
    }
    if (s_view == UI_DET_ITEM) {                       // scroll the lines; the ends just stop
        if (up) { if (s_kv_top > 0) s_kv_top--; }
        else if (s_kv_top + (UI_KV_WRAP ? 1 : UI_KV_VIS) < s_kv_n) s_kv_top++;
    }
    return true;                                       // details and hunt keep the buttons
}
void detect_ui_land(bool last) {
    if (s_view != UI_DET_LIST) return;
    int n = detect_count();
    s_sel = last && n > 0 ? n - 1 : 0;                 // s_top follows when filled
    if (!last) s_top = 0;
}
