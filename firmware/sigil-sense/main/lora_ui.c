#include "lora_ui.h"
#include <stdio.h>
#include <string.h>
#include "display.h"
#include "lora.h"

static bool (*s_fix)(sigil_gps_t *out);
static int s_view = UI_LORA_HUB, s_hub_sel, s_sel, s_top, s_kv_top, s_scroll, s_chat_net;
static char s_compose[160];
static uint8_t s_open_net;                   // node detail: which node
static uint32_t s_open_id;
static lora_pkt_t s_open_pkt;                // packet detail: a copy taken when it was opened

void lora_ui_init(bool (*fix)(sigil_gps_t *out)) { s_fix = fix; }

static void close_radio_views(void) { lora_set_chat(-1); lora_set_sweep_view(false); }
void lora_ui_leave(void) { close_radio_views(); s_view = UI_LORA_HUB; }

// RADIO row: survey, then each preset held in turn, then back to survey.
static void cycle_lock(void) {
    lora_status_t st;
    lora_status(&st);
    int next = st.lock + 1;
    if (next == LP_P_SWEEP) next = -1;                   // the sweep has its own view
    lora_set_lock(next >= LP_P_COUNT ? -1 : next);
}

static void open_hub_row(void) {
    switch (s_hub_sel) {
    case UI_LORA_HUB_MT: case UI_LORA_HUB_MC:
        s_chat_net = s_hub_sel == UI_LORA_HUB_MT ? LP_NET_MT : LP_NET_MC;
        lora_set_chat(s_chat_net);
        s_view = UI_LORA_CHAT_VIEW; s_scroll = 0;
        break;
    case UI_LORA_HUB_NODES: s_view = UI_LORA_NODES; s_sel = s_top = 0; break;
    case UI_LORA_HUB_PKTS:  s_view = UI_LORA_PKTS;  s_sel = s_top = 0; break;
    case UI_LORA_HUB_SPEC:  s_view = UI_LORA_SPECTRUM; lora_set_sweep_view(true); break;
    case UI_LORA_HUB_RADIO: cycle_lock(); break;
    }
}
static void back(void) {
    if (s_view == UI_LORA_NODE) s_view = UI_LORA_NODES;
    else if (s_view == UI_LORA_PKT) s_view = UI_LORA_PKTS;
    else { close_radio_views(); s_view = UI_LORA_HUB; }
}
static void open_selected(void) {
    if (s_view == UI_LORA_NODES) {
        lora_node_t n;
        if (lora_node_at(s_sel, &n)) { s_open_net = n.net; s_open_id = n.id; s_view = UI_LORA_NODE; s_kv_top = 0; }
    } else if (s_view == UI_LORA_PKTS) {
        if (lora_pkt_at(s_sel, &s_open_pkt)) { s_view = UI_LORA_PKT; s_kv_top = 0; }
    }
}
static void send_compose(void) {
    if (!s_compose[0]) return;
    if (lora_send(s_chat_net, s_compose)) { s_compose[0] = 0; s_scroll = 0; }
}

bool lora_ui_button(int btn) {
    switch (s_view) {
    case UI_LORA_HUB:
        if (btn == BTN_UP) s_hub_sel = (s_hub_sel + UI_LORA_HUB_ROWS - 1) % UI_LORA_HUB_ROWS;
        else if (btn == BTN_DOWN) s_hub_sel = (s_hub_sel + 1) % UI_LORA_HUB_ROWS;
        else if (btn == BTN_CENTER) open_hub_row();
        else return false;                               // left/right: next screen
        return true;
    case UI_LORA_NODES: case UI_LORA_PKTS:
        if (btn == BTN_UP && s_sel > 0) s_sel--;
        else if (btn == BTN_DOWN) s_sel++;               // clamped when filled
        else if (btn == BTN_CENTER || btn == BTN_RIGHT) open_selected();
        else if (btn == BTN_LEFT) back();
        return true;
    case UI_LORA_NODE: case UI_LORA_PKT:
        if (btn == BTN_UP && s_kv_top > 0) s_kv_top--;
        else if (btn == BTN_DOWN) s_kv_top++;            // clamped when filled
        else if (btn == BTN_LEFT || btn == BTN_CENTER) back();
        return true;
    case UI_LORA_CHAT_VIEW:
        if (btn == BTN_UP) s_scroll++;                   // older
        else if (btn == BTN_DOWN && s_scroll > 0) s_scroll--;
        else if (btn == BTN_CENTER) send_compose();
        else if (btn == BTN_LEFT) back();
        return true;
    case UI_LORA_SPECTRUM:
        if (btn == BTN_LEFT || btn == BTN_CENTER) back();
        return true;
    }
    return false;
}

