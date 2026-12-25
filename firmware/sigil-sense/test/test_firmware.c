// Host-side unit tests for the firmware's pure logic (protocol, NMEA, security).
// Build (the LoRa crypto uses ESP-IDF's copy of mbedtls; M=$IDF_PATH/components/mbedtls/mbedtls):
//   cc -I../main -I$M/include test_firmware.c ../main/sigil_proto.c ../main/nmea.c ../main/secparse.c ../main/wigle.c
//      ../main/upload_fmt.c ../main/cluster_proto.c ../main/led_pattern.c ../main/lora_proto.c ../main/lora_crypto.c ../main/detect_sig.c ../main/logdedup.c ../main/upload_db.c $IDF_PATH/components/json/cJSON/cJSON.c -I$IDF_PATH/components/json/cJSON
//      $M/library/aes.c $M/library/aesni.c $M/library/aesce.c $M/library/sha256.c $M/library/platform_util.c -lm
#include "sigil_proto.h"
#include "nmea.h"
#include "lc76g.h"
#include "led_pattern.h"
#include "wigle.h"
#include "secparse.h"
#include "upload_fmt.h"
#include "cluster_proto.h"
#include "lora_proto.h"
#include "lora_crypto.h"
#include "detect_sig.h"
#include "logdedup.h"
#include "upload_db.h"
#include "hop_plan.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>

// Collector for decoded cluster records (DATA batch tests).
static cluster_rec_t g_recs[64];
static int g_rec_n;
static void collect_rec(const cluster_rec_t *r, void *ctx) {
    (void)ctx;
    if (g_rec_n < (int)(sizeof g_recs / sizeof g_recs[0])) g_recs[g_rec_n++] = *r;
}

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } } while (0)
#define CONTAINS(hay, needle) CHECK(strstr(hay, needle) != NULL, needle " in " #hay)

static int fix_count = 0;
static sigil_gps_t last_fix;
static bool on_fix(const sigil_gps_t *g, void *ctx) { (void)ctx; last_fix = *g; fix_count++; return true; }

static int same(led_rgb_t a, led_rgb_t b) { return a.r == b.r && a.g == b.g && a.b == b.b; }
static int lit(led_rgb_t a) { return a.r || a.g || a.b; }
// Counts separate flashes in a window and returns the colour of the first one.
static int flashes(const led_state_t *st, uint32_t from, uint32_t to, led_rgb_t *first) {
    int n = 0, was = 0;
    for (uint32_t t = from; t < to; t += 10) {
        led_rgb_t c = led_pattern(st, t);
        if (lit(c) && !was) { if (!n && first) *first = c; n++; }
        was = lit(c);
    }
    return n;
}
static int hexb(const char *h, uint8_t *o) { int n = 0; while (h[0] && h[1]) { unsigned v; sscanf(h, "%2x", &v); o[n++] = (uint8_t)v; h += 2; } return n; }
static void test_lora(void) {
    lp_presets_init();
    // Meshtastic default slots match the Meshtastic firmware / Kismet (US LongFast 906.875).
    CHECK(lp_preset(LP_P_MT_LONGFAST)->freq > 906.874 && lp_preset(LP_P_MT_LONGFAST)->freq < 906.876, "LongFast default slot 906.875");
    CHECK(lp_mt_chan_hash("LongFast", LP_MT_DEFAULT_KEY, 16) == 0x08, "LongFast channel hash 0x08");
    uint8_t sw[2]; lp_sync_regs(0x2B, sw); CHECK(sw[0] == 0x24 && sw[1] == 0xB4, "sync 0x2B -> 0x24B4");
    lp_sync_regs(0x12, sw); CHECK(sw[0] == 0x14 && sw[1] == 0x24, "sync 0x12 -> 0x1424");
    CHECK(lp_bw_code(62.5f) == 0x03 && lp_bw_code(250) == 0x05 && lp_bw_code(99) == -1, "bandwidth codes");
    CHECK(!lp_ldro(11, 250) && lp_ldro(12, 125), "low data rate optimise");
    // A real LongFast frame (from Kismet's lorapipe example): decrypts to TEXT "test".
    uint8_t pk[64];
    int n = hexb("FFFFFFFF084A3C43A25D0C2800080008FC383FF6194371FE2B6C", pk);
    lp_mt_hdr_t h;
    CHECK(lp_mt_header(pk, (size_t)n, &h) && h.dest == 0xFFFFFFFF && h.from == 0x433C4A08 && h.chan == 0x08, "mt header");
    uint8_t iv[16]; lp_mt_nonce(h.id, h.from, iv);
    CHECK(lc_aes_ctr(LP_MT_DEFAULT_KEY, 16, iv, pk + 16, (size_t)n - 16), "mt decrypt");
    lp_mt_data_t d;
    CHECK(lp_mt_data(pk + 16, (size_t)n - 16, &d) && d.port == LP_PORT_TEXT && d.len == 4 && !memcmp(d.payload, "test", 4), "mt sample is TEXT test");
    // Build and parse back a NodeInfo user record.
    uint8_t u[96], dbuf[128];
    size_t un = lp_mt_build_user(u, sizeof u, 0xF68EF0FC, "Sigil-F0FC", "F0FC", LP_MT_HW_T_DECK);
    size_t dn = lp_mt_build_data(dbuf, sizeof dbuf, LP_PORT_NODEINFO, u, un);
    lp_mt_user_t us;
    CHECK(dn && lp_mt_data(dbuf, dn, &d) && d.port == LP_PORT_NODEINFO && lp_mt_user(d.payload, d.len, &us) &&
          !strcmp(us.id, "!f68ef0fc") && !strcmp(us.long_name, "Sigil-F0FC") && !strcmp(us.short_name, "F0FC") && us.hw_model == 50, "mt nodeinfo round trip");
    // MeshCore Public channel: hash 0x11, encrypt/decrypt round trip, wrong key fails the MAC.
    CHECK(lc_mc_chan_hash(LP_MC_PUBLIC_KEY) == 0x11, "MeshCore Public hash 0x11");
    uint8_t plain[200], blob[220], pkt[256], back[220];
    size_t pn = lp_mc_grp_plain(plain, sizeof plain, 1794830400u, "Sigil-F0FC", "hello mesh");
    size_t bl = lc_mc_encrypt(LP_MC_PUBLIC_KEY, plain, pn, blob, sizeof blob);
    size_t pl = lp_mc_build_grp(pkt, sizeof pkt, 0x11, blob, bl);
    lp_mc_pkt_t m;
    CHECK(pl && lp_mc_parse(pkt, pl, &m) && m.type == LP_MC_GRP_TXT && m.route == 1 && m.path_count == 0, "mc group packet parses");
    size_t bn = lc_mc_decrypt(LP_MC_PUBLIC_KEY, m.payload + 1, m.payload_len - 1, back, sizeof back);
    lp_mc_grp_text_t t;
    CHECK(bn && lp_mc_grp_text(back, bn, &t) && !strcmp(t.sender, "Sigil-F0FC") && !strcmp(t.text, "hello mesh") && t.timestamp == 1794830400u, "mc group text round trip");
    uint8_t wrong[16] = { 1 };
    CHECK(lc_mc_decrypt(wrong, m.payload + 1, m.payload_len - 1, back, sizeof back) == 0, "mc wrong key rejected by MAC");
    // MeshCore advert: key, timestamp, signature, flags (repeater + location + name).
    uint8_t adv[140] = { 0 };
    adv[0] = 0x01 | LP_MC_ADVERT << 2; adv[1] = 0x42;    // flood, 2 hops with 2-byte hashes
    size_t at = 2 + 4;
    for (int i = 0; i < 32; i++) adv[at + i] = (uint8_t)(0xA0 + i);
    at += 32 + 4 + 64;
    adv[at++] = 0x02 | 0x10 | 0x80;
    int32_t la = 34420000, lo = -119700000;
    memcpy(adv + at, &la, 4); memcpy(adv + at + 4, &lo, 4); at += 8;
    memcpy(adv + at, "SB Mesa", 7); at += 7;
    lp_mc_advert_t a;
    CHECK(lp_mc_parse(adv, at, &m) && m.type == LP_MC_ADVERT && m.path_count == 2 && m.hash_size == 2, "mc advert header + path");
    CHECK(lp_mc_advert(m.payload, m.payload_len, &a) && a.node_type == 2 && a.has_pos && a.lat_e6 == la && !strcmp(a.name, "SB Mesa") && a.pubkey[0] == 0xA0, "mc advert fields");
    // LoRaWAN: a join request and an uplink.
    uint8_t j[23] = { 0x00 };
    for (int i = 0; i < 8; i++) { j[1 + i] = (uint8_t)(0x10 + i); j[9 + i] = (uint8_t)(0x70 + i); }
    lp_lw_t f;
    CHECK(lp_lw_parse(j, 23, &f) && f.mtype == LP_LW_JOIN_REQ && f.dev_eui == 0x7776757473727170ULL, "lorawan join request");
    uint8_t up[] = { 0x40, 0x1C, 0x4F, 0x0B, 0x26, 0x00, 0x2C, 0x03, 0x01, 0xAA, 0xBB, 0x11, 0x22, 0x33, 0x44 };
    CHECK(lp_lw_parse(up, sizeof up, &f) && f.mtype == LP_LW_UNCONF_UP && f.dev_addr == 0x260B4F1C && f.fcnt == 812 && f.fport == 1, "lorawan uplink");
    // Fuzz: random and truncated input never crashes the decoders.
    srand(7);
    for (int r = 0; r < 20000; r++) {
        uint8_t b[256]; size_t len = (size_t)(rand() % 256);
        for (size_t i = 0; i < len; i++) b[i] = (uint8_t)rand();
        lp_mt_header(b, len, &h); lp_mt_data(b, len, &d); lp_mt_user(b, len, &us);
        lp_mt_pos_t ps; lp_mt_position(b, len, &ps); lp_mt_telem_t te; lp_mt_telemetry(b, len, &te);
        if (lp_mc_parse(b, len, &m)) { lp_mc_advert(m.payload, m.payload_len, &a); lp_mc_grp_text(m.payload, m.payload_len, &t); }
        lp_lw_parse(b, len, &f);
    }
    CHECK(1, "lora decoders survive random input");
    char asc[16]; const uint8_t utf[] = { 'h', 0xF0, 0x9F, 0x98, 0x80, 'i' };
    lp_ascii(asc, sizeof asc, utf, sizeof utf);
    CHECK(!strcmp(asc, "h?i"), "emoji becomes one ?");
    CHECK(lp_unix(2026, 11, 16, 12, 0, 0) == 1794830400LL, "unix time");
    double dm = lp_dist_m(34.4208, -119.6982, 34.4140, -119.8489);
    CHECK(dm > 13500 && dm < 14200, "distance Santa Barbara to Goleta ~13.9 km");
}

