// 0.96" SSD1306 128x64 monochrome OLED on I2C (Heltec WiFi LoRa 32 V4).
//
// The colour UI does not fit 64 rows, so this screen has its own few pages, drawn straight into a
// 1-bit buffer in the panel's page layout with the 8x8 font (16 columns x 8 rows):
//   LIVE  running / stopped, Wi-Fi and BLE counts, LoRa nodes, GPS + UTC time
//   LORA  what the radio is on, nodes per network, packets, last RSSI / SNR
//   GPS   fix, satellites, position, UTC, battery voltage
// LoRa-only boards (`loraonly`, the Heltec V4) have no LIVE page: they open on LORA.
// A Bluetooth pairing number covers every page while Rune pairs.
// Button (one, PRG): tap = next page, double tap = previous page, long hold = first page; hold =
// start / stop the wardrive (not on LoRa-only boards: the LoRa radio always listens).
// Everything else is done from Rune or over serial.
#ifdef SIGIL_OLED_SSD1306
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "board_i2c.h"
#include "display.h"
#include "font8x8.h"
#include "lora.h"
#include "lora_proto.h"
#include "ui_render.h"

#ifndef SIGIL_TFT_CS
#define SIGIL_TFT_CS 0x3C                    // boards.conf puts the I2C address in the cs field
#endif
#ifndef SIGIL_TFT_RST
#define SIGIL_TFT_RST -1
#endif
#ifndef SIGIL_OLED_FLIP
#define SIGIL_OLED_FLIP 1                    // 1: segment remap + COM scan down (Heltec boards' way up)
#endif
#define W 128
#define H 64

static const char *TAG = "oled";
static i2c_master_dev_handle_t s_dev;
static uint8_t s_buf[1 + W * H / 8];         // 0x40 (data) + 8 pages of 128 columns
static uint8_t *const s_fb = s_buf + 1;
static display_stats_fn s_fn;
static display_button_fn s_btn_fn;
void display_set_key_fn(display_key_fn fn) { (void)fn; }

#ifdef SIGIL_LORA_ONLY
enum { PAGE_LORA, PAGE_GPS, PAGE_COUNT, PAGE_LIVE = -1 };
#else
enum { PAGE_LIVE, PAGE_LORA, PAGE_GPS, PAGE_COUNT };
#endif
static volatile int s_page;                  // 0 = the first page

#ifdef SIGIL_BTN_ONE
static void btn_send(int ev) {
    switch (ev) {
    case BTN_NEXT:   s_page = (s_page + 1) % PAGE_COUNT; break;
    case BTN_BACK:   s_page = (s_page + PAGE_COUNT - 1) % PAGE_COUNT; break;
    case BTN_SCREEN: s_page = 0; break;
#ifndef SIGIL_LORA_ONLY
    // The main firmware stays on its Live screen (nothing else is forwarded), where its
    // select is start / stop.
    case BTN_SELECT: if (s_btn_fn) s_btn_fn(BTN_SELECT); break;
#endif
    default: break;
    }
}
#include "btn_one.h"
#else
static void buttons_init(void) {}
static bool buttons_poll(void) { return false; }
#endif

// ---- panel ----
static bool cmds(const uint8_t *c, size_t n) {
    uint8_t b[40] = { 0x00 };                // control byte: commands follow (the init list is 25)
    if (n > sizeof b - 1) return false;
    memcpy(b + 1, c, n);
    return i2c_master_transmit(s_dev, b, n + 1, 50) == ESP_OK;
}
static bool panel_init(void) {
    // The usual SSD1306 128x64 internal charge-pump sequence.
    static const uint8_t init[] = {
        0xAE,             // display off
        0xD5, 0x80,       // clock divide / oscillator
        0xA8, 0x3F,       // multiplex: 64 rows
        0xD3, 0x00,       // display offset
        0x40,             // start line 0
        0x8D, 0x14,       // charge pump on
        0x20, 0x00,       // horizontal addressing: one write fills the whole screen
        SIGIL_OLED_FLIP ? 0xA1 : 0xA0,
        SIGIL_OLED_FLIP ? 0xC8 : 0xC0,
        0xDA, 0x12,       // COM pins: alternative, no remap
        0x81, 0x8F,       // contrast (moderate: less burn-in)
        0xD9, 0xF1,       // pre-charge
        0xDB, 0x40,       // VCOMH
        0xA4, 0xA6,       // show RAM, not inverted
        0x2E,             // no scrolling
    };
    return cmds(init, sizeof init);
}
static void flush(void) {
    static const uint8_t win[] = { 0x21, 0, W - 1, 0x22, 0, H / 8 - 1 };   // whole screen
    cmds(win, sizeof win);
    s_buf[0] = 0x40;
    i2c_master_transmit(s_dev, s_buf, sizeof s_buf, 100);
}