bool lora_ui_key(int ch) {
    if (s_view != UI_LORA_CHAT_VIEW) return false;
    size_t n = strlen(s_compose);
    if (ch == '\r' || ch == '\n') send_compose();
    else if (ch == 0x08 || ch == 0x7F) { if (n) s_compose[n - 1] = 0; else back(); }
    else if (ch >= 32 && ch < 127 && n + 1 < sizeof s_compose) { s_compose[n] = (char)ch; s_compose[n + 1] = 0; s_scroll = 0; }
    return true;
}

bool lora_ui_touch(int x, int y) {
    bool edge_l = x < UI_W / 6, edge_r = x >= UI_W - UI_W / 6;
    if (s_view == UI_LORA_HUB) {
        if (edge_l || edge_r) return false;
        int r = ui_lora_hub_row_at(y);
        if (r >= 0) { s_hub_sel = r; open_hub_row(); }
        return true;
    }
    if (edge_l) { back(); return true; }
    if (s_view == UI_LORA_NODES || s_view == UI_LORA_PKTS) {
        int r = ui_lora_list_row_at(y);
        if (r >= 0) { s_sel = s_top + r; open_selected(); }
    } else if (s_view == UI_LORA_NODE || s_view == UI_LORA_PKT) {
        if (y < UI_H / 2 && s_kv_top > 0) s_kv_top--; else if (y >= UI_H / 2) s_kv_top++;
    } else if (s_view == UI_LORA_CHAT_VIEW) {
        if (y >= UI_H - 16) send_compose();
        else if (y < UI_H / 2) s_scroll++; else if (s_scroll > 0) s_scroll--;
    }
    return true;
}

// ---- filling ----
static void age(char *o, size_t cap, uint32_t s) {
    if (s < 60) snprintf(o, cap, "%uS", (unsigned)s);
    else if (s < 3600) snprintf(o, cap, "%uM", (unsigned)(s / 60));
    else snprintf(o, cap, "%uH", (unsigned)(s / 3600));
}
static uint32_t now_s(void);
static const char *net_name(int net) { return net == LP_NET_MT ? "MT" : net == LP_NET_MC ? "MC" : net == LP_NET_LW ? "LORAWAN" : "RF"; }
static uint8_t rssi_c(int r) { return r >= -100 ? UI_LC_VOLT : r >= -115 ? UI_LC_WHITE : UI_LC_GREY; }