static void test_detect(void) {
    ds_hit_t h;
    // Wi-Fi MAC prefixes: every table row is reachable (the table must stay sorted).
    const uint8_t axon[6] = { 0x00, 0x25, 0xDF, 1, 2, 3 }, flock[6] = { 0xB4, 0x1E, 0x52, 9, 9, 9 }, ring[6] = { 0xFC, 0x9C, 0x98, 0, 0, 1 };
    const uint8_t phone[6] = { 0x3A, 0x11, 0x22, 0x33, 0x44, 0x55 };
    CHECK(ds_wifi_mac(axon, &h) && h.type == DT_AXON && h.conf == DS_HIGH, "Axon OUI");
    CHECK(ds_wifi_mac(flock, &h) && h.type == DT_FLOCK, "Flock OUI");
    CHECK(ds_wifi_mac(ring, &h) && h.type == DT_CAMERA && !ds_alerts(h.type), "Arlo OUI is log-only camera");
    CHECK(!ds_wifi_mac(phone, &h), "random phone MAC no match");
    // Network names
    CHECK(ds_ssid("Flock", &h) && h.type == DT_FLOCK, "SSID Flock exact");
    CHECK(!ds_ssid("Flockhart Family", &h), "SSID Flockhart not Flock");
    CHECK(ds_ssid("AB3-123456", &h) && h.type == DT_AXON, "SSID Axon body 3");
    CHECK(ds_ssid("Pineapple_ABCD", &h) && h.type == DT_PINEAPPLE, "SSID pineapple");
    // Bluetooth adverts
    const uint8_t airtag[] = { 0x02, 0x01, 0x06, 0x07, 0xFF, 0x4C, 0x00, 0x12, 0x19, 0x10, 0xAA };
    const uint8_t airpods[] = { 0x1E, 0xFF, 0x4C, 0x00, 0x07, 0x19, 0x01, 0x02 };
    const uint8_t smarttag[] = { 0x05, 0x16, 0x5A, 0xFD, 0x01, 0x02 };
    const uint8_t findhub[] = { 0x05, 0x16, 0xAA, 0xFE, 0x41, 0x00 }, eddystone[] = { 0x05, 0x16, 0xAA, 0xFE, 0x10, 0x00 };
    const uint8_t flipper[] = { 0x03, 0x03, 0x82, 0x30 };
    const uint8_t meta[] = { 0x05, 0xFF, 0xAB, 0x01, 0x00, 0x00 };
    CHECK(ds_ble(airtag, sizeof airtag, "", &h) && h.type == DT_AIRTAG && ds_is_tracker(h.type) && !ds_alerts(h.type), "AirTag away from owner");
    CHECK(!ds_ble(airpods, sizeof airpods, "", &h), "AirPods are not trackers");
    CHECK(ds_ble(smarttag, sizeof smarttag, "", &h) && h.type == DT_SMARTTAG, "SmartTag");
    {   // LoRa mesh nodes over Bluetooth
        static const uint8_t mt[] = { 0x02, 0x01, 0x06, 0x11, 0x07, 0xfd, 0xea, 0x73, 0xe2, 0xca, 0x5d, 0xa8, 0x9f, 0x1f, 0x46, 0xa8, 0x15, 0x18, 0xb2, 0xa1, 0x6b };
        CHECK(ds_ble(mt, sizeof mt, "", &h) && h.type == DT_MESH && h.conf == DS_HIGH && !ds_alerts(h.type), "Meshtastic by service UUID, never alerts");
        static const uint8_t plain[] = { 0x02, 0x01, 0x06 };
        CHECK(ds_ble(plain, sizeof plain, "Meshtastic_1a2b", &h) && h.type == DT_MESH && h.conf == DS_MED, "Meshtastic by name");
        CHECK(ds_ble(plain, sizeof plain, "MeshCore-Node", &h) && h.type == DT_MESH && !strcmp(h.label, "MeshCore"), "MeshCore by name");
        CHECK(!ds_ble(plain, sizeof plain, "Mesh router", &h), "other mesh names are not nodes");
        CHECK(!strcmp(ds_type_name(DT_MESH), "MESH NODE") && !strcmp(ds_type_name(DT_WATCH), "WATCH"), "type names, WATCH unchanged");
    }
    CHECK(ds_ble(findhub, sizeof findhub, "", &h) && h.type == DT_FINDHUB, "Find Hub");
    CHECK(!ds_ble(eddystone, sizeof eddystone, "", &h), "plain Eddystone ignored");
    CHECK(ds_ble(flipper, sizeof flipper, "", &h) && h.type == DT_FLIPPER && h.conf == DS_HIGH, "Flipper UUID");
    CHECK(ds_ble(meta, sizeof meta, "", &h) && h.type == DT_GLASSES, "Meta company ID");
    CHECK(ds_ble(NULL, 0, "HC-05", &h) && h.type == DT_SKIMMER, "skimmer module name");
    CHECK(ds_ble(NULL, 0, "FS-1A2B3C", &h) && h.type == DT_FLOCK, "Flock FS- name");
    CHECK(!ds_ble(NULL, 0, "FS-ZZZZ", &h), "FS- needs hex");
    CHECK(!ds_ble(NULL, 0, "Maxon speaker", &h), "Maxon is not Axon");
    const uint8_t bwc[] = { 0x0A, 0x09, 'B', 'W', 'C', 'D', 'E', 'V', 'I', 'C', 'E' };
    CHECK(ds_ble(bwc, sizeof bwc, "BWCDEVICE", &h) && h.type == DT_AXON && h.conf == DS_HIGH, "Axon BWCDEVICE");
    // Remote ID over BLE: service data FFFA, app code 0x0D, counter, then a Basic ID message.
    uint8_t rid[4 + 2 + 25] = { 0x1E, 0x16, 0xFA, 0xFF, 0x0D, 0x01, 0x02 };
    memcpy(rid + 8, "1581F5FJD239C00DS01", 19);
    CHECK(ds_ble(rid, sizeof rid, "", &h) && h.type == DT_DRONE && !strcmp(h.serial, "1581F5FJD239C00DS01"), "Remote ID serial");
    uint8_t loc[25] = { 0x12 };
    int32_t la = 344200000, lo = -1197000000;
    memcpy(loc + 5, &la, 4); memcpy(loc + 9, &lo, 4);
    CHECK(ds_remote_id(loc, sizeof loc, &h) && h.has_pos && h.lat > 34.41 && h.lat < 34.43 && h.lon < -119.6, "Remote ID location");
    // Pwnagotchi beacon JSON
    const char *pw = "\xDE\x30{\"name\":\"kitty\",\"pwnd_tot\":12,\"face\":\"(^_^)\"}";
    CHECK(ds_wifi_ies((const uint8_t *)pw, strlen(pw), &h) && h.type == DT_PWNAGOTCHI && strstr(h.label, "kitty"), "Pwnagotchi");
    // Deauth flood: 11 frames from one sender is fine, the 12th within 3 s is a flood, then quiet.
    ds_deauth_t d; memset(&d, 0, sizeof d);
    const uint8_t tx[6] = { 1, 2, 3, 4, 5, 6 };
    bool fl = false;
    for (int i = 0; i < 11; i++) fl |= ds_deauth_feed(&d, tx, false, 1000 + i * 100);
    CHECK(!fl, "11 deauths: no flood");
    CHECK(ds_deauth_feed(&d, tx, false, 2200), "12th deauth in 3 s: flood");
    CHECK(!ds_deauth_feed(&d, tx, false, 2300), "then quiet for a minute");
    memset(&d, 0, sizeof d);
    fl = false;
    for (int i = 0; i < 20; i++) fl |= ds_deauth_feed(&d, tx, false, 1000 + i * 400);   // slow: 8 s
    CHECK(!fl, "slow deauths are not a flood");
    // Following: same spot for an hour is not following; three places over 2 km in 20 min is.
    ds_follow_t f; memset(&f, 0, sizeof f);
    bool fo = false;
    for (int i = 0; i < 60; i++) fo |= ds_follow_feed(&f, 34.4208, -119.6982, 1000 + i * 60);
    CHECK(!fo && !f.following, "stationary tracker is not following");
    memset(&f, 0, sizeof f);
    fo = ds_follow_feed(&f, 34.4208, -119.6982, 1000);
    fo |= ds_follow_feed(&f, 34.4208, -119.7100, 1400);      // ~1.1 km west
    fo |= ds_follow_feed(&f, 34.4208, -119.7250, 1800);      // ~2.5 km
    CHECK(fo && f.following && f.places == 3, "tracker across 3 places, 2.5 km, 13 min: following");
    // Watch list
    const uint8_t m[6] = { 0xAA, 0xBB, 0xCC, 1, 2, 3 };
    CHECK(ds_watch_valid("AA:BB") && !ds_watch_valid("*a*") , "watch pattern validity");
    CHECK(ds_watch_match("aa:bb:cc", m, "") && !ds_watch_match("AA:BB:CD", m, ""), "watch MAC prefix");
    CHECK(ds_watch_match("Galaxy*Buds", m, "galaxy s24 buds") && !ds_watch_match("Galaxy*Buds", m, "Pixel"), "watch glob");
    CHECK(ds_watch_match("Tesla", m, "Tesla Model 3"), "watch plain prefix");
}