// ---- drawing (1 bit, page layout: byte = 8 rows of one column) ----
static void px(int x, int y, bool on) {
    if ((unsigned)x >= W || (unsigned)y >= H) return;
    uint8_t *b = &s_fb[(y >> 3) * W + x], m = 1 << (y & 7);
    *b = on ? *b | m : *b & ~m;
}
static void fill(int x, int y, int w, int h, bool on) {
    for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) px(i, j, on);
}
// Text in the 8x8 font at scale s; `on` is the ink colour (false = black on a lit bar).
static int text(int x, int y, const char *t, int s, bool on) {
    for (; *t; t++, x += 8 * s) {
        unsigned c = (unsigned char)*t;
        if (c >= 'a' && c <= 'z') c -= 32;   // the UI is upper case throughout
        if (c < 32 || c > 126) c = '?';
        const uint8_t *g = FONT8X8[c - 32];
        for (int r = 0; r < 8; r++)
            for (int k = 0; k < 8; k++)
                if (g[r] & (0x80 >> k)) fill(x + k * s, y + r * s, s, s, on);
    }
    return x;
}
static void text_right(int y, const char *t, bool on) { text(W - 8 * (int)strlen(t), y, t, 1, on); }
static void text_centre(int y, const char *t, int s, bool on) { text((W - 8 * s * (int)strlen(t)) / 2, y, t, s, on); }

// Lit title bar: board ID and page name on the left, battery on the right.
static void header(const ui_stats_t *st, const char *page) {
    fill(0, 0, W, 9, true);
    char l[12];
    snprintf(l, sizeof l, "%s %s", st->cl_id, page);
    text(1, 1, l, 1, false);
    char r[12] = "";
    if (st->batt_present && st->batt_charging) snprintf(r, sizeof r, "CHG");
    else if (st->batt_present && st->batt_pct >= 0) snprintf(r, sizeof r, "%d%%", st->batt_pct);
    if (r[0]) text(W - 1 - 8 * (int)strlen(r), 1, r, 1, false);
}
static void hms(char *o, size_t n, const ui_stats_t *st) {
    if (st->gps_time) snprintf(o, n, "%02d:%02d:%02d", st->hour, st->min, st->sec);
    else { unsigned u = st->uptime_s; snprintf(o, n, "%02u:%02u:%02u", u / 3600 % 100, u / 60 % 60, u % 60); }
}

// LoRa nodes per network, counted once a second (the list holds up to 200).
static unsigned s_nodes_net[3];
static void count_nodes(void) {
    static TickType_t last;
    if (xTaskGetTickCount() - last < pdMS_TO_TICKS(1000) && last) return;
    last = xTaskGetTickCount();
    unsigned c[3] = { 0 };
    lora_node_t n;
    for (int i = 0; lora_node_at(i, &n); i++) if (n.net < 3) c[n.net]++;
    memcpy(s_nodes_net, c, sizeof c);
}

__attribute__((unused)) static void page_live(const ui_stats_t *st, bool lora) {
    header(st, "LIVE");
    text_centre(12, st->stopped ? "STOPPED" : "RUNNING", 2, true);
    char l[20];
    snprintf(l, sizeof l, "WIFI %u", st->wifi_uniq); text(0, 31, l, 1, true);
    snprintf(l, sizeof l, "BLE %u", st->ble_uniq); text_right(31, l, true);
    if (lora) {
        snprintf(l, sizeof l, "LORA %u NODES", s_nodes_net[0] + s_nodes_net[1] + s_nodes_net[2]);
        text(0, 42, l, 1, true);
    }
    if (st->stopped) { text_centre(55, "HOLD = START", 1, true); return; }
    char t[10]; hms(t, sizeof t, st);
    if (!st->gps_present && !st->gps_phone) snprintf(l, sizeof l, "UP %s", t);
    else if (st->gps_fix) snprintf(l, sizeof l, "GPS %-2d  %s", st->sats, t);
    else snprintf(l, sizeof l, "GPS --  %s", t);
    text(0, 55, l, 1, true);
}