// Adds a key/value line, continuing a value too wide for the screen on following lines.
static void kv(ui_lora_t *u, const char *k, const char *v, int c) {
    int w = (k && *k ? UI_W - UI_LORA_KV_X : UI_W - 8) - 2;
    char line[32];
    bool first = true;
    while (u->kv_n < UI_LORA_KV) {
        size_t n = 0;
        line[0] = 0;
        while (v[n] && n + 1 < sizeof line) {             // longest prefix that fits
            line[n] = v[n]; line[n + 1] = 0;
            if (ui_ptext_w(line) > w) { line[n] = 0; break; }
            n++;
        }
        if (v[n] && n > 4) {                              // break at a space if there is one
            size_t sp = n;
            while (sp > 0 && v[sp] != ' ') sp--;
            if (sp > n / 2) { n = sp; line[n] = 0; }
        }
        snprintf(u->kv[u->kv_n].k, sizeof u->kv[0].k, "%s", first && k ? k : "");
        snprintf(u->kv[u->kv_n].v, sizeof u->kv[0].v, "%.29s", line);
        u->kv[u->kv_n].c = (uint8_t)c;
        u->kv_n++;
        first = false;
        v += n;
        while (*v == ' ') v++;
        if (!*v || !n) break;
    }
}
static void fmt_dist(char *o, size_t cap, double m) {
    if (m < 1000) snprintf(o, cap, "%.0f M", m);
    else snprintf(o, cap, "%.1f KM", m / 1000);
}
static void node_detail(ui_lora_t *u) {
    lora_node_t n;
    if (!lora_node_find(s_open_net, s_open_id, &n)) { snprintf(u->title, sizeof u->title, "NODE"); kv(u, "", "GONE FROM THE LIST", UI_LC_GREY); return; }
    char b[64], a[16];
    const lp_preset_t *p = lp_preset(n.preset);
    snprintf(u->title, sizeof u->title, "%s NODE", net_name(n.net));
    kv(u, "NAME", n.name[0] ? n.name : "(NO NAME YET)", n.name[0] ? UI_LC_WHITE : UI_LC_GREY);
    if (n.net == LP_NET_MT) snprintf(b, sizeof b, "!%08x %s", (unsigned)n.id, n.short_name);
    else snprintf(b, sizeof b, "%08X", (unsigned)n.id);
    kv(u, "ID", b, UI_LC_VOLT);
    snprintf(b, sizeof b, "%s", p ? p->name : "?");
    kv(u, "PRESET", b, UI_LC_WHITE);
    if (n.net == LP_NET_MT && n.role >= 0) kv(u, "ROLE", lp_mt_role_name(n.role), UI_LC_WHITE);
    if (n.net == LP_NET_MC && n.role >= 0) kv(u, "TYPE", lp_mc_node_type_name(n.role), UI_LC_WHITE);
    if (n.net == LP_NET_MT && n.hw >= 0) {
        const char *h = lp_mt_hw_name(n.hw);
        if (*h) kv(u, "HW", h, UI_LC_WHITE); else { snprintf(b, sizeof b, "MODEL %d", n.hw); kv(u, "HW", b, UI_LC_WHITE); }
    }
    age(a, sizeof a, now_s() - n.last_s);
    snprintf(b, sizeof b, "%s AGO, %u PKTS", a, n.pkts);
    kv(u, "LAST", b, UI_LC_WHITE);
    snprintf(b, sizeof b, "%d DBM SNR %.1f", n.rssi, n.snr);
    kv(u, "SIGNAL", b, rssi_c(n.rssi));
    snprintf(b, sizeof b, n.hops ? "%u" : "0 (DIRECT)", n.hops);
    kv(u, "HOPS", b, UI_LC_WHITE);
    if (n.batt >= 0) { if (n.batt > 100) snprintf(b, sizeof b, "POWERED"); else snprintf(b, sizeof b, "%d%%", n.batt); kv(u, "BATT", b, UI_LC_WHITE); }
    if (n.has_pos) {
        snprintf(b, sizeof b, "%.5f", n.lat); kv(u, "LAT", b, UI_LC_WHITE);
        snprintf(b, sizeof b, "%.5f", n.lon); kv(u, "LON", b, UI_LC_WHITE);
        sigil_gps_t g;
        if (s_fix && s_fix(&g) && g.valid) { fmt_dist(b, sizeof b, lp_dist_m(g.lat, g.lon, n.lat, n.lon)); kv(u, "DIST", b, UI_LC_VOLT); }
        if (n.heard_at && n.hops == 0) {                  // how far a direct packet reached us
            fmt_dist(b, sizeof b, lp_dist_m(n.my_lat, n.my_lon, n.lat, n.lon)); kv(u, "RANGE", b, UI_LC_VOLT);
        }
    } else kv(u, "POS", "NOT SHARED", UI_LC_GREY);
    age(a, sizeof a, now_s() - n.first_s);
    snprintf(b, sizeof b, "%s AGO", a);
    kv(u, "FIRST", b, UI_LC_GREY);
}
static void pkt_detail(ui_lora_t *u) {
    const lora_pkt_t *p = &s_open_pkt;
    const lp_preset_t *pr = lp_preset(p->preset);
    char b[64], a[16];
    snprintf(u->title, sizeof u->title, "%s PACKET", net_name(p->net));
    kv(u, "TYPE", p->what, UI_LC_VOLT);
    if (p->info[0]) kv(u, "INFO", p->info, UI_LC_WHITE);
    if (p->from) {
        lora_node_t n;
        bool known = lora_node_find(p->net, p->from, &n) && n.name[0];
        if (p->net == LP_NET_MT) snprintf(b, sizeof b, "!%08x%s%s", (unsigned)p->from, known ? " " : "", known ? n.name : "");
        else snprintf(b, sizeof b, "%08X%s%s", (unsigned)p->from, known ? " " : "", known ? n.name : "");
        kv(u, "FROM", b, UI_LC_WHITE);
    }
    snprintf(b, sizeof b, "%d DBM SNR %.2f", p->rssi, p->snr);
    kv(u, "SIGNAL", b, rssi_c(p->rssi));
    snprintf(b, sizeof b, "%s", pr ? pr->name : "?");
    kv(u, "PRESET", b, UI_LC_WHITE);
    snprintf(b, sizeof b, "%.3f SF%u BW%g", p->freq, p->sf, pr ? pr->bw : 0.0);
    kv(u, "RADIO", b, UI_LC_WHITE);
    age(a, sizeof a, now_s() - p->t_s);
    snprintf(b, sizeof b, "%s AGO, %u BYTES", a, p->len);
    kv(u, "WHEN", b, UI_LC_WHITE);
    int shown = p->len < LORA_RAW_MAX ? p->len : LORA_RAW_MAX;
    for (int i = 0; i < shown && u->kv_n < UI_LORA_KV; i += 9) {   // 9 bytes a line
        char h[24] = "";
        for (int k = 0; k < 9 && i + k < shown; k++) snprintf(h + 2 * k, 3, "%02X", p->raw[i + k]);
        snprintf(u->kv[u->kv_n].k, sizeof u->kv[0].k, "%s", "");
        snprintf(u->kv[u->kv_n].v, sizeof u->kv[0].v, "%s", h);
        u->kv[u->kv_n].c = UI_LC_GREY;
        u->kv_n++;
    }
}