static void test_led_pattern(void) {
    led_state_t st = { .status = LED_ST_NODE_PAIRED };
    led_rgb_t c = {0};
    CHECK(flashes(&st, 0, LED_CYCLE_MS, &c) == 1 && c.r > c.b && c.b > c.g, "paired node: one pink flash, no gauge = nothing else");
    st.status = LED_ST_NODE_SEARCH;
    CHECK(flashes(&st, 0, LED_CYCLE_MS, &c) == 2 && c.r == 255 && c.g == 255 && c.b == 255, "searching node: double white");
    st.status = LED_ST_CORE; flashes(&st, 0, 300, &c); CHECK(c.r == 0 && c.g > 0 && c.b > 0, "core: cyan");
    st.status = LED_ST_SOLO; flashes(&st, 0, 300, &c); CHECK(c.b > c.r && c.b > c.g, "standalone: blue");
    st.status = LED_ST_NODE_PAIRED; st.batt_present = true;
    led_rgb_t b = {0};
    st.batt_pct = 80; CHECK(flashes(&st, 0, LED_CYCLE_MS, NULL) == 2, "status flash + battery flash");
    flashes(&st, 600, LED_CYCLE_MS, &b); CHECK(b.g == 255 && b.r == 0, "80%: green");
    st.batt_pct = 30; flashes(&st, 600, LED_CYCLE_MS, &b); CHECK(b.r == 255 && b.g > 0 && b.g < 255, "30%: orange");
    st.batt_pct = 15; CHECK(flashes(&st, 600, LED_CYCLE_MS, &b) == 1 && b.r == 255 && !b.g, "15%: one red");
    st.batt_pct = 5;  CHECK(flashes(&st, 600, LED_CYCLE_MS, &b) == 2 && b.r == 255, "5%: double red");
    st.batt_pct = 5; st.charging = true;
    CHECK(flashes(&st, 600, LED_CYCLE_MS, &b) == 2 && b.g == 255 && !b.r, "charging: double green");
    CHECK(!lit(led_pattern(&st, 2000)) && same(led_pattern(&st, 50), led_pattern(&st, 50 + LED_CYCLE_MS)), "dark between cycles, repeats every cycle");
}

static int plan_has(const uint8_t *l, int n, int ch) { for (int i = 0; i < n; i++) if (l[i] == ch) return 1; return 0; }
static void test_channel_plan(void) {
    uint8_t lists[CL_MAX_NODES][CL_MAX_CHANS], nch[CL_MAX_NODES];
    // one dual-band node, core home 6: it gets every other channel, 2.4 and 5
    uint8_t one[1] = { CL_CAP_2G4 | CL_CAP_5G };
    cl_plan_auto(one, 1, 6, lists, nch);
    CHECK(nch[0] == 21, "one node: all 21 non-home channels");
    CHECK(!plan_has(lists[0], nch[0], 6), "home channel left to the core");
    CHECK(plan_has(lists[0], nch[0], 1) && plan_has(lists[0], nch[0], 11), "busy 2.4 channels first");
    // two dual-band nodes: every channel exactly once, loads within one heavy channel
    uint8_t two[2] = { CL_CAP_2G4 | CL_CAP_5G, CL_CAP_2G4 | CL_CAP_5G };
    cl_plan_auto(two, 2, 6, lists, nch);
    int total = nch[0] + nch[1], dup = 0;
    for (int i = 0; i < nch[0]; i++) dup += plan_has(lists[1], nch[1], lists[0][i]);
    CHECK(total == 21 && dup == 0, "two nodes: all 21 non-home channels, none twice");
    // a 2.4-only node never gets 5 GHz; the dual-band node takes all of 5 GHz
    uint8_t mix[2] = { CL_CAP_2G4, CL_CAP_2G4 | CL_CAP_5G };
    cl_plan_auto(mix, 2, 6, lists, nch);
    int five_on_24 = 0, five_on_dual = 0;
    for (int i = 0; i < nch[0]; i++) five_on_24 += lists[0][i] > 14;
    for (int i = 0; i < nch[1]; i++) five_on_dual += lists[1][i] > 14;
    CHECK(five_on_24 == 0 && five_on_dual == 9, "2.4-only node gets no 5 GHz; the other gets all nine");
    // unknown caps (0xff) are treated as dual-band
    uint8_t unk[1] = { 0xff };
    cl_plan_auto(unk, 1, 1, lists, nch);
    CHECK(plan_has(lists[0], nch[0], 36), "unknown caps: assume 5 GHz too");
    // parser
    uint8_t c[CL_MAX_CHANS];
    CHECK(cl_parse_chans("1,6,11,36", c) == 4 && c[3] == 36, "parse 1,6,11,36");
    CHECK(cl_parse_chans("1, 165", c) == 2 && c[1] == 165, "parse with spaces, 165");
    CHECK(cl_parse_chans("1,1", c) == -1, "reject repeats");
    CHECK(cl_parse_chans("15", c) == -1 && cl_parse_chans("37", c) == -1 && cl_parse_chans("x", c) == -1, "reject bad channels");
    CHECK(cl_parse_chans("", c) == -1, "reject empty");
}

static void test_short_id(void) {
    const uint8_t a[6] = { 0x02, 0x00, 0x00, 0x10, 0xA1, 0xB0 }, b[6] = { 0, 0, 0, 0, 0x0A, 0x04 };
    char id[CL_ID_LEN];
    cl_short_id(a, id); CHECK(strcmp(id, "A1B0") == 0, "short id from MAC");
    cl_short_id(b, id); CHECK(strcmp(id, "0A04") == 0, "short id keeps leading zeros");
}

// SD log repeat filter: the Biscuit's per-drive rule.
static void test_logdedup(void) {
    static logdedup_ent_t buf[64];
    logdedup_t d;
    logdedup_init(&d, buf, 64);
    uint8_t ap[6] = {0x11,0x22,0x33,0x44,0x55,0x66}, own[6] = {0x02,0x00,0x00,0x50,0x01,0xFE}, m[6];
    double la = 40.700000, lo = -74.000000;
    CHECK(logdedup_admit(&d, false, ap, la, lo), "wifi first sighting logged");
    CHECK(!logdedup_admit(&d, false, ap, la, lo), "wifi same spot not logged");
    CHECK(!logdedup_admit(&d, false, ap, la + 0.0001, lo), "wifi 11 m away not logged");
    CHECK(logdedup_admit(&d, false, ap, la + 0.0003, lo), "wifi 33 m away logged once more");
    CHECK(!logdedup_admit(&d, false, ap, la + 0.01, lo), "wifi never a third row");
    CHECK(logdedup_admit(&d, true, ap, la, lo), "ble with the same address is a different device");
    CHECK(!logdedup_admit(&d, true, ap, la + 0.01, lo), "ble only once even after moving");
    logdedup_add_own(&d, own);
    CHECK(!logdedup_admit(&d, true, own, la, lo), "own address never logged");
    logdedup_reset(&d);
    CHECK(logdedup_admit(&d, false, ap, la, lo) && logdedup_admit(&d, true, ap, la, lo), "new drive logs again");
    CHECK(!logdedup_admit(&d, true, own, la, lo), "own address survives a reset");
    for (int g = 0; g < 600; g++) logdedup_reset(&d);       // generation counter wraps
    CHECK(logdedup_admit(&d, false, ap, la, lo), "after gen wrap a device is new");
    CHECK(!logdedup_admit(&d, false, ap, la, lo), "after gen wrap repeats still caught");
    logdedup_reset(&d);
    for (int i = 0; i < 48; i++) { uint8_t x[6] = {1,2,3,4,5,(uint8_t)i}; logdedup_admit(&d, false, x, la, lo); }
    CHECK(d.used == 48 && d.resets_full == 0, "48 of 64 fit");
    uint8_t y[6] = {9,9,9,9,9,9};
    CHECK(logdedup_admit(&d, false, y, la, lo) && d.resets_full == 1 && d.used == 1, "full table starts over");
    CHECK(logdedup_parse_mac("02:00:00:50:01:FE", m) && !memcmp(m, own, 6), "parse mac");
    CHECK(!logdedup_parse_mac("02:00:00:50:01", m) && !logdedup_parse_mac("02:00:00:50:01:FE:00", m)
          && !logdedup_parse_mac("4G:1B:F6:8E:F0:FE", m), "bad macs rejected");
}

