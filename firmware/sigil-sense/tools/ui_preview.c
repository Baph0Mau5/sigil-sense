// Renders a screen on a PC:  cc -Imain tools/ui_preview.c main/ui_render.c -o /tmp/p && /tmp/p out.ppm [screen]
#include <stdio.h>
#include <stdlib.h>
#include "ui_render.h"
int main(int argc, char **argv) {
    static uint16_t fb[UI_W * UI_H];
    ui_stats_t s = { .wifi_uniq = 184, .wifi_pkts = 20713, .ble_uniq = 63, .ble_pkts = 148211,
                     .uptime_s = 3725, .channel = 157, .band = 2, .scanning = true,
                     .gps_present = true, .gps_fix = true };
    s.wifi_on = s.ble_on = true; s.sats = 27; s.lat = 12.345678; s.lon = -98.765432; s.gps_time = true;
    s.hour = 17; s.min = 4; s.sec = 9; s.sd_state = 2; s.sd_enabled = true; s.sd_file = 3; s.sd_rows = 1842; s.menu_sel = 2;
    s.up_wifi = true; snprintf(s.up_ssid, sizeof s.up_ssid, "HomeNet-5G");
    s.up_svc[0] = UI_UP_DONE; s.up_sent[0] = 3; s.up_svc[1] = UI_UP_SENDING; s.up_svc[2] = UI_UP_NOKEY;
    s.up_pending = 3; s.up_retry = 2; s.up_sel = 1; s.up_busy = true; snprintf(s.up_msg, sizeof s.up_msg, "0017 WDG 40%%");
    s.log_total = 9; s.log_sel = 1; s.log_err = 1; s.log_wait = 2; s.log_n = UI_LOG_ROWS < 9 ? UI_LOG_ROWS : 9;
    static const uint8_t lst[9][3] = { {0,0,0}, {1,2,0}, {1,1,1}, {1,1,3}, {4,4,4}, {1,1,1}, {1,1,1}, {1,1,1}, {1,1,1} };
    static const unsigned lsz[9] = { 0, 482113, 1310720, 38400, 283, 9100, 77000, 512000, 2400000 };
    for (int i = 0; i < s.log_n; i++) { s.log_row[i].no = 21 - i; s.log_row[i].bytes = lsz[i]; for (int k = 0; k < 3; k++) s.log_row[i].st[k] = lst[i][k]; }
    s.sd_file = 21;
    s.log_d_no = 20; s.log_d_bytes = 482113; s.log_d_rows = 4821; snprintf(s.log_d_date, sizeof s.log_d_date, "11-15 00:12");
    s.log_d_st[0] = 1; s.log_d_st[1] = 2; s.log_d_st[2] = 0;
    snprintf(s.log_d_note[0], 16, "11-15 01:22"); snprintf(s.log_d_note[1], 16, "HTTP 500");
    s.cl_role = UI_CL_CORE; s.cl_linked = true; s.cl_nodes = 1; s.cl_home = 6;
    s.cl_rx = 1842; s.cl_tx = 0; s.cl_drop = 0;
    snprintf(s.cl_id, sizeof s.cl_id, "09A0");
    s.cl_list_n = 3;
    static const char *const nid[3] = { "0A14", "A1B0", "D24C" };
    static const unsigned nrx[3] = { 1206, 611, 0 }, nage[3] = { 1, 3, 14 };
    for (int i = 0; i < 3; i++) { snprintf(s.cl_list[i].id, 5, "%s", nid[i]); s.cl_list[i].rx = nrx[i]; s.cl_list[i].age = nage[i]; }
    s.cl_rx = 1817;
    s.batt_present = true; s.batt_pct = 69;           // header battery
    s.stopped = true; s.batt_mv = 4116;
#ifdef PREV_NODE
    s.cl_role = UI_CL_NODE;
#endif
#ifdef PREV_LOW
    s.batt_pct = 8;
#endif
    if (argc > 2) s.screen = atoi(argv[2]);
    if (s.screen == 5) { s.screen = UI_SCREEN_LOGS; s.log_detail = true; }      // 4 logs list, 5 one log
    else if (s.screen == 6) s.screen = UI_SCREEN_CLUSTER;                       // 6 cluster
    // 14..16: Detect list, one detection, hunt; the header eye shows on every screen
    s.det_unseen = 2; s.det_high = true;
    static ui_det_t de;
    if (s.screen >= 14 && s.screen <= 16) {
        de.view = s.screen - 14; s.screen = UI_SCREEN_DETECT; s.det = &de; s.det_unseen = 0;
        static const struct { const char *t, *n, *r; int c; bool a; } dr[] = {
            { "AIRTAG", "Find My (away)", "FOLLOW", 2, true }, { "FLOCK", "Flock Safety", "-71", 2, true },
            { "BODYCAM", "AB3-X81234", "-80", 2, true }, { "FLIPPER", "Flipper Zero", "-62", 1, true },
            { "GLASSES", "Ray-Ban Meta", "-77", 2, true }, { "RING", "Ring", "-88", 3, false },
            { "SMARTTAG", "Samsung SmartTag", "-90", 4, false }, { "CAMERA", "Wyze", "-93", 3, false } };
        de.n = UI_LIST_VIS; de.total = 11;
#ifdef PREV_EMPTY
        de.n = 0; de.total = 0;
#endif
        de.sel = 1;
        for (int i = 0; i < 8; i++) { snprintf(de.row[i].tag, 12, "%s", dr[i].t); snprintf(de.row[i].name, 30, "%s", dr[i].n); snprintf(de.row[i].right, 8, "%s", dr[i].r); de.row[i].tag_c = dr[i].c; de.row[i].alert = dr[i].a; }
        snprintf(de.title, sizeof de.title, "FLOCK");
        static const struct { const char *k, *v; int c; } dk[] = {
            { "WHAT", "Flock Safety (HIGH)", 0 }, { "SSID", "Flock-0012A9", 0 }, { "MATCH", "MAC B4:1E:52", 3 },
            { "MAC", "B4:1E:52:00:12:A9", 1 }, { "RADIO", "WIFI CH 6", 0 }, { "SIGNAL", "-71 DBM, BEST -64", 2 },
            { "SEEN", "14x, LAST 3S AGO", 0 }, { "FIRST", "2M AGO", 3 } };
        de.kv_n = 8; for (int i = 0; i < 8; i++) { snprintf(de.kv[i].k, 8, "%s", dk[i].k); snprintf(de.kv[i].v, 30, "%s", dk[i].v); de.kv[i].c = dk[i].c; }
        snprintf(de.hunt_name, sizeof de.hunt_name, "AIRTAG Find My (away)"); de.hunt_live = true; de.hunt_rssi = -58; de.hunt_best = -52; de.hunt_trend = 1;
    }
    // 7..13: LoRa hub, nodes, one node, packets, one packet, chat, spectrum
    static ui_lora_t lo;
    if (s.screen >= 7 && s.screen <= 13) {
        static const int views[] = { UI_LORA_HUB, UI_LORA_NODES, UI_LORA_NODE, UI_LORA_PKTS, UI_LORA_PKT, UI_LORA_CHAT_VIEW, UI_LORA_SPECTRUM };
        lo.view = views[s.screen - 7]; s.screen = UI_SCREEN_LORA; s.lora = &lo;
        lo.present = true; lo.sel = 2; lo.top = 0;
        snprintf(lo.tuned, sizeof lo.tuned, "LONGFAST 906.875"); lo.tuned_net = UI_LNET_MT; lo.last_rssi = -97;
        snprintf(lo.radio, sizeof lo.radio, "SURVEY"); lo.nodes = 23; lo.pkts = 412; lo.mt_msgs = 14; lo.mc_msgs = 6;
        static const struct { int net; const char *n, *r; int c; } rows[] = {
            { 0, "Goleta Ridge Router", "-88", 1 }, { 1, "SB Mesa Repeater", "-101", 1 }, { 0, "!a3f29c10", "-115", 3 },
            { 1, "Isla Vista Room", "-96", 1 }, { 2, "ADDR 260B4F1C", "-109", 3 }, { 0, "Hope Ranch Base", "-92", 1 },
            { 1, "kc6xyz-tdeck", "-120", 2 }, { 0, "Carpinteria Hilltop", "-104", 1 } };
        lo.n = 8; lo.total = 23;
        for (int i = 0; i < 8; i++) { lo.row[i].net = rows[i].net; snprintf(lo.row[i].name, sizeof lo.row[i].name, "%s", rows[i].n); snprintf(lo.row[i].right, sizeof lo.row[i].right, "%s", rows[i].r); lo.row[i].right_c = rows[i].c; }
        if (lo.view == UI_LORA_PKTS) {
            static const char *const pk[] = { "TEXT Anyone near UCSB?", "ADVERT REPEATER SB Mesa", "POSITION 34.4211 -119.70", "NODEINFO GRR Goleta Ridge",
                                              "UPLINK 260B4F1C FCNT 812", "PUBLIC Mike: test from IV", "TELEMETRY BATT 87%", "ENCRYPTED !a3f29c10 CH 1F" };
            for (int i = 0; i < 8; i++) snprintf(lo.row[i].name, sizeof lo.row[i].name, "%s", pk[i]);
            lo.total = 412; lo.sel = 0;
        }
        snprintf(lo.title, sizeof lo.title, lo.view == UI_LORA_NODE ? "NODE" : "PACKET");
        static const struct { const char *k, *v; int c; } kn[] = {
            { "NAME", "Goleta Ridge Router", 0 }, { "ID", "!433c4a08  GRR", 1 }, { "NET", "MESHTASTIC LONGFAST", 1 }, { "ROLE", "ROUTER  HELTEC V3", 0 },
            { "HEARD", "12S AGO  41 PKTS", 0 }, { "SIGNAL", "-88 DBM  SNR 6.2", 1 }, { "HOPS", "0 (DIRECT)", 0 }, { "BATT", "87%", 0 },
            { "POS", "34.45210 -119.83410", 0 }, { "DIST", "2.4 KM", 1 } };
        static const struct { const char *k, *v; int c; } kp[] = {
            { "NET", "MESHTASTIC LONGFAST", 1 }, { "FREQ", "906.875 SF11 BW250", 0 }, { "SIGNAL", "-97 DBM  SNR 5.25", 1 }, { "FROM", "!433c4a08 Goleta Ridge", 0 },
            { "TYPE", "TEXT", 1 }, { "INFO", "Anyone near UCSB?", 0 }, { "LEN", "40 BYTES", 0 }, { "", "FFFFFFFF084A3C43A25D0C28", 3 },
            { "", "00080008FC383FF6194371FE", 3 }, { "", "2B6C", 3 } };
        if (lo.view == UI_LORA_NODE) { lo.kv_n = 10; for (int i = 0; i < 10; i++) { snprintf(lo.kv[i].k, 8, "%s", kn[i].k); snprintf(lo.kv[i].v, 30, "%s", kn[i].v); lo.kv[i].c = kn[i].c; } }
        else { lo.kv_n = 10; for (int i = 0; i < 10; i++) { snprintf(lo.kv[i].k, 8, "%s", kp[i].k); snprintf(lo.kv[i].v, 30, "%s", kp[i].v); lo.kv[i].c = kp[i].c; } }
        lo.chat_net = UI_LNET_MT; snprintf(lo.chat_preset, sizeof lo.chat_preset, "LONGFAST");
        static const struct { const char *w, *t; bool mine, sent; } ch[] = {
            { "Sigil-F0FC", "copy that, heading out to Goleta pier now", true, true },
            { "Goleta Ridge", "Good signal here, -88. Anyone near UCSB tonight?", false, false },
            { "kc6xyz", "testing from the mesa", false, false }, { "Hope Ranch Base", "morning all", false, false } };
        lo.chat_n = 4;
        for (int i = 0; i < 4; i++) { snprintf(lo.chat[i].who, 24, "%s", ch[i].w); snprintf(lo.chat[i].text, 200, "%s", ch[i].t); lo.chat[i].mine = ch[i].mine; lo.chat[i].sent = ch[i].sent; }
        snprintf(lo.compose, sizeof lo.compose, "on my way");
        for (int i = 0; i < UI_LORA_BINS; i++) lo.spec[i] = (int8_t)(-118 + (i * 7) % 9);
        lo.spec[19] = -84; lo.spec[20] = -79; lo.spec[34] = -96; lo.spec[44] = -101; lo.spec[103] = -90;
        lo.marks = 3; lo.mark_mhz[0] = 906.875; lo.mark_net[0] = 0; lo.mark_mhz[1] = 910.525; lo.mark_net[1] = 1; lo.mark_mhz[2] = 927.875; lo.mark_net[2] = 1;
    }
    if (argc > 3) s.band = atoi(argv[3]);                // 0 2.4G, 1 5G, 2 dual            // 0 live, 1 status, 2 menu, 3 upload
    for (int i = 0; i < UI_HIST; i++) { s.wifi_hist[i] = (i * 37 + 60) % 256; s.ble_hist[i] = (i * 91 + 20) % 256; }
    s.menu_anim = 256;
    if (argc == 5) s.up_retry = atoi(argv[4]);              // upload screen: files with a failed upload
    if (argc > 5) ui_render_wipe(fb, &s, 2, false, atoi(argv[4]), s.screen, atoi(argv[5]));   // from-screen, wipe step
    else ui_render(fb, &s, 2, false);
    FILE *f = fopen(argc > 1 ? argv[1] : "ui.ppm", "wb");
    fprintf(f, "P6\n%d %d\n255\n", UI_W, UI_H);
    for (int i = 0; i < UI_W * UI_H; i++) {
        uint16_t c = fb[i];
        unsigned char rgb[3] = { (c >> 11) << 3, ((c >> 5) & 63) << 2, (c & 31) << 3 };
        fwrite(rgb, 1, 3, f);
    }
    fclose(f);
    return 0;
}