#include "esp_timer.h"
static uint32_t now_s(void) { return (uint32_t)(esp_timer_get_time() / 1000000); }

void lora_ui_fill(ui_lora_t *u) {
    memset(u, 0, sizeof *u);
    u->present = lora_present();
    if (!u->present) return;
    lora_status_t st;
    lora_status(&st);
    u->view = s_view;
    const lp_preset_t *p = lp_preset(st.preset);
    if (!p) snprintf(u->tuned, sizeof u->tuned, "STARTING");
    else if (p->net == LP_NET_SWEEP) snprintf(u->tuned, sizeof u->tuned, "SWEEP 902-928");
    else if (p->net == LP_NET_LW) snprintf(u->tuned, sizeof u->tuned, "LORAWAN %.1f SF%u", st.freq, st.sf);
    else snprintf(u->tuned, sizeof u->tuned, "%s %.3f", p->name, st.freq);
    u->tuned_net = p ? p->net : UI_LNET_SWEEP;
    u->held = st.chat >= 0 || st.lock >= 0 || st.sweep_view;
    snprintf(u->radio, sizeof u->radio, "%s", st.lock >= 0 ? lp_preset(st.lock)->name : "SURVEY");
    u->nodes = st.nodes; u->pkts = st.pkts; u->mt_msgs = st.msgs[0]; u->mc_msgs = st.msgs[1];
    u->last_rssi = st.last_rssi;
    u->sel = s_hub_sel;
    switch (s_view) {
    case UI_LORA_NODES: case UI_LORA_PKTS: {
        bool nodes = s_view == UI_LORA_NODES;
        u->total = nodes ? lora_node_count() : lora_pkt_count();
        if (s_sel >= u->total) s_sel = u->total ? u->total - 1 : 0;
        if (s_sel < s_top) s_top = s_sel;
        if (s_sel >= s_top + UI_LIST_VIS) s_top = s_sel - UI_LIST_VIS + 1;
        u->sel = s_sel; u->top = s_top;
        for (int i = 0; i < UI_LIST_VIS && s_top + i < u->total; i++) {
            int rssi;
            if (nodes) {
                lora_node_t n;
                if (!lora_node_at(s_top + i, &n)) break;
                u->row[i].net = n.net;
                if (n.name[0]) snprintf(u->row[i].name, sizeof u->row[i].name, "%s", n.name);
                else if (n.net == LP_NET_MT) snprintf(u->row[i].name, sizeof u->row[i].name, "!%08x", (unsigned)n.id);
                else snprintf(u->row[i].name, sizeof u->row[i].name, "%08X", (unsigned)n.id);
                rssi = n.rssi;
            } else {
                lora_pkt_t k;
                if (!lora_pkt_at(s_top + i, &k)) break;
                u->row[i].net = k.net;
                snprintf(u->row[i].name, sizeof u->row[i].name, "%.13s %.19s", k.what, k.info);
                rssi = k.rssi;
            }
            snprintf(u->row[i].right, sizeof u->row[i].right, "%d", rssi);
            u->row[i].right_c = rssi_c(rssi);
            u->n = i + 1;
        }
        break;
    }
    case UI_LORA_NODE: case UI_LORA_PKT:
        if (s_view == UI_LORA_NODE) node_detail(u); else pkt_detail(u);
        if (s_kv_top > u->kv_n - UI_KV_VIS) s_kv_top = u->kv_n - UI_KV_VIS;
        if (s_kv_top < 0) s_kv_top = 0;
        u->kv_top = s_kv_top;
        break;
    case UI_LORA_CHAT_VIEW: {
        u->chat_net = s_chat_net;
        int pr = s_chat_net == LP_NET_MT ? st.mt_chat_preset : st.mc_chat_preset;
        snprintf(u->chat_preset, sizeof u->chat_preset, "%s", lp_preset(pr) ? lp_preset(pr)->name : "");
        lora_msg_t m;
        for (int i = 0; i < UI_LORA_CHAT && lora_msg_at(s_chat_net, i, &m); i++) {
            snprintf(u->chat[i].who, sizeof u->chat[i].who, "%.23s", m.who);
            snprintf(u->chat[i].text, sizeof u->chat[i].text, "%s", m.text);
            u->chat[i].mine = m.mine; u->chat[i].sent = m.sent;
            u->chat_n = i + 1;
        }
        u->chat_scroll = s_scroll;
        snprintf(u->compose, sizeof u->compose, "%s", s_compose);
        break;
    }
    case UI_LORA_SPECTRUM: {
        int8_t sp[LP_SWEEP_BINS];
        lora_spectrum(sp);
        memcpy(u->spec, sp, sizeof u->spec);
        for (int i = 0; i < LP_P_LORAWAN && u->marks < 8; i++) {
            u->mark_mhz[u->marks] = lp_preset(i)->freq; u->mark_net[u->marks] = lp_preset(i)->net; u->marks++;
        }
        break;
    }
    }
}