// Upload receipts in uploads.json.
static void test_updb(void) {
    updb_t db = {0};
    CHECK(updb_set(&db, 25, UP_WIGLE, true, "2026-11-23 05:03:50", NULL, 0, NULL), "set sent");
    CHECK(updb_set(&db, 23, UP_WDG, false, "2026-11-23 05:04:00", "too_big", 413, "File \"big\", sorry\n"), "set failed");
    CHECK(db.n == 2 && db.f[0].no == 23 && db.f[1].no == 25, "kept in order");
    char *j = updb_dump(&db);
    CHECK(j && strstr(j, "\"sigil_0025.csv\":{\"wigle\":{\"uploaded\":\"2026-11-23 05:03:50\"}}"), "dump sent");
    CHECK(j && strstr(j, "\\\"big\\\"") && strstr(j, "\\n"), "dump escapes msg");
    updb_t b = {0};
    CHECK(j && updb_parse(&b, j), "parse own dump");
    updb_file_t *f = updb_get(&b, 23, false);
    CHECK(f && f->svc[UP_WDG].state == UPDB_FAILED && f->svc[UP_WDG].http == 413
          && !strcmp(f->svc[UP_WDG].result, "too_big") && !strcmp(f->svc[UP_WDG].msg, "File \"big\", sorry\n"), "failed round trip");
    f = updb_get(&b, 25, false);
    CHECK(f && f->svc[UP_WIGLE].state == UPDB_SENT && f->svc[UP_WDG].state == UPDB_NONE, "sent round trip");
    free(j);
    updb_set(&b, 23, UP_WDG, true, "2026-11-24 00:00:00", NULL, 0, NULL);
    f = updb_get(&b, 23, false);
    CHECK(f->svc[UP_WDG].state == UPDB_SENT && !f->svc[UP_WDG].msg[0], "success replaces failure");
    updb_remove(&b, 23);
    CHECK(b.n == 1 && !updb_get(&b, 23, false), "remove");
    CHECK(!updb_parse(&b, "not json") && !updb_parse(&b, "{\"version\":1}") && b.n == 1, "bad json leaves table alone");
    CHECK(updb_parse(&b, "{\"version\":1,\"files\":{\"sigil_0007.csv.bak\":{\"wigle\":{\"uploaded\":\"x\"}},"
                         "\"sigil_0008.csv\":{\"wdg\":{\"uploaded\":\"y\"},\"other\":1}}}") && b.n == 1
          && updb_get(&b, 8, false)->svc[UP_WDG].state == UPDB_SENT, "parse ignores foreign names and keys");
    j = updb_dump(&(updb_t){0});
    CHECK(j && updb_parse(&b, j) && b.n == 0, "empty table round trip");
    free(j);
    updb_free(&db); updb_free(&b);
}

// Our own boards on the air: the control-service UUID in an advert, and derived MACs.
static void test_peers(void) {
    uint8_t adv[3 + 18 + 4];
    int n = 0;
    adv[n++] = 2; adv[n++] = 0x01; adv[n++] = 0x06;                        // flags
    adv[n++] = 17; adv[n++] = 0x07; memcpy(adv + n, SIGIL_SVC_UUID_LE, 16); n += 16;
    CHECK(sigil_adv_is_board(adv, n), "sigil service in advert");
    adv[3 + 2 + 15] ^= 1;
    CHECK(!sigil_adv_is_board(adv, n), "other 128-bit uuid");
    adv[3 + 2 + 15] ^= 1;
    CHECK(!sigil_adv_is_board(adv, n - 1), "truncated advert");
    uint8_t tag[] = { 2, 0x01, 0x06, 3, 0x03, 0x6f, 0xfd };               // a 16-bit UUID tag (exposure notification)
    CHECK(!sigil_adv_is_board(tag, sizeof tag) && !sigil_adv_is_board(NULL, 0), "ordinary adverts");
    uint8_t bad[] = { 40, 0x07, 0 };                                       // length runs past the end
    CHECK(!sigil_adv_is_board(bad, sizeof bad), "malformed length");
    uint8_t base[6] = {0x02,0x00,0x00,0x50,0x01,0xFC}, bt[6] = {0x02,0x00,0x00,0x50,0x01,0xFE},
            far[6] = {0x02,0x00,0x00,0x50,0x02,0x00}, below[6] = {0x02,0x00,0x00,0x50,0x01,0xFB};
    CHECK(sigil_mac_near(base, base) && sigil_mac_near(base, bt), "base and bt address");
    CHECK(!sigil_mac_near(base, far) && !sigil_mac_near(base, below), "other addresses");
    uint8_t edge[6] = {0x02,0x00,0x00,0x10,0xC3,0xFF}, carry[6] = {0x02,0x00,0x00,0x10,0xC4,0x01};
    CHECK(sigil_mac_near(edge, carry), "base+2 across a byte");
}

// Biscuit Crumb LED: breathing, purple then green.
static void test_breathe(void) {
    led_state_t st = { .status = LED_ST_NODE_PAIRED, .breathe = true };
    led_rgb_t dark = led_pattern(&st, 0), mid = led_pattern(&st, LED_BREATH_MS / 2), quarter = led_pattern(&st, LED_BREATH_MS / 4);
    CHECK(!lit(dark), "breath starts dark");
    CHECK(mid.r == 150 && mid.g == 0 && mid.b == 255, "first breath peaks purple");
    CHECK(quarter.b > 0 && quarter.b < mid.b, "fades in between");
    led_rgb_t g = led_pattern(&st, LED_BREATH_MS + LED_BREATH_MS / 2);
    CHECK(g.r == 0 && g.g == 255 && g.b == 0, "second breath peaks green");
    CHECK(same(led_pattern(&st, 2 * LED_BREATH_MS + LED_BREATH_MS / 2), mid), "third breath purple again");
    int jumps = 0; led_rgb_t prev = led_pattern(&st, 0);
    for (uint32_t t = 20; t < 2 * LED_BREATH_MS; t += 20) {      // the LED task's 20 ms steps
        led_rgb_t c = led_pattern(&st, t);
        int d = abs(c.r - prev.r) + abs(c.g - prev.g) + abs(c.b - prev.b);
        if (d > 40) jumps++;
        prev = c;
    }
    CHECK(jumps == 0, "fade has no visible jumps");
    st.breathe = false;
    CHECK(same(led_pattern(&st, 0), (led_rgb_t){ 255, 20, 110 }), "without breathe the status flash is unchanged");
}

static void test_hop_plan(void) {
    static const uint8_t g24[] = {1, 6, 11, 2, 7, 3, 8, 4, 9, 5, 10, 12, 13};
    static const uint8_t g5[] = {36, 40, 44, 48, 149, 153, 157, 161, 165};
    uint8_t c[HOP_MAX];
    int n = hop_build_cycle(g24, 13, true, c, sizeof c);
    CHECK(n == 16, "2.4 cycle has 13 + 3 extra visits");
    int seen[200] = {0};
    for (int i = 0; i < n; i++) seen[c[i]]++;
    CHECK(seen[1] == 2 && seen[6] == 2 && seen[11] == 2 && seen[2] == 1 && seen[13] == 1, "1/6/11 twice, the rest once");
    int adj = 0;
    for (int i = 0; i < n; i++) adj += c[i] == c[(i + 1) % n];
    CHECK(adj == 0, "no channel twice in a row (wrapping)");
    uint8_t both[HOP_MAX];
    int nb = hop_merge(g24, 13, g5, 9, both, sizeof both);
    CHECK(nb == 22, "merged 2.4 + 5 GHz");
    int run24 = 0, maxrun = 0;
    for (int i = 0; i < nb; i++) { run24 = both[i] <= 14 ? run24 + 1 : 0; if (run24 > maxrun) maxrun = run24; }
    CHECK(maxrun <= 2, "bands interleaved evenly");
    n = hop_build_cycle(both, nb, true, c, sizeof c);
    CHECK(n == 25, "dual cycle 22 + 3");
    uint8_t three[] = {36, 40, 44};
    CHECK(hop_build_cycle(three, 3, true, c, sizeof c) == 3, "short lists are not weighted");
    CHECK(hop_build_cycle(three, 0, true, c, sizeof c) == 0, "empty list");
    CHECK(hop_dwell_ms(25, false, 0) == HOP_PARK_MS, "no fix: parked dwell");
    CHECK(hop_dwell_ms(25, true, 0.5) == HOP_PARK_MS, "walking pace: parked dwell");
    CHECK(hop_dwell_ms(25, true, 14) == HOP_MIN_MS, "dual band moving: floor at one beacon interval");
    CHECK(hop_dwell_ms(16, true, 14) == 156, "2.4 moving: 2.5 s pass");
    CHECK(hop_dwell_ms(4, true, 14) == HOP_PARK_MS, "short node slice keeps 250 ms");
}