static void page_gps(const ui_stats_t *st) {
    header(st, "GPS");
    char l[20];
    if (!st->gps_present && !st->gps_phone) { text_centre(20, "NO GPS", 2, true); text_centre(44, "FIT THE GPS KIT", 1, true); return; }
    if (st->gps_fix && st->gps_phone) snprintf(l, sizeof l, "FIX FROM PHONE");
    else if (st->gps_fix) snprintf(l, sizeof l, "FIX  SATS %d", st->sats);
    else if (st->gps_data) snprintf(l, sizeof l, "SEARCHING %d", st->gps_view);
    else snprintf(l, sizeof l, "NO DATA YET");
    text(0, 12, l, 1, true);
    if (st->gps_fix) {
        snprintf(l, sizeof l, "LAT %11.6f", st->lat); text(0, 23, l, 1, true);
        snprintf(l, sizeof l, "LON %11.6f", st->lon); text(0, 33, l, 1, true);
    }
    char t[10]; hms(t, sizeof t, st);
    snprintf(l, sizeof l, "%s %s", st->gps_time ? "UTC" : "UP ", t); text(0, 44, l, 1, true);
    if (st->batt_mv) { snprintf(l, sizeof l, "BATT %d MV", st->batt_mv); text(0, 55, l, 1, true); }
}

static void page_lora(const ui_stats_t *st) {
    header(st, "LORA");
    lora_status_t ls;
    lora_status(&ls);
    if (!ls.present) { text_centre(28, "NO RADIO", 2, true); return; }
    const lp_preset_t *p = lp_preset(ls.preset);
    char l[24];
    snprintf(l, sizeof l, "ON %s", p ? p->name : "-"); text(0, 12, l, 1, true);
    snprintf(l, sizeof l, "MESHTASTIC %u", s_nodes_net[LP_NET_MT]); text(0, 23, l, 1, true);
    snprintf(l, sizeof l, "MESHCORE   %u", s_nodes_net[LP_NET_MC]); text(0, 33, l, 1, true);
    snprintf(l, sizeof l, "PKTS %u BAD %u", ls.pkts, ls.crc_err); text(0, 44, l, 1, true);
    if (ls.pkts) snprintf(l, sizeof l, "RSSI %d SNR %.1f", ls.last_rssi, ls.last_snr);
    else snprintf(l, sizeof l, "NOTHING HEARD");
    text(0, 55, l, 1, true);
}

// Rune is pairing: the number to compare (or, for an older Rune Link, to type).
static void page_pair(const ui_stats_t *st) {
    fill(0, 0, W, 9, true);
    text(1, 1, "PAIRING", 1, false);
    char c[8];
    snprintf(c, sizeof c, "%06lu", (unsigned long)st->pair_code);
    text_centre(18, c, 2, true);
    text_centre(44, st->pair_confirm ? "CONFIRM ON RUNE" : "TYPE ON RUNE", 1, true);
}

static void display_task(void *arg) {
    (void)arg;
    if (!panel_init()) { ESP_LOGW(TAG, "no SSD1306 at 0x%02x", SIGIL_TFT_CS); vTaskDelete(NULL); return; }
    buttons_init();
    static ui_stats_t st;
    for (bool first = true;; first = false) {
        const bool lora = lora_present();           // the radio starts after the screen
        memset(&st, 0, sizeof st);
        s_fn(&st);
        if (lora) count_nodes();
        memset(s_fb, 0, W * H / 8);
        if (st.pair_code) page_pair(&st);
        else if (s_page == PAGE_GPS) page_gps(&st);
        else if (s_page == PAGE_LORA) page_lora(&st);
        else if (PAGE_LIVE >= 0) page_live(&st, lora);
        else page_lora(&st);
        flush();
        if (first) { static const uint8_t on = 0xAF; cmds(&on, 1); }   // display on once there is a picture
        // Redraw 5 times a second, or at once when the button does something.
        for (int i = 0; i < 8; i++) {
            vTaskDelay(pdMS_TO_TICKS(25));
            if (buttons_poll()) break;
        }
    }
}

bool display_start(display_stats_fn fn, display_button_fn btn, display_touch_fn touch) {
    (void)touch;
    s_fn = fn; s_btn_fn = btn;
#if SIGIL_TFT_RST >= 0
    // Out of reset first: a panel held in reset does not answer the probe.
    gpio_set_direction(SIGIL_TFT_RST, GPIO_MODE_OUTPUT);
    gpio_set_level(SIGIL_TFT_RST, 0); vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(SIGIL_TFT_RST, 1); vTaskDelay(pdMS_TO_TICKS(20));
#endif
    s_dev = board_i2c_device(SIGIL_TFT_CS, 400000);
    if (!s_dev) { ESP_LOGW(TAG, "I2C bus not available"); return false; }
    if (i2c_master_probe(board_i2c_bus(), SIGIL_TFT_CS, 50) != ESP_OK) {
        ESP_LOGW(TAG, "nothing answers at 0x%02x: no screen", SIGIL_TFT_CS);
        return false;
    }
    xTaskCreate(display_task, "display", 4096, NULL, 2, NULL);
    ESP_LOGI(TAG, "SSD1306 128x64 at 0x%02x", SIGIL_TFT_CS);
    return true;
}
#endif