// ---- LC76G over I2C: a made-up receiver that behaves the way the real one was measured to ----
static struct {
    bool fitted, idle, locked, deny;    // deny: another task holds the bus
    bool called, broken;                // called: woken inside this lock; broken: refuses everything
    uint32_t reg, len, forced;          // the last request; forced: answer this length instead
    char text[4096]; size_t n, at;
    int bad, probes, writes, max_read;  // bad: bus used without the lock
} s_rx;
static bool rx_probe(uint8_t a) { s_rx.bad += !s_rx.locked; s_rx.probes++; return s_rx.fitted && (a == 0x50 || a == 0x54 || a == 0x58); }
static bool rx_write(uint8_t a, const uint8_t *d, size_t n) {
    s_rx.bad += !s_rx.locked; s_rx.writes++;
    if (!s_rx.fitted || s_rx.broken) return false;
    if (a == 0x58) { if (s_rx.reg == 0xAA531000u && n == 1) s_rx.idle = false; return true; }
    if (a != 0x50) return false;
    if (n == 1) { s_rx.called = true; return true; }
    if (n != 8) return false;
    s_rx.reg = d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24;
    s_rx.len = d[4] | (uint32_t)d[5] << 8 | (uint32_t)d[6] << 16 | (uint32_t)d[7] << 24;
    return true;
}
static bool rx_read(uint8_t a, uint8_t *d, size_t n) {
    s_rx.bad += !s_rx.locked;
    if (!s_rx.fitted || s_rx.broken || a != 0x54 || n != s_rx.len) return false;
    if ((int)n > s_rx.max_read) s_rx.max_read = (int)n;
    if (s_rx.reg == 0xAA512000u) {
        if (s_rx.at + n > s_rx.n) return false;
        memcpy(d, s_rx.text + s_rx.at, n); s_rx.at += n;
        return true;
    }
    if (!s_rx.called || n != 4) return false;         // a length is only given inside the lock that woke it
    uint32_t v = s_rx.reg == 0xAA510004u ? 512 : s_rx.forced ? s_rx.forced : s_rx.idle ? 0 : (uint32_t)(s_rx.n - s_rx.at);
    for (int i = 0; i < 4; i++) d[i] = (uint8_t)(v >> (8 * i));
    return true;
}
static bool rx_lock(void) { if (s_rx.deny) return false; s_rx.bad += s_rx.locked; s_rx.locked = true; s_rx.called = false; return true; }
static void rx_unlock(void) { s_rx.locked = false; }
static void rx_pause(void) {}
static bool lc_fix_cb(const sigil_gps_t *g, void *ctx) { (void)g; ++*(int *)ctx; return true; }

static void test_lc76g(void) {
    static const lc76g_io_t io = { rx_probe, rx_write, rx_read, rx_lock, rx_unlock, rx_pause };
    static const char rmc[] = "$GPRMC,123519,A,0007.038,N,00011.000,E,022.4,084.4,230394,,*XX\r\n";
    uint8_t buf[256]; lc76g_t g; uint32_t now = 0xFFFFFF00u;   // the clock wraps during the test
    memset(&s_rx, 0, sizeof s_rx);

    lc76g_init(&g, &io, now);
    CHECK(lc76g_poll(&g, now, buf, sizeof buf) == 0 && !g.present && s_rx.writes == 0, "lc76g: nothing fitted, nothing written");
    int p = s_rx.probes;
    lc76g_poll(&g, now += LC76G_RECHECK_MS - 1, buf, sizeof buf);
    CHECK(s_rx.probes == p, "lc76g: not looked for again too soon");
    lc76g_poll(&g, ++now, buf, sizeof buf);
    CHECK(s_rx.probes > p, "lc76g: looked for again across the clock wrap");

    // Plugged in: five sentences come out whole, in short reads, and parse.
    char one[96]; unsigned ck = 0;
    for (const char *c = rmc + 1; *c != '*'; c++) ck ^= (unsigned char)*c;
    snprintf(one, sizeof one, "%.*s*%02X\r\n", (int)(strchr(rmc, '*') - rmc), rmc, ck);
    for (int i = 0; i < 5; i++) s_rx.n += (size_t)snprintf(s_rx.text + s_rx.n, sizeof s_rx.text - s_rx.n, "%s", one);
    s_rx.fitted = true;
    nmea_t nm; nmea_init(&nm);
    char got[4096]; size_t have = 0; int fixes = 0;
    for (int i = 0; i < 2000 && have < s_rx.n; i++) {
        int n = lc76g_poll(&g, now += 20, buf, sizeof buf);
        if (n > 0) { memcpy(got + have, buf, (size_t)n); have += (size_t)n; nmea_feed(&nm, (char *)buf, n, lc_fix_cb, &fixes); }
    }
    CHECK(g.present && have == s_rx.n && !memcmp(got, s_rx.text, have), "lc76g: text arrives whole and in order");
    CHECK(nm.lines == 5 && fixes > 0, "lc76g: the sentences parse");
    CHECK(s_rx.max_read <= LC76G_READ_MAX, "lc76g: no read holds the bus for long");

    // A busy bus costs nothing: same text, next turn, not counted as a failure.
    s_rx.at = 0; s_rx.deny = true;
    for (int i = 0; i < 200; i++) lc76g_poll(&g, now += 20, buf, sizeof buf);
    CHECK(g.present && g.fails == 0 && s_rx.at == 0, "lc76g: a busy bus is not a failure");
    s_rx.deny = false;
    CHECK(lc76g_poll(&g, now += 20, buf, sizeof buf) == LC76G_READ_MAX, "lc76g: reads on once the bus is free");

    // Idle: says nothing is waiting until it is sent a byte.
    s_rx.idle = true;
    int n = 0;
    for (int i = 0; i < 200 && n == 0; i++) n = lc76g_poll(&g, now += 20, buf, sizeof buf);
    CHECK(!s_rx.idle && n > 0, "lc76g: an idle receiver is woken");

    // A backlog is thrown away until what is left is recent.
    memset(s_rx.text, 'x', sizeof s_rx.text); s_rx.n = 3000; s_rx.at = 0;
    n = 0;
    for (int i = 0; i < 2000 && n <= 0; i++) { n = lc76g_poll(&g, now += 20, buf, sizeof buf); if (n < 0) CHECK(n == LC76G_SKIPPED, "lc76g: old text skipped"); }
    CHECK(s_rx.n - s_rx.at + (size_t)n <= LC76G_STALE, "lc76g: the first text kept is recent");

    // A damaged length is refused, not read.
    size_t at = s_rx.at; s_rx.forced = 0xFFFFFFFFu;
    for (int i = 0; i < 20; i++) CHECK(lc76g_poll(&g, now += 20, buf, sizeof buf) == 0, "lc76g: damaged length gives no text");
    CHECK(s_rx.at == at && g.fails > 0 && g.present, "lc76g: damaged length is a failure");
    s_rx.forced = 0;

    // Unplugged, then plugged back in.
    s_rx.fitted = false;
    for (int i = 0; i < 1000 && g.present; i++) lc76g_poll(&g, now += 20, buf, sizeof buf);
    CHECK(!g.present, "lc76g: an unplugged receiver is noticed");
    s_rx.fitted = true; n = 0;
    for (int i = 0; i < 1000 && n == 0; i++) n = lc76g_poll(&g, now += 20, buf, sizeof buf);
    CHECK(g.present && n > 0, "lc76g: and found again");
    CHECK(s_rx.bad == 0 && !s_rx.locked, "lc76g: the bus is only used under the lock, and always given back");
}

int main(void) {
    test_hop_plan();
    char buf[512];
    test_short_id();
    test_channel_plan();
    {   int no = 0;
        CHECK(up_log_name("sigil_0021.csv.node", &no) == UP_NAME_NODE && no == 21, "node marker recognised");
        CHECK(up_log_name("SIGIL_0021.CSV.NODE", &no) == UP_NAME_NODE, "node marker, 8.3 upper case");
        CHECK(up_log_name("sigil_0021.csv.nodex", &no) == UP_NAME_NONE, "not a node marker");
        CHECK(up_log_name("sigil_0021.csv.wigle", &no) == UP_NAME_SENT + UP_WIGLE, "sent marker still recognised");
    }
    test_led_pattern();

    // ---- protocol: well-formed, newline-terminated, prefix present ----
    int n = sigil_fmt_hello(buf, sizeof buf, "sigil-sense/1.0", "esp32c5", SIGIL_BAND_DUAL, true);
    CHECK(n > 0 && buf[n - 1] == '\n', "hello terminated");
    CHECK(strncmp(buf, "@SIGIL ", 6) == 0, "hello prefix");
    CONTAINS(buf, "\"chip\":\"esp32c5\"");
    CONTAINS(buf, "\"band\":\"dual\"");

    sigil_gps_t g = { .lat = 37.123456, .lon = -122.654321, .alt = 12.3, .fix = 3, .sats = 9, .valid = true };
    n = sigil_fmt_wifi(buf, sizeof buf, "AA:BB:CC:DD:EE:FF", "Home Net", 6, -57, "WPA2", &g);
    CHECK(n > 0, "wifi built");
    CONTAINS(buf, "\"mac\":\"AA:BB:CC:DD:EE:FF\"");
    CONTAINS(buf, "\"ssid\":\"Home Net\"");
    CONTAINS(buf, "\"ch\":6");
    CONTAINS(buf, "\"rssi\":-57");
    CONTAINS(buf, "\"lat\":37.123456");
    CONTAINS(buf, "\"lon\":-122.654321");

    // No-GPS detection omits position fields.
    n = sigil_fmt_wifi(buf, sizeof buf, "AA:BB:CC:DD:EE:00", "x", 1, -80, "OPEN", NULL);
    CHECK(strstr(buf, "\"lat\"") == NULL, "no lat without fix");

    // SSID with quotes / control chars / unicode-escape must stay valid JSON.
    n = sigil_fmt_wifi(buf, sizeof buf, "AA:BB:CC:DD:EE:01", "a\"b\\c\n\x01" "end", 11, -60, "WPA3", &g);
    CHECK(n > 0, "evil ssid built");
    CONTAINS(buf, "\\\"");
    CONTAINS(buf, "\\\\");
    CONTAINS(buf, "\\n");
    CONTAINS(buf, "\\u0001");

    // Overflow safety: tiny buffer must fail cleanly, not corrupt memory.
    char tiny[8];
    CHECK(sigil_fmt_wifi(tiny, sizeof tiny, "AA:BB:CC:DD:EE:FF", "toolong", 6, -57, "WPA2", &g) == -1, "overflow -> -1");
    {   // At every size, a line either fits or fails, and nothing past the buffer is touched.
        char room[512], want[512];
        for (int ble = 0; ble < 2; ble++) {
            int full = ble ? sigil_fmt_ble(want, sizeof want, "02:00:00:00:00:01", "a tag", -60, "random", &g)
                           : sigil_fmt_wifi(want, sizeof want, "02:00:00:00:00:01", "a net", 6, -57, "WPA2", &g);
            bool past = false, wrong = full <= 0;
            for (size_t cap = 0; cap <= (size_t)full + 1; cap++) {
                memset(room, 0x5A, sizeof room);
                int n = ble ? sigil_fmt_ble(room, cap, "02:00:00:00:00:01", "a tag", -60, "random", &g)
                            : sigil_fmt_wifi(room, cap, "02:00:00:00:00:01", "a net", 6, -57, "WPA2", &g);
                for (size_t i = cap; i < sizeof room; i++) past |= room[i] != 0x5A;
                wrong |= cap <= (size_t)full ? n != -1 : n != full || strcmp(room, want) != 0;
            }
            CHECK(!past, ble ? "ble line stays in its buffer" : "wifi line stays in its buffer");
            CHECK(!wrong, ble ? "ble line fits or fails" : "wifi line fits or fails");
        }
    }

    // ---- command parsing ----
    sigil_cmd_t c;
    CHECK(sigil_parse_cmd("{\"cmd\":\"scan\",\"wifi\":true,\"ble\":false}", &c) && c.kind == SIGIL_CMD_SCAN && c.wifi && !c.ble, "scan parse");
    CHECK(sigil_parse_cmd("stop", &c) && c.kind == SIGIL_CMD_STOP, "bare stop");
    CHECK(sigil_parse_cmd("{\"cmd\":\"band\",\"v\":\"5g\"}", &c) && c.kind == SIGIL_CMD_BAND && c.band == SIGIL_BAND_5G, "band 5g");
    CHECK(sigil_parse_cmd("{\"cmd\":\"gpsbaud\",\"v\":4800}", &c) && c.kind == SIGIL_CMD_GPSBAUD && c.gps_baud == 4800, "gpsbaud");
    CHECK(sigil_parse_cmd("{\"cmd\":\"hop\",\"ms\":500}", &c) && c.kind == SIGIL_CMD_HOP && c.hop_ms == 500, "hop");
    CHECK(!sigil_parse_cmd("{\"cmd\":\"deauth\"}", &c), "attack command rejected");
    CHECK(!sigil_parse_cmd("garbage", &c), "garbage rejected");

    // ---- NMEA (chunked, bad checksum ignored) ----
    nmea_t nm; nmea_init(&nm);
    const char *gga = "$GNGGA,123519.00,4807.03800,N,01131.00000,E,1,08,0.9,545.4,M,46.9,M,,*4B\r\n";
    const char *rmc = "$GNRMC,123519.00,A,4807.03800,N,01131.00000,E,022.4,084.4,230394,003.1,W,A*68\r\n";
    const char *bad = "$GPRMC,123521,A,3345.000,S,15112.000,W,0,,230394,,,A*00\r\n";
    // recompute valid checksums so the test is self-consistent
    char sgga[128], srmc[128];
    strcpy(sgga, gga); strcpy(srmc, rmc);
    for (int pass = 0; pass < 2; pass++) {
        char *s = pass ? srmc : sgga;
        char *star = strrchr(s, '*');
        unsigned sum = 0; for (char *p = s + 1; p < star; p++) sum ^= (unsigned char)*p;
        sprintf(star, "*%02X\r\n", sum);
    }
    for (const char *p = sgga; *p; p++) nmea_feed(&nm, p, 1, on_fix, NULL);   // byte-at-a-time
    for (const char *p = srmc; *p; p++) nmea_feed(&nm, p, 1, on_fix, NULL);
    nmea_feed(&nm, bad, strlen(bad), on_fix, NULL);                           // ignored (bad cksum)
    CHECK(fix_count == 1, "one valid fix from RMC");
    CHECK(last_fix.valid && last_fix.fix == 3, "3D fix with 8 sats");
    CHECK(last_fix.alt == 545.4, "altitude from GGA");
    CHECK(last_fix.lat > 48.117 && last_fix.lat < 48.118, "lat ~48.1173");
    CHECK(last_fix.lon > 11.516 && last_fix.lon < 11.517, "lon ~11.5167");
    double kmh = last_fix.speed_mps * 3.6;
    CHECK(kmh > 41 && kmh < 42, "speed ~41.5 km/h");
    CHECK(nm.lines == 2, "two checksummed sentences counted (bad checksum not)");

    // ---- NMEA: talking but no fix yet; satellites in view summed across systems ----
    nmea_t nv; nmea_init(&nv);
    const char *src[] = { "$GPGSV,3,1,11,10,63,137,17,07,61,098,15,05,59,290,20,08,54,157,30*00",
                          "$GLGSV,2,1,07,65,49,040,,66,36,320,,72,20,104,,81,17,054,*00",
                          "$GAGSV,1,1,03,02,40,120,,11,30,200,,12,10,310,*00",
                          "$GNRMC,000102.00,V,,,,,,,151126,,,N*00",
                          "$GPGSV,3,2,11,02,40,120,,04,30,200,,09,10,310,,13,05,030,*00" };   // same system again: not added twice
    for (int k = 0; k < 5; k++) {
        char line[128]; strcpy(line, src[k]);
        char *star = strrchr(line, '*');
        unsigned sum = 0; for (char *p = line + 1; p < star; p++) sum ^= (unsigned char)*p;
        sprintf(star, "*%02X\r\n", sum);
        nmea_feed(&nv, line, strlen(line), NULL, NULL);
    }
    CHECK(nv.lines == 5, "searching receiver: every sentence counted");
    CHECK(nmea_in_view(&nv) == 11 + 7 + 3, "satellites in view: GPS 11 + GLONASS 7 + Galileo 3");
    CHECK(!nv.fix.valid, "status V: no fix");
    nmea_t ny; nmea_init(&ny);
    char cold[] = "$GNRMC,000654.012,V,,,,,,,060180,,,N,V*00";
    { char *st = strrchr(cold, '*'); unsigned sum = 0; for (char *p = cold + 1; p < st; p++) sum ^= (unsigned char)*p; sprintf(st, "*%02X", sum); }
    nmea_line(&ny, cold);
    CHECK(ny.fix.year == 1980, "cold receiver's 060180 is 1980, not 2080");
    nmea_t ng; nmea_init(&ng);
    const char *noise = "\x8f$\x13GP\xff,,*\r\n$GNGG\r\n";                   // wrong-baud garbage
    nmea_feed(&ng, noise, strlen(noise), NULL, NULL);
    CHECK(ng.lines == 0, "garbage at the wrong baud is not mistaken for a GPS");

    // ---- security parsing from crafted RSN IEs ----
    // RSN IE id=48: ver(2) group(4) paircnt(2)=1 pair(4) akmcnt(2) akm(4)...
    uint8_t rsn_psk[] = {48,20, 1,0, 0,0x0f,0xac,4, 1,0, 0,0x0f,0xac,4, 1,0, 0,0x0f,0xac,2, 0,0};
    CHECK(strcmp(wifi_security(0x0011, rsn_psk, sizeof rsn_psk), "WPA2") == 0, "RSN PSK -> WPA2");
    uint8_t rsn_sae[] = {48,20, 1,0, 0,0x0f,0xac,4, 1,0, 0,0x0f,0xac,4, 1,0, 0,0x0f,0xac,8, 0,0};
    CHECK(strcmp(wifi_security(0x0011, rsn_sae, sizeof rsn_sae), "WPA3") == 0, "RSN SAE -> WPA3");
    uint8_t rsn_mixed[] = {48,24, 1,0, 0,0x0f,0xac,4, 1,0, 0,0x0f,0xac,4, 2,0, 0,0x0f,0xac,2, 0,0x0f,0xac,8, 0,0};
    CHECK(strcmp(wifi_security(0x0011, rsn_mixed, sizeof rsn_mixed), "WPA2/WPA3") == 0, "RSN PSK+SAE -> transition");
    uint8_t wpa_ie[] = {221,9, 0,0x50,0xf2,0x01, 1,0, 0,0x50,0xf2};
    CHECK(strcmp(wifi_security(0x0011, wpa_ie, sizeof wpa_ie), "WPA") == 0, "vendor WPA IE");
    uint8_t none[] = {0,0};
    CHECK(strcmp(wifi_security(0x0011, none, sizeof none), "WEP") == 0, "privacy bit, no RSN -> WEP");
    CHECK(strcmp(wifi_security(0x0001, none, sizeof none), "OPEN") == 0, "no privacy -> OPEN");

    // ---- GPS time + WiGLE CSV rows ----
    CHECK(last_fix.year == 1994, "RMC date parsed (two-digit year 94 -> 1994: 80-99 are the 1900s)");
    CHECK(last_fix.hour == 12 && last_fix.min == 35 && last_fix.sec == 19, "RMC time parsed");
    CHECK(last_fix.day == 23 && last_fix.mon == 3, "RMC day/month parsed");
    CHECK(last_fix.hdop > 0.89 && last_fix.hdop < 0.91, "HDOP from GGA");
    {
        char row[256], head[400];
        sigil_gps_t g = { .lat = 37.5, .lon = -122.25, .alt = 12.0, .fix = 3, .sats = 9, .valid = true,
                          .hdop = 1.0, .year = 2026, .mon = 11, .day = 14, .hour = 17, .min = 4, .sec = 9 };
        CHECK(wigle_header(head, sizeof head, "marauder-mini-v3", "sigil-sense/1.0") > 0 &&
              strncmp(head, "WigleWifi-1.6,", 14) == 0 && strstr(head, "\nMAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,"), "wigle header");
        CHECK(wigle_row(row, sizeof row, false, "AA:BB:CC:DD:EE:FF", "My, \"Net\"", "WPA2/WPA3", 157, -61, &g) > 0, "wigle wifi row builds");
        CHECK(strcmp(row, "AA:BB:CC:DD:EE:FF,My_ _Net_,[WPA2-PSK][WPA3-SAE][ESS],2026-11-14 17:04:09,157,5785,-61,37.500000,-122.250000,12.0,5.0,,,WIFI\n") == 0, "wigle wifi row exact");
        CHECK(wigle_row(row, sizeof row, true, "11:22:33:44:55:66", "Tag", NULL, 0, -80, &g) > 0 &&
              strcmp(row, "11:22:33:44:55:66,Tag,[BLE],2026-11-14 17:04:09,0,,-80,37.500000,-122.250000,12.0,5.0,,,BLE\n") == 0, "wigle ble row exact");
        CHECK(wigle_freq(1) == 2412 && wigle_freq(11) == 2462 && wigle_freq(14) == 2484 && wigle_freq(36) == 5180, "channel to MHz");
        g.valid = false;
        CHECK(wigle_row(row, sizeof row, false, "AA:BB:CC:DD:EE:FF", "x", "OPEN", 1, -50, &g) < 0, "no row without a fix");
        g.valid = true; g.year = 0;
        CHECK(wigle_row(row, sizeof row, false, "AA:BB:CC:DD:EE:FF", "x", "OPEN", 1, -50, &g) < 0, "no row without a date");
    }

    // ---- upload: request building and reading the services' answers ----
    {
        char b[400]; const char *k, *v;
        int hn = up_multipart_head(b, sizeof b, "sigil_0017.csv");
        CHECK(hn > 0 && !strncmp(b, "--" UP_BOUNDARY "\r\n", strlen(UP_BOUNDARY) + 4), "multipart opens with the boundary");
        CONTAINS(b, "name=\"file\"; filename=\"sigil_0017.csv\"");
        CHECK(!strcmp(b + hn - 4, "\r\n\r\n"), "multipart head ends with a blank line");
        CHECK(up_multipart_tail(b, sizeof b) > 0 && !strcmp(b, "\r\n--" UP_BOUNDARY "--\r\n"), "multipart tail");
        CHECK(up_multipart_head(b, 20, "x.csv") == -1, "multipart head too small");

        CHECK(up_basic_auth(b, sizeof b, "Aladdin", "open sesame") > 0 && !strcmp(b, "Basic QWxhZGRpbjpvcGVuIHNlc2FtZQ=="), "basic auth (RFC 7617 example)");
        CHECK(up_basic_auth(b, sizeof b, "a", "b") > 0 && !strcmp(b, "Basic YTpi"), "basic auth, no padding");
        CHECK(up_basic_auth(b, 10, "name", "token") == -1, "basic auth too small");

        CHECK(up_classify(UP_WIGLE, 200, "{\"success\":true}") == UP_R_OK, "wigle ok");
        CHECK(up_classify(UP_WIGLE, 200, "{\"success\": false,\"message\":\"x\"}") == UP_R_FAIL, "wigle 200 but refused");
        CHECK(up_classify(UP_WIGLE, 401, "") == UP_R_AUTH, "wigle bad key");
        CHECK(up_classify(UP_WDG, 202, "{\"ok\":true,\"job_id\":42}") == UP_R_OK, "wdg accepted");
        CHECK(up_classify(UP_WDG, 409, "{\"error\":\"duplicate_upload\"}") == UP_R_DUP, "wdg duplicate");
        CHECK(up_classify(UP_WDG, 409, "{}") == UP_R_FAIL, "wdg other conflict");
        CHECK(up_classify(UP_WDG, 413, "") == UP_R_TOOBIG, "wdg too big");
        CHECK(up_classify(UP_WDG, 429, "") == UP_R_WAIT, "wdg rate limited");
        CHECK(up_retry_after("{\"ok\":false,\"message\":\"Cooldown \xe2\x80\x94 wait 53s before uploading again.\"}") == 53, "wait from message");
        CHECK(up_retry_after("{\"retry_after\": 7}") == 7, "wait from retry_after");
        CHECK(up_retry_after("{}") == 10 && up_retry_after(NULL) == 10, "default wait");
        CHECK(up_retry_after("{\"retry_after\":9999}") == 120, "wait is capped");
        CHECK(up_classify(UP_WARDRIFT, 200, "{\"item_count\":12}") == UP_R_OK, "wardrift ok");
        CHECK(up_classify(UP_WARDRIFT, 200, "{\"duplicate\":true}") == UP_R_DUP, "wardrift duplicate");
        CHECK(up_classify(UP_WARDRIFT, 202, "") == UP_R_OK, "wardrift queued");
        CHECK(up_classify(UP_WARDRIFT, 409, "") == UP_R_FAIL, "wardrift 409 is not a duplicate");
        CHECK(up_classify(UP_WARDRIFT, 403, "") == UP_R_AUTH, "wardrift bad key");
        CHECK(up_classify(UP_WARDRIFT, 0, NULL) == UP_R_FAIL, "no reply");

        up_body_message("{\"code\":400,\"message\":\"Entity is empty.\"}", b, sizeof b);
        CHECK(!strcmp(b, "Entity is empty."), "message from body");
        up_body_message("{\"ok\":false,\"error\":\"payload-too-large\"}", b, sizeof b);
        CHECK(!strcmp(b, "payload-too-large"), "error from body");
        up_body_message("<html>502</html>", b, sizeof b);
        CHECK(b[0] == 0, "no message in a non-JSON body");

        CHECK(!up_csv_has_rows("WigleWifi-1.6,x\nMAC,SSID\n", 24), "header only: nothing to send");
        CHECK(!up_csv_has_rows("WigleWifi-1.6,x\n", 16), "one line");
        CHECK(up_csv_has_rows("WigleWifi-1.6,x\nMAC,SSID\nAA:BB", 29), "has a row");

        char l1[] = "  wifi_ssid = My Home Net \r\n", l2[] = "# comment\n", l3[] = "wdg_key=abc=def\n", l4[] = "novalue\n", l5[] = "wifi_pass=\n";
        CHECK(up_parse_kv(l1, &k, &v) && !strcmp(k, "wifi_ssid") && !strcmp(v, "My Home Net"), "settings line trimmed");
        CHECK(!up_parse_kv(l2, &k, &v), "comment skipped");
        CHECK(up_parse_kv(l3, &k, &v) && !strcmp(k, "wdg_key") && !strcmp(v, "abc=def"), "value may contain =");
        CHECK(!up_parse_kv(l4, &k, &v), "line without =");
        CHECK(up_parse_kv(l5, &k, &v) && !*v, "empty value clears");

        int no = 0;
        CHECK(up_log_name("sigil_0017.csv", &no) == UP_NAME_LOG && no == 17, "log file name");
        CHECK(up_log_name("SIGIL_0003.CSV", &no) == UP_NAME_LOG && no == 3, "log file name, upper case");
        CHECK(up_log_name("sigil_0017.csv.wigle", &no) == UP_NAME_SENT + UP_WIGLE && no == 17, "sent marker");
        CHECK(up_log_name("sigil_0017.csv.wdg", &no) == UP_NAME_SENT + UP_WDG, "sent marker, wdg");
        CHECK(up_log_name("sigil_0017.csv.wardrift.err", &no) == UP_NAME_ERR + UP_WARDRIFT && no == 17, "error marker");
        CHECK(up_log_name("upload.txt", &no) == UP_NAME_NONE, "settings file is not a log");
        CHECK(up_log_name("sigil_0017.csv.bak", &no) == UP_NAME_NONE, "unknown suffix");
        CHECK(up_log_name("sigil_.csv", &no) == UP_NAME_NONE && up_log_name("sigil_0.csv", &no) == UP_NAME_NONE, "no number");
        CHECK(up_log_name("sigil_0017.csv.wigle.errx", &no) == UP_NAME_NONE, "junk after marker");

        up_scan_t sc;
        const char *csv = "WigleWifi-1.6,x\nMAC,SSID,AuthMode,FirstSeen,Channel\n"
                          "AA:BB:CC:DD:EE:FF,Net,[ESS],2026-11-15 00:12:01,6,2437\r\n"
                          "11:22:33:44:55:66,,[BLE],2026-11-15 00:40:59,0,,-80\n";
        up_scan_init(&sc);
        for (size_t i = 0; i < strlen(csv); i += 7) up_scan_feed(&sc, csv + i, strlen(csv) - i < 7 ? strlen(csv) - i : 7);
        up_scan_end(&sc);
        CHECK(sc.rows == 2 && !sc.partial, "rows counted across pieces");
        CHECK(!strcmp(sc.first, "2026-11-15 00:12:01") && !strcmp(sc.last, "2026-11-15 00:40:59"), "first and last row times");
        up_scan_init(&sc);
        up_scan_feed(&sc, csv, strlen(csv) - 10);
        up_scan_end(&sc);
        CHECK(sc.rows == 1 && sc.partial, "a row cut short is not counted");
        up_scan_init(&sc);
        up_scan_feed(&sc, "WigleWifi-1.6,x\nMAC,SSID\n", 25);
        up_scan_end(&sc);
        CHECK(sc.rows == 0 && !sc.partial && !sc.first[0], "header only");
    }

    // ---- cluster protocol ----
    {
        uint8_t pkt[CL_MAX_PAYLOAD];

        // SEEK round-trips caps and fw version.
        int m = cl_enc_seek(pkt, sizeof pkt, CL_CAP_2G4 | CL_CAP_GPS, 0x0105);
        CHECK(m > 0, "seek built");
        CHECK(cl_frame_type(pkt, m) == CL_MSG_SEEK, "seek type");
        uint8_t caps = 0; uint16_t fw = 0;
        CHECK(cl_dec_seek(pkt, m, &caps, &fw) && caps == (CL_CAP_2G4 | CL_CAP_GPS) && fw == 0x0105, "seek decode");

        // BEACON round-trips.
        m = cl_enc_beacon(pkt, sizeof pkt, 0xDEADBEEF, 6, 3);
        uint32_t cid = 0; uint8_t hch = 0, nc = 0;
        CHECK(cl_dec_beacon(pkt, m, &cid, &hch, &nc) && cid == 0xDEADBEEF && hch == 6 && nc == 3, "beacon decode");

        // ASSIGN with a channel list round-trips.
        cluster_assign_t a = { .band = SIGIL_BAND_DUAL, .dwell_ms = 300, .home_ch = 1, .nch = 5,
                               .chans = {1, 6, 11, 44, 157} };
        m = cl_enc_assign(pkt, sizeof pkt, &a);
        CHECK(m > 0, "assign built");
        cluster_assign_t a2;
        memset(&a2, 0, sizeof a2);
        CHECK(cl_dec_assign(pkt, m, &a2), "assign decode");
        CHECK(a2.band == SIGIL_BAND_DUAL && a2.dwell_ms == 300 && a2.home_ch == 1 && a2.nch == 5, "assign fields");
        CHECK(a2.chans[0] == 1 && a2.chans[4] == 157, "assign channels");
        // Over-length channel count must be rejected by the encoder.
        a.nch = CL_MAX_CHANS + 1;
        CHECK(cl_enc_assign(pkt, sizeof pkt, &a) == -1, "assign too many channels");

        // HEARTBEAT both directions.
        m = cl_enc_heartbeat(pkt, sizeof pkt, false, 42, 17);
        bool fc = true; uint16_t wu = 0, bu = 0;
        CHECK(cl_dec_heartbeat(pkt, m, &fc, &wu, &bu) && !fc && wu == 42 && bu == 17, "node heartbeat");
        m = cl_enc_heartbeat(pkt, sizeof pkt, true, 0, 0);
        CHECK(cl_dec_heartbeat(pkt, m, &fc, NULL, NULL) && fc, "core heartbeat");

        // DATA batch: build mixed records, decode, compare.
        cl_batch_t bat;
        cl_batch_begin(&bat, pkt, sizeof pkt, 0x1234);
        cluster_rec_t w = { .mac = {0xAA,0xBB,0xCC,0xDD,0xEE,0xFF}, .rssi = -57, .ble = false,
                            .channel = 6, .enc = 4, .has_pos = true, .lat_e7 = 371234560,
                            .lon_e7 = -1226543210 };
        strcpy(w.ssid, "Home Net");
        cluster_rec_t bl = { .mac = {0x11,0x22,0x33,0x44,0x55,0x66}, .rssi = -80, .ble = true };
        strcpy(bl.ssid, "Tag");
        cluster_rec_t np = { .mac = {0x01,0x02,0x03,0x04,0x05,0x06}, .rssi = -70, .ble = false,
                             .channel = 1, .enc = 0, .has_pos = false };  // no position: core stamps it
        np.ssid[0] = 0;                                                   // hidden SSID
        CHECK(cl_batch_add(&bat, &w), "add wifi rec");
        CHECK(cl_batch_add(&bat, &bl), "add ble rec");
        CHECK(cl_batch_add(&bat, &np), "add no-pos rec");
        m = cl_batch_finish(&bat);
        CHECK(m > 0 && m <= CL_MAX_PAYLOAD, "batch finished within ESP-NOW limit");

        g_rec_n = 0;
        uint16_t seq = 0;
        CHECK(cl_dec_data(pkt, m, &seq, collect_rec, NULL) && seq == 0x1234, "data decode");
        CHECK(g_rec_n == 3, "three records back");
        CHECK(!g_recs[0].ble && g_recs[0].channel == 6 && g_recs[0].enc == 4 && g_recs[0].rssi == -57, "rec0 wifi fields");
        CHECK(g_recs[0].has_pos && g_recs[0].lat_e7 == 371234560 && g_recs[0].lon_e7 == -1226543210, "rec0 position");
        CHECK(!strcmp(g_recs[0].ssid, "Home Net"), "rec0 ssid");
        CHECK(g_recs[1].ble && !strcmp(g_recs[1].ssid, "Tag") && !g_recs[1].has_pos, "rec1 ble");
        CHECK(!g_recs[2].has_pos && g_recs[2].ssid[0] == 0, "rec2 no pos, hidden ssid");

        // Empty batch is not sendable.
        cl_batch_begin(&bat, pkt, sizeof pkt, 1);
        CHECK(cl_batch_finish(&bat) == -1, "empty batch rejected");

        // Batch stops accepting records at the ESP-NOW limit, and what it built still decodes.
        cl_batch_begin(&bat, pkt, sizeof pkt, 2);
        int added = 0;
        while (cl_batch_add(&bat, &w)) added++;
        CHECK(added > 0, "batch filled");
        m = cl_batch_finish(&bat);
        CHECK(m > 0 && m <= CL_MAX_PAYLOAD, "full batch within limit");
        g_rec_n = 0;
        CHECK(cl_dec_data(pkt, m, NULL, collect_rec, NULL) && g_rec_n == added, "full batch decodes");

        // Fuzz: truncating a valid frame at any point must never crash or over-read; a
        // short frame decodes false rather than reading past its end.
        for (int cut = 0; cut < m; cut++) {
            g_rec_n = 0;
            cl_dec_data(pkt, cut, NULL, collect_rec, NULL);   // must simply return, no crash
        }
        CHECK(1, "truncated data frames handled");

        // Encryption code table round-trips the names secparse.c produces.
        CHECK(cl_enc_code("WPA2") == 4 && !strcmp(cl_enc_name(4), "WPA2"), "enc wpa2");
        CHECK(cl_enc_code("WPA2/WPA3") == 6 && !strcmp(cl_enc_name(6), "WPA2/WPA3"), "enc mixed");
        CHECK(cl_enc_code("nonsense") == 0 && !strcmp(cl_enc_name(0), "UNKNOWN"), "enc unknown");
        CHECK(!strcmp(cl_enc_name(200), "UNKNOWN"), "enc out of range");

        // A frame with the wrong magic/version is rejected by every decoder.
        pkt[0] = 'X';
        CHECK(cl_frame_type(pkt, m) == -1, "bad magic rejected");
        CHECK(!cl_dec_data(pkt, m, NULL, collect_rec, NULL), "bad magic not decoded");
    }

    test_lora();
    test_detect();
    test_logdedup();
    test_updb();
    test_peers();
    test_breathe();
    test_lc76g();
    {   // GPS date/time -> Unix time, for the clock that dates the SD card's files
        sigil_gps_t g = { .year = 2026, .mon = 11, .day = 22, .hour = 19, .min = 35, .sec = 11 };
        CHECK(nmea_epoch(&g) == 1795376111LL, "epoch 2026-11-22 19:35:11");
        sigil_gps_t l = { .year = 2028, .mon = 2, .day = 29, .hour = 0, .min = 0, .sec = 0 };
        CHECK(nmea_epoch(&l) == 1835395200LL, "epoch leap day 2028");
        sigil_gps_t z = { .year = 0 };
        CHECK(nmea_epoch(&z) == -1, "no date no epoch");
    }
    printf(fails ? "\n%d CHECK(S) FAILED\n" : "\nALL FIRMWARE LOGIC TESTS PASSED\n", fails);
    return fails ? 1 : 0;
}
