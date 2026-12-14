// sigil-sense status screen, drawn in the Sigil theme: flat saturated colour blocks on
// black, chunky bitmap type, small technical marks — hard-edged "graphic" styling for a
// 128x128 panel.
#include <stdio.h>
#include <string.h>
#include "ui_render.h"
#include "font8x8.h"

#define RGB(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))
#define C_BLACK RGB(0, 0, 0)
#define C_WHITE RGB(255, 255, 255)
#define C_VOLT  RGB(194, 255, 0)     // acid green: primary
#define C_PINK  RGB(255, 36, 110)    // hot pink: second radio
#define C_BLUE  RGB(40, 70, 255)     // electric blue: footer accent
#define C_GREY  RGB(130, 134, 140)   // grey: secondary text
#define C_DIM   RGB(44, 46, 50)      // dark grey: inactive bars and rules
#define C_MARK  RGB(52, 54, 60)      // faint grid marks on the black backdrop
#define C_WIPE  RGB(24, 228, 44)     // solid green of the block wipe
#define C_WIPE2 RGB(10, 150, 26)     // marks on the wipe

static uint16_t *g_fb;
static bool g_swap;
// Short landscape panels (160x80) lay some screens out in two columns; kv() and label()
// work inside the current column, which is the full width unless a screen narrows it.
#define UI_SHORT (UI_H < 100)
// Under 128 px tall (T-Deck 160x120) the stacked Status and Upload layouts run into the footer,
// so those two use the compact ones; the other screens fit as they are.
#define UI_COMPACT (UI_H < 128)
static int g_x0 = 0, g_x1 = UI_W, g_in = 8;   // column bounds; g_in = key inset
// What the select action is called on the bars: one-button boards hold to select.
#ifdef SIGIL_BTN_ONE
#define ACT "HOLD"
#else
#define ACT "PRESS"
#endif

static inline void px(int x, int y, uint16_t c) {
    if ((unsigned)x >= UI_W || (unsigned)y >= UI_H) return;
    g_fb[y * UI_W + x] = g_swap ? (uint16_t)((c >> 8) | (c << 8)) : c;
}
static void rect(int x, int y, int w, int h, uint16_t c) {
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) px(x + i, y + j, c);
}
// Every glyph is 8 pixels wide except the full stop, which is drawn tight against its
// neighbours so "2.4G" reads as one word instead of "2 . 4G".
static void glyph_span(unsigned ch, int *first, int *adv) {
    *first = 0; *adv = 8;
    if (ch != '.') return;
    const uint8_t *g = FONT8X8[ch - 32];
    uint8_t cols = 0;
    for (int r = 0; r < 8; r++) cols |= g[r];
    int lo = 0, hi = 7;
    while (lo < 7 && !(cols & (0x80 >> lo))) lo++;
    while (hi > lo && !(cols & (0x80 >> hi))) hi--;
    *first = lo; *adv = hi - lo + 2;                 // ink width plus one pixel of space
}
// Text at integer scale sx (width) and sy (height); returns the x after the last glyph.
static int text(int x, int y, const char *s, uint16_t c, int sx, int sy) {
    for (; *s; s++) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32 || ch > 126) ch = '?';
        const uint8_t *g = FONT8X8[ch - 32];
        int first, adv;
        glyph_span(ch, &first, &adv);
        for (int r = 0; r < 8; r++)
            for (int b = first; b < 8; b++)
                if (g[r] & (0x80 >> b)) rect(x + (b - first) * sx, y + r * sy, sx, sy, c);
        x += adv * sx;
    }
    return x;
}
static int text_w(const char *s, int sx) {
    int w = 0, first, adv;
    for (; *s; s++) { glyph_span((unsigned char)*s, &first, &adv); w += adv * sx; }
    return w;
}
static void cross(int x, int y, uint16_t c) {      // small registration mark
    rect(x - 2, y, 5, 1, c); rect(x, y - 2, 1, 5, c);
}
// Backdrop: black, with a faint grid of small marks on the live screen.
static void backdrop(bool markers) {
    rect(0, 0, UI_W, UI_H, C_BLACK);
    if (!markers) return;           // text-heavy screens stay clean
    for (int y = 26; y < UI_H - 16; y += 20)
        for (int x = (y / 20 & 1) ? 22 : 12; x < UI_W; x += 20) {
            rect(x - 1, y, 3, 1, C_MARK); rect(x, y - 1, 1, 3, C_MARK);
        }
}
// ---- layout: everything is placed relative to UI_W x UI_H ----
#define HEAD_H   15
#define EYE_X    (UI_W - 46)                         // header eye, left of the SD tag (no battery)
static int s_eye_x = EYE_X;                          // where the eye was last drawn (moves left of the battery)
static int ptext_w(const char *s);
static int ptext(int x, int y, const char *s, uint16_t c, int x_max);
#define FOOT_Y   (UI_H - 13)
#define PANEL_Y  (HEAD_H + 3)
#define PANEL_H  ((UI_H - HEAD_H - 13 - 6) / 2)      // two radio panels between header and footer
#define NUM_SY   (PANEL_H >= 60 ? 4 : 3)             // taller screens get taller digits
#define ROW_P    (UI_H >= 160 ? 12 : 9)              // status screen row pitch
#define MENU_P   ((UI_H - HEAD_H - 4) / UI_MENU_COUNT)

// One radio panel: accent strip, label, activity bars, big device count, frame count.
// Packet count in at most four characters, for the narrow two-column panels.
static void pkt_short(char *b, size_t cap, unsigned n) {
    if (n < 1000u) snprintf(b, cap, "%u", n);
    else if (n < 1000000u) snprintf(b, cap, "%uK", n / 1000u);
    else snprintf(b, cap, "%uM", n / 1000000u);
}

// x0/w/h place the panel; the full-width layout uses x0 0, w UI_W, h PANEL_H. A narrow panel
// (side by side on a short screen) moves the tag down to the bottom line beside the count.
static void panel_at(int x0, int y, int w, int ph, const char *label, uint16_t accent, unsigned uniq,
                     unsigned pkts, const uint8_t *hist, const char *tag) {
    bool narrow = w < 100;
    rect(x0, y, 4, ph - 1, accent);
    rect(x0 + 8, y + 1, text_w(label, 1) + 4, 10, accent);
    text(x0 + 10, y + 2, label, C_BLACK, 1, 1);
    if (!narrow && tag && *tag) text(x0 + 8 + text_w(label, 1) + 6, y + 2, tag, C_GREY, 1, 1);

    // activity: one bar per second, newest on the right
    int bx = x0 + w - UI_HIST * 2;
    for (int i = 0; i < UI_HIST; i++) {
        int h = 1 + (hist[i] * 9) / 255;
        rect(bx + i * 2, y + 1, 1, 10, C_DIM);
        rect(bx + i * 2, y + 11 - h, 1, h, accent);
    }

    char num[12];
    snprintf(num, sizeof num, "%u", uniq);
    int sx = 3;                                      // shrink the width before the height
    while (sx > 1 && text_w(num, sx) > w - 12) sx--;
    int sy = ph >= 60 ? 4 : 3;                       // taller panels get taller digits
    int ny = y + 13 + (ph - 13 - 9 - sy * 8) / 2;    // centred between label and sub-line
    text(x0 + 8, ny, num, C_WHITE, sx, sy);

    char sub[24];
    if (narrow) {                                    // tag on the left, short count on the right
        if (tag && *tag) text(x0 + 8, y + ph - 9, tag, C_GREY, 1, 1);
        pkt_short(sub, sizeof sub, pkts);
        text(x0 + w - 2 - text_w(sub, 1), y + ph - 9, sub, C_GREY, 1, 1);
        return;
    }
    if (pkts >= 10000000u) snprintf(sub, sizeof sub, "PKT %uM", pkts / 1000000u);
    else if (pkts >= 100000u) snprintf(sub, sizeof sub, "PKT %uK", pkts / 1000u);
    else snprintf(sub, sizeof sub, "PKT %u", pkts);
    text(x0 + 8, y + ph - 9, sub, C_GREY, 1, 1);
}
static void panel(int y, const char *label, uint16_t accent, unsigned uniq, unsigned pkts,
                  const uint8_t *hist, const char *tag) {
    panel_at(0, y, UI_W, PANEL_H, label, accent, uniq, pkts, hist, tag);
}

// Battery: an outlined cell whose fill shows the charge (pink at 15 % or less; while charging
// the fill climbs from the charge level to full), then the number. Drawn so that it ends at
// x_right; returns where it starts. mode 2 = "69%", 1 = "69" (tight headers), 0 = icon only.
#define BATT_ICON_W 14
static void batt_label(const ui_stats_t *s, int mode, char *b, size_t cap) {
    int pct = s->batt_pct < 0 ? 0 : s->batt_pct > 100 ? 100 : s->batt_pct;
    if (mode == 2) snprintf(b, cap, "%d%%", pct); else if (mode == 1) snprintf(b, cap, "%d", pct); else b[0] = 0;
}
static int batt_w(const ui_stats_t *s, int mode) {
    char b[8]; batt_label(s, mode, b, sizeof b);
    return BATT_ICON_W + (mode ? 2 + ptext_w(b) : 0);
}
static int batt_draw(const ui_stats_t *s, unsigned frame, int x_right, int mode) {
    int x0 = x_right - batt_w(s, mode);
    rect(x0, 4, 12, 7, C_BLACK);                       // cell outline
    rect(x0 + 1, 5, 10, 5, C_VOLT);
    rect(x0 + 12, 6, 2, 3, C_BLACK);                   // terminal nub
    int pct = s->batt_pct < 0 ? 0 : s->batt_pct > 100 ? 100 : s->batt_pct;
    int lvl = (pct * 8 + 50) / 100;                    // 0..8 px of fill
    if (pct > 0 && lvl == 0) lvl = 1;
    if (s->batt_charging && lvl < 8) lvl += (int)((frame / 2) % (unsigned)(9 - lvl));
    rect(x0 + 2, 6, lvl, 3, pct <= 15 && !s->batt_charging ? C_PINK : C_BLACK);
    if (mode) {
        char b[8]; batt_label(s, mode, b, sizeof b);
        ptext(x0 + BATT_ICON_W + 2, 4, b, C_BLACK, UI_W);
    }
    return x0;
}

static void header(const ui_stats_t *s, unsigned frame, const char *title) {
    rect(0, 0, UI_W, HEAD_H, C_VOLT);
    // Right side first (SD tag, battery, eye), so the title knows how much room it has.
    int sx = UI_W - 28;
    int right = sx - 3;                                // free space ends here
    bool eye = s->det_unseen > 0;
    // Main header: "SIGIL", then a node's ID. SIGIL is bold (a second strike 1 px right), so it
    // ends at 5 + its width; without the bars the ID starts a few pixels after that.
    bool node = !title && s->cl_id[0] && s->cl_role == UI_CL_NODE;
    int idw = node ? text_w(s->cl_id, 1) : 0;
    int sig_end = 5 + text_w("SIGIL", 1);
    int id_x = sig_end + 4;
    int title_end = title ? 6 + text_w(title, 1) : (node ? id_x + idw + 1 : sig_end + 1);
    if (s->batt_present) {
        // Widest battery label that still leaves a gap after the title (and room for the eye).
        int mode = s->batt_pct < 0 ? 0 : 2;            // charge not known yet: icon only
        while (mode > 0) {
            int bx = right - batt_w(s, mode);
            int left = eye ? bx - 3 - 17 : bx;          // the eye's box is 17 wide, 3 px before the battery
            if (left >= title_end + 3) break;
            mode--;
        }
        right = batt_draw(s, frame, right, mode) - 3;
    }
    s_eye_x = s->batt_present ? right - 15 : EYE_X;
    if (title) {
        text(4, 4, title, C_BLACK, 1, 1); text(5, 4, title, C_BLACK, 1, 1);
    } else {
        int limit = eye ? s_eye_x - 4 : right;          // the title stays left of this
        if (node && id_x + idw > limit) {
            // No room for both: a node shows its ID (so the core's list can be matched to it).
            text(4, 4, s->cl_id, C_BLACK, 1, 1); text(5, 4, s->cl_id, C_BLACK, 1, 1);
        } else {
            text(4, 4, "SIGIL", C_BLACK, 1, 1);
            text(5, 4, "SIGIL", C_BLACK, 1, 1);           // double strike = bold
            bool bars = (node ? 57 + idw : 58 + text_w("SENSE", 1)) <= limit;
            if (bars) { rect(48, 3, 2, 9, C_BLACK); rect(52, 3, 2, 9, C_BLACK); }
            if (node) {
                // Was 40 without the bars: that drew the ID over the end of the bold "SIGIL".
                int ix = bars ? 57 : id_x;
                text(ix, 4, s->cl_id, C_BLACK, 1, 1);
                if (UI_W >= 128 && ix + idw + 1 <= limit) text(ix + 1, 4, s->cl_id, C_BLACK, 1, 1);
            } else if (UI_W >= 128 && bars) text(58, 4, "SENSE", C_BLACK, 1, 1);
        }
    }
    // SD tag: solid while a log file is open, outlined when a card is ready, pink on error
    if (s->sd_state == 2)      { rect(sx, 2, 18, 11, C_BLACK); text(sx + 1, 4, "SD", C_VOLT, 1, 1); }
    else if (s->sd_state == 1) { rect(sx, 2, 18, 11, C_BLACK); rect(sx + 1, 3, 16, 9, C_VOLT); text(sx + 1, 4, "SD", C_BLACK, 1, 1); }
    else if (s->sd_state == 3) { rect(sx, 2, 18, 11, C_PINK); text(sx + 1, 4, "SD", C_BLACK, 1, 1); }
    // Eye: something worth a look was detected (Detect screen). Small and silent on purpose.
    if (eye) {
        static const char *const EYE[7] = { "....#####....", "..##.....##..", ".#...###...#.", "#...#####...#",
                                             ".#...###...#.", "..##.....##..", "....#####...." };
        int ex = s_eye_x, ey = 4;
        rect(ex - 2, 1, 17, 13, C_BLACK);
        for (int r = 0; r < 7; r++)
            for (int c = 0; c < 13; c++) {
                bool iris = (r >= 2 && r <= 4 && c >= 4 && c <= 8);
                if (EYE[r][c] == '#') px(ex + c, ey + r, iris ? (s->det_high ? C_PINK : C_VOLT) : C_WHITE);
            }
    }
    rect(UI_W - 8, 5, 5, 5, C_BLACK);                     // live indicator: blinks while scanning
    if (!(s->scanning && (frame & 2))) rect(UI_W - 7, 6, 3, 3, C_VOLT);
}

// Footer: one solid lime bar, like a menu button, carrying uptime and state tags.
static void footer(const ui_stats_t *s, unsigned frame) {
    int y = FOOT_Y + 1, h = 12;
    rect(3, y, UI_W - 6, h, C_VOLT);
    rect(2, y + 1, UI_W - 4, h - 2, C_VOLT);                  // clipped corners
    rect(7, y + 3, 6, 6, C_BLACK);                           // icon: blinks while scanning
    if (s->scanning && (frame & 2)) rect(9, y + 5, 2, 2, C_VOLT);
    char up[20];
    unsigned u = s->uptime_s;
    if (u >= 360000u) snprintf(up, sizeof up, "%uH", u / 3600u);
    else snprintf(up, sizeof up, "%02u:%02u:%02u", u / 3600u, (u / 60u) % 60u, u % 60u);
    int ux = text(17, y + 2, up, C_BLACK, 1, 1);
    if (UI_SHORT) {                                  // the narrow Wi-Fi panel has no room for the band
        const char *band = s->band == 1 ? "5G" : (s->band == 2 ? "DUAL" : "2.4G");
        if (ux + 6 + text_w(band, 1) < UI_W - 33) text(ux + 6, y + 2, band, C_BLACK, 1, 1);
    }
    if (!s->scanning) {
        rect(UI_W - 39, y + 1, 35, h - 2, C_PINK); text(UI_W - 37, y + 2, "STOP", C_BLACK, 1, 1);
    } else if (s->gps_present) {
        if (s->gps_fix) { rect(UI_W - 31, y + 1, 27, h - 2, C_BLACK); text(UI_W - 29, y + 2, "GPS", C_VOLT, 1, 1); }
        else if (!s->gps_data) { rect(UI_W - 31, y + 1, 27, h - 2, C_PINK); text(UI_W - 29, y + 2, "GPS", C_BLACK, 1, 1); }   // module silent
        else if (frame & 2) text(UI_W - 29, y + 2, "GPS", C_BLACK, 1, 1);    // blinking: searching
    }
}

static void divider(int y) {
    rect(0, y, UI_W, 1, C_DIM);
    cross(6, y, C_WHITE); cross(UI_W - 7, y, C_WHITE);
}

// Wardrive stopped: a pink band across the middle of the Live screen with how to start.
static void stopped_banner(const ui_stats_t *s) {
    if (!s->stopped) return;
    const char *t = "STOPPED", *h = s->auto_core ? "WAITS FOR CORE" : "PRESS TO START";
    int bh = 26, y = (HEAD_H + UI_H) / 2 - bh / 2;
    rect(0, y - 1, UI_W, bh + 2, C_BLACK);
    rect(0, y, UI_W, bh, C_PINK);
    int sx = text_w(t, 2) <= UI_W - 8 ? 2 : 1;
    text((UI_W - text_w(t, sx)) / 2, y + 3, t, C_BLACK, sx, 1);
    text((UI_W - text_w(t, sx)) / 2 + 1, y + 3, t, C_BLACK, sx, 1);
    text((UI_W - text_w(h, 1)) / 2, y + 15, h, C_BLACK, 1, 1);
}
static void screen_live(const ui_stats_t *s) {
    char tag[16];
    const char *band = s->band == 1 ? "5G" : (s->band == 2 ? "DUAL" : "2.4G");
    snprintf(tag, sizeof tag, "CH%d", s->channel);
    if (UI_SHORT) {                                  // the two radios side by side
        int y = HEAD_H + 3, ph = FOOT_Y - y - 1, w = UI_W / 2 - 2;
        panel_at(0, y, w, ph, "WIFI", s->wifi_on ? C_VOLT : C_GREY, s->wifi_uniq, s->wifi_pkts, s->wifi_hist, s->wifi_on ? tag : "OFF");
        rect(UI_W / 2, y, 1, ph - 1, C_DIM);
        cross(UI_W / 2, y + ph / 2, C_WHITE);
        panel_at(UI_W / 2 + 3, y, UI_W - UI_W / 2 - 3, ph, "BLE", s->ble_on ? C_PINK : C_GREY, s->ble_uniq, s->ble_pkts, s->ble_hist, s->ble_on ? "ADV" : "OFF");
        stopped_banner(s);
        return;
    }
    int y1 = PANEL_Y, y2 = PANEL_Y + PANEL_H + 4;
    panel(y1, "WIFI", s->wifi_on ? C_VOLT : C_GREY, s->wifi_uniq, s->wifi_pkts, s->wifi_hist, s->wifi_on ? tag : "OFF");
    text(UI_W - 2 - text_w(band, 1), y1 + PANEL_H - 9, band, C_VOLT, 1, 1);
    divider(y1 + PANEL_H + 1);
    panel(y2, "BLE", s->ble_on ? C_PINK : C_GREY, s->ble_uniq, s->ble_pkts, s->ble_hist, s->ble_on ? "ADV" : "OFF");
    stopped_banner(s);
}

static void label(int y, const char *t, uint16_t accent) {
    rect(g_x0, y, 4, 10, accent);
    rect(g_x0 + 8, y, text_w(t, 1) + 4, 10, accent);
    text(g_x0 + 10, y + 1, t, C_BLACK, 1, 1);
}
static void kv(int y, const char *k, const char *v, uint16_t vc) {
    int vx = g_x1 - 4 - text_w(v, 1);
    char k1[2] = { k[0], 0 };
    if (g_x0 + g_in + text_w(k, 1) + 2 > vx) k = k1;  // would touch the value: keep only the key's first letter
    text(g_x0 + g_in, y, k, C_GREY, 1, 1);
    text(vx, y, v, vc, 1, 1);
}

// Short screens: GPS on the left, SD card on the right, rows without their keys where the
// value says what it is (coordinates, time, card state).
static void screen_status_short(const ui_stats_t *s) {
    char b[24];
    int y = HEAD_H + 2, p = 9, r = y + 12;
    g_x0 = 0; g_x1 = UI_W / 2;
    label(y, "GPS", C_VOLT);
    if (!s->gps_present) kv(r, "GPS", "NONE", C_GREY);
    else {
        if (s->gps_fix && s->gps_phone) kv(r, "FIX", "PHONE", C_VOLT);
        else if (s->gps_fix) { snprintf(b, sizeof b, "%d", s->sats); kv(r, "FIX", b, C_VOLT); }
        else if (s->gps_data) { snprintf(b, sizeof b, "%d", s->gps_view); kv(r, "SEARCH", b, C_WHITE); }
        else text(8, r, "NO DATA", C_PINK, 1, 1);
        for (int i = 0; i < 2; i++) {                    // latitude, longitude: drop a decimal if it must
            double v = i ? s->lon : s->lat;
            if (!s->gps_fix) snprintf(b, sizeof b, "--");
            else for (int d = 5; d >= 3; d--) { snprintf(b, sizeof b, "%.*f", d, v); if (text_w(b, 1) <= g_x1 - 10) break; }
            text(8, r + (i + 1) * p, b, s->gps_fix ? C_WHITE : C_GREY, 1, 1);
        }
        if (s->gps_time) snprintf(b, sizeof b, "%02d:%02d:%02d", s->hour, s->min, s->sec); else snprintf(b, sizeof b, "--:--:--");
        text(8, r + 3 * p, b, s->gps_time ? C_WHITE : C_GREY, 1, 1);
    }
    rect(UI_W / 2 - 2, y, 1, FOOT_Y - y - 1, C_DIM);
    g_x0 = UI_W / 2; g_x1 = UI_W; g_in = 4;          // tighter inset so "FILE 0021" fits
    label(y, "SD CARD", C_PINK);
    static const char *const st[] = { "NO CARD", "READY", "LOGGING", "ERROR" };
    int v = s->sd_state < 0 || s->sd_state > 3 ? 0 : s->sd_state;
    const char *sv = (v == 1 || v == 2) && !s->sd_enabled ? "LOG OFF" : st[v];
    text(g_x0 + g_in, r, sv, v == 2 ? C_VOLT : (v == 3 ? C_PINK : C_WHITE), 1, 1);
    if (s->sd_file > 0) snprintf(b, sizeof b, "%04d", s->sd_file); else snprintf(b, sizeof b, "--");
    kv(r + p, "FILE", b, C_WHITE);
    snprintf(b, sizeof b, "%u", s->sd_rows);
    kv(r + 2 * p, "ROWS", b, C_WHITE);
    if (s->batt_mv > 0 && r + 3 * p + 8 < FOOT_Y) {     // battery voltage, white once it reads as a real cell
        snprintf(b, sizeof b, "%d.%02dV", s->batt_mv / 1000, s->batt_mv % 1000 / 10);
        kv(r + 3 * p, "BATT", b, s->batt_present ? C_WHITE : C_GREY);
    }
    g_x0 = 0; g_x1 = UI_W; g_in = 8;
}

static void screen_status(const ui_stats_t *s) {
    if (UI_COMPACT) { screen_status_short(s); return; }
    char b[24];
    int y = HEAD_H + 2;
    label(y, "GPS", C_VOLT);
    y += 13;
    if (!s->gps_present) kv(y, "MODULE", "NONE", C_GREY);
    else {
        if (s->gps_fix && s->gps_phone) kv(y, "FIX", "PHONE", C_VOLT);
        else if (s->gps_fix) { snprintf(b, sizeof b, "%d SAT", s->sats); kv(y, "FIX", b, C_VOLT); }
        else if (s->gps_data) { snprintf(b, sizeof b, "%d SEEN", s->gps_view); kv(y, "SEARCH", b, C_WHITE); }
        else kv(y, "GPS", "NO DATA", C_PINK);
        if (s->gps_fix) {
            snprintf(b, sizeof b, "%.5f", s->lat); kv(y + ROW_P, "LAT", b, C_WHITE);
            snprintf(b, sizeof b, "%.5f", s->lon); kv(y + 2 * ROW_P, "LON", b, C_WHITE);
        } else { kv(y + ROW_P, "LAT", "--", C_GREY); kv(y + 2 * ROW_P, "LON", "--", C_GREY); }
        if (s->gps_time) snprintf(b, sizeof b, "%02d:%02d:%02d", s->hour, s->min, s->sec); else snprintf(b, sizeof b, "--");
        kv(y + 3 * ROW_P, "UTC", b, C_WHITE);
    }
    y += 4 * ROW_P + 2;
    divider(y);
    y += 4;
    label(y, "SD CARD", C_PINK);
    y += 13;
    static const char *const st[] = { "NO CARD", "READY", "LOGGING", "ERROR" };
    int v = s->sd_state < 0 || s->sd_state > 3 ? 0 : s->sd_state;
    const char *sv = (v == 1 || v == 2) && !s->sd_enabled ? "LOG OFF" : st[v];
    kv(y, "STATE", sv, v == 2 ? C_VOLT : (v == 3 ? C_PINK : C_WHITE));
    if (s->sd_file > 0) snprintf(b, sizeof b, "%04d", s->sd_file); else snprintf(b, sizeof b, "--");
    kv(y + ROW_P, "FILE", b, C_WHITE);
    snprintf(b, sizeof b, "%u", s->sd_rows);
    kv(y + 2 * ROW_P, "ROWS", b, C_WHITE);
    if (s->batt_mv > 0 && y + 3 * ROW_P + 8 < FOOT_Y) {   // battery voltage, white once it reads as a real cell
        snprintf(b, sizeof b, "%d.%02dV", s->batt_mv / 1000, s->batt_mv % 1000 / 10);
        kv(y + 3 * ROW_P, "BATT", b, s->batt_present ? C_WHITE : C_GREY);
    }
}

static void screen_menu(const ui_stats_t *s) {
    const char *band = s->band == 1 ? "5G" : (s->band == 2 ? "DUAL" : "2.4G");
    const char *name[UI_MENU_COUNT] = { "WARDRIVE", "WIFI", "BLE", "BAND", "SD LOG", "NEW FILE" };
    const char *val[UI_MENU_COUNT]  = { s->stopped ? "START" : (s->auto_core ? "AUTO" : "STOP"), s->wifi_on ? "ON" : "OFF", s->ble_on ? "ON" : "OFF", band,
                                        s->sd_state == 0 ? "NO CARD" : (s->sd_enabled ? "ON" : "OFF"), ">" };
    int h = MENU_P - 2;
    // The highlight builds in from the right edge of the selected row, tab first.
    int a = s->menu_anim < 0 ? 0 : (s->menu_anim > 256 ? 256 : s->menu_anim);
    int bw = UI_W * a / 256;
    for (int i = 0; i < UI_MENU_COUNT; i++) {
        int y = ui_menu_row_y(i);
        bool sel = i == s->menu_sel;
        rect(0, y, UI_W, h, RGB(16, 17, 20)); rect(0, y, 4, h, C_DIM);
        if (sel) rect(UI_W - bw, y, bw, h, C_VOLT);
        bool full = sel && a >= 200;                     // text flips to black once mostly covered
        uint16_t fg = full ? C_BLACK : C_WHITE;
        int ty = y + (h - 7) / 2;
        text(8, ty, name[i], fg, 1, 1);
        if (full) text(9, ty, name[i], fg, 1, 1);
        text(UI_W - 4 - text_w(val[i], 1), ty, val[i], sel && bw > 40 ? C_BLACK : C_VOLT, 1, 1);
    }
}

// Upload: the network, then a list to pick from: one row per service, "ALL", and
// "RETRY" (only the files whose last upload failed; the row shows how many). Up/down
// move the highlight, centre sends to the highlighted choice. The bar at the bottom shows
// progress and says what to do next.
// Short screens show this many service rows at once and scroll to keep the highlight in view.
#define UP_SHORT_ROWS (UI_SHORT ? 4 : 5)
static int up_short_top(int sel) {
    int top = sel - (UP_SHORT_ROWS - 1);
    return top < 0 ? 0 : top;
}
static void screen_upload(const ui_stats_t *s, unsigned frame) {
    static const char *const name[UI_UP_ROWS] = { "WIGLE", "WDGWARS", "WARDRIFT", "ALL", "RETRY" };
    static const char *const brief[UI_UP_ROWS] = { "WIGLE", "WDG", "WDRFT", "ALL", "RETRY" };   // when a row is too tight
    char b[24];
    int y = HEAD_H + 2, first = 0, last = UI_UP_ROWS, pitch = ROW_P + 2;
    if (UI_COMPACT) {
        // One line for the network and the queue, then a window of the service rows.
        text(8, y, s->up_wifi ? s->up_ssid : "NO WIFI SET", s->up_wifi ? C_WHITE : C_PINK, 1, 1);
        snprintf(b, sizeof b, "%d WAIT", s->up_pending);
        text(UI_W - 4 - text_w(b, 1), y, b, s->up_pending ? C_WHITE : C_GREY, 1, 1);
        y += 11;
        pitch = 10;
        first = up_short_top(s->up_sel);
        last = first + UP_SHORT_ROWS;
        y += 1;
    } else {
        label(y, "NETWORK", C_VOLT);
        y += 13;
        kv(y, "WIFI", s->up_wifi ? s->up_ssid : "NOT SET", s->up_wifi ? C_WHITE : C_PINK);
        y += ROW_P + 2;
        divider(y);
        y += 4;
        label(y, "SEND", C_PINK);
        snprintf(b, sizeof b, "%d WAITING", s->up_pending);
        text(UI_W - 4 - text_w(b, 1), y + 1, b, s->up_pending ? C_WHITE : C_GREY, 1, 1);
        y += 13;
    }
    for (int i = first; i < last; i++, y += pitch) {
        const char *v = ">"; uint16_t vc = C_WHITE;
        if (i < 3) switch (s->up_svc[i]) {
        case UI_UP_READY:   v = "READY"; break;
        case UI_UP_SENDING: v = "SENDING"; vc = (frame & 2) ? C_VOLT : C_WHITE; break;
        case UI_UP_DONE:    snprintf(b, sizeof b, "%u SENT", s->up_sent[i]); v = b; vc = C_VOLT; break;
        case UI_UP_FAILED:  v = "FAILED"; vc = C_PINK; break;
        default:            v = "NO KEY"; vc = C_GREY; break;
        }
        else if (i == UI_UP_RETRY) {
            if (s->up_retry) { snprintf(b, sizeof b, "%d FAILED", s->up_retry); v = b; vc = C_PINK; }
            else { v = "NONE"; vc = C_GREY; }
        }
        bool sel = i == s->up_sel;
        if (sel) rect(0, y - 2, UI_W, pitch, C_VOLT);
        // Keep at least a character's gap between the name and the value: shorten the name
        // first, then the value (a count alone) if it still does not fit.
        const char *nm = name[i];
        if (8 + text_w(nm, 1) + 8 > UI_W - 4 - text_w(v, 1)) nm = brief[i];
        if (i == UI_UP_RETRY && s->up_retry && 8 + text_w(nm, 1) + 8 > UI_W - 4 - text_w(v, 1)) {
            snprintf(b, sizeof b, "%d", s->up_retry); v = b;
        }
        text(8, y, nm, sel ? C_BLACK : C_GREY, 1, 1);
        text(UI_W - 4 - text_w(v, 1), y, v, sel ? C_BLACK : vc, 1, 1);
    }

    int by = FOOT_Y + 1, h = 12;
    uint16_t bar = s->up_failed ? C_PINK : C_VOLT;
    rect(3, by, UI_W - 6, h, bar);
    rect(2, by + 1, UI_W - 4, h - 2, bar);
    int tx = (UI_W - text_w(s->up_msg, 1)) / 2;
    text(tx < 4 ? 4 : tx, by + 2, s->up_msg, C_BLACK, 1, 1);
}

// Message bar along the bottom edge, in place of the footer.
static void msg_bar(const char *msg, uint16_t bar) {
    int by = FOOT_Y + 1, h = 12;
    rect(3, by, UI_W - 6, h, bar);
    rect(2, by + 1, UI_W - 4, h - 2, bar);
    int tx = (UI_W - text_w(msg, 1)) / 2;
    text(tx < 4 ? 4 : tx, by + 2, msg, C_BLACK, 1, 1);
}

// Two buttons side by side along the bottom edge, the selected one filled. right_danger
// fills the right one pink (DELETE, YES) instead of green.
static void choice_bar(const char *left, const char *right, int sel, bool right_danger) {
    int by = FOOT_Y + 1, h = 12, mid = UI_W / 2;
    for (int i = 0; i < 2; i++) {
        int x0 = i ? mid + 1 : 2, x1 = i ? UI_W - 2 : mid - 1;
        const char *t = i ? right : left;
        bool on = i == sel;
        uint16_t fill = on ? (i && right_danger ? C_PINK : C_VOLT) : RGB(16, 17, 20);
        rect(x0 + 1, by, x1 - x0 - 2, h, fill);
        rect(x0, by + 1, x1 - x0, h - 2, fill);
        if (!on) rect(x0, by + 1, 2, h - 2, i && right_danger ? C_PINK : C_DIM);
        text(x0 + (x1 - x0 - text_w(t, 1)) / 2, by + 2, t, on ? C_BLACK : (i && right_danger ? C_PINK : C_GREY), 1, 1);
    }
}
static void log_detail_bar(const ui_stats_t *s) {
    if (s->log_confirm) choice_bar("NO", "YES", s->log_act, true);
    else choice_bar("BACK", "DELETE", s->log_act, true);
}

// A small raised asterisk (5x5) after a log number: the log was written while the board was a
// cluster node, so its rows are a duplicate of the core's log. Compact so it fits before the
// size column on the narrowest screens.
static void star(int x, int y, uint16_t c) {
    rect(x + 2, y, 1, 5, c); rect(x, y + 2, 5, 1, c);
    rect(x, y, 1, 1, c); rect(x + 4, y, 1, 1, c); rect(x, y + 4, 1, 1, c); rect(x + 4, y + 4, 1, 1, c);
}

// File size in at most four characters: 999B, 9.9K, 999K, 9.9M, 999M.
static void size_str(char *b, size_t cap, uint32_t n) {
    if (n < 1000) snprintf(b, cap, "%uB", (unsigned)n);
    else if (n < 10240) snprintf(b, cap, "%u.%uK", (unsigned)(n / 1024), (unsigned)(n % 1024 * 10 / 1024));
    else if (n < 1024000) snprintf(b, cap, "%uK", (unsigned)(n / 1024));
    else if (n < 10485760) snprintf(b, cap, "%u.%uM", (unsigned)(n / 1048576), (unsigned)(n % 1048576 * 10 / 1048576));
    else snprintf(b, cap, "%uM", (unsigned)(n / 1048576));
}

// ---- Logs: the files on the card and whether each service has them ----
#define LOG_Y0   (HEAD_H + 14)                 // first list row
#define LOG_P    11                            // row pitch
// Narrow screens (120 px) pack the columns a little tighter so a log number with its "*"
// (written as a node) still clears the size column.
#define LOG_NUM_X (UI_W < 128 ? 6 : 8)
#define LOG_BOX(k) (UI_W < 128 ? UI_W - 37 + (k) * 12 : UI_W - 41 + (k) * 13)   // x of the status mark for service k
// One mark per service: solid = sent, pink "!" = failed, hollow = waiting, dash = nothing to do.
static void log_mark(int x, int y, int st, bool sel) {
    uint16_t on = sel ? C_BLACK : C_VOLT;
    switch (st) {
    case UI_LOG_SENT:    rect(x, y, 10, 9, on); break;
    case UI_LOG_ERROR:   rect(x, y, 10, 9, C_PINK); text(x + 1, y + 1, "!", C_BLACK, 1, 1); break;
    case UI_LOG_WAITING: rect(x, y, 10, 9, sel ? C_BLACK : C_GREY); rect(x + 1, y + 1, 8, 7, sel ? C_VOLT : C_BLACK); break;
    default:             rect(x + 3, y + 4, 4, 1, sel ? C_BLACK : C_GREY); break;
    }
}

static void screen_logs(const ui_stats_t *s) {
    static const char *const col[3] = { "W", "D", "R" };     // WiGLE, WDGWars, Wardrift
    char b[24];
    int y = HEAD_H + 3, size_x = LOG_BOX(0) - 5;
    text(LOG_NUM_X, y, "FILE", C_GREY, 1, 1);
    text(size_x - text_w("SIZE", 1), y, "SIZE", C_GREY, 1, 1);
    for (int k = 0; k < 3; k++) text(LOG_BOX(k) + 1, y, col[k], C_GREY, 1, 1);
    if (s->log_total == 0) {
        const char *m = s->sd_state == 0 ? "NO SD CARD" : "NO LOG FILES";
        text((UI_W - text_w(m, 1)) / 2, LOG_Y0 + 2 * LOG_P, m, C_GREY, 1, 1);
    }
    for (int i = 0; i < s->log_n && i < UI_LOG_ROWS; i++) {
        y = LOG_Y0 + i * LOG_P;
        bool sel = s->log_top + i == s->log_sel;
        if (sel) rect(0, y - 1, UI_W, LOG_P, C_VOLT);
        snprintf(b, sizeof b, "%04d", s->log_row[i].no % 10000);
        int nx = text(LOG_NUM_X, y + 1, b, sel ? C_BLACK : C_WHITE, 1, 1);
        if (s->log_row[i].node) star(nx, y, sel ? C_BLACK : C_PINK);
        bool rec = s->sd_state == 2 && s->log_row[i].no == s->sd_file;    // the file being written now
        if (rec) snprintf(b, sizeof b, "REC"); else size_str(b, sizeof b, s->log_row[i].bytes);
        text(size_x - text_w(b, 1), y + 1, b, sel ? C_BLACK : (rec ? C_PINK : C_GREY), 1, 1);
        for (int k = 0; k < 3; k++) log_mark(LOG_BOX(k), y, s->log_row[i].st[k], sel);
    }
    if (s->log_total == 0) snprintf(b, sizeof b, "NOTHING SAVED");
    else if (s->log_err) snprintf(b, sizeof b, "%d FILES %d ERR", s->log_total, s->log_err);
    else if (s->log_wait) snprintf(b, sizeof b, "%d FILES %d WAIT", s->log_total, s->log_wait);
    else snprintf(b, sizeof b, "%d FILES SENT", s->log_total);
    if (s->log_note[0]) msg_bar(s->log_note, strncmp(s->log_note, "DELETED", 7) ? C_PINK : C_VOLT);
    else msg_bar(b, s->log_err ? C_PINK : C_VOLT);
}

// One file: when it starts, its size and rows, then each service's result with a note
// under it (when it was sent, or why it failed).
// Short screens: date and size on one line, rows on the next, then one line per service:
// its letter (as on the list), the result, and the note after it if it fits.
static void screen_log_detail_short(const ui_stats_t *s) {
    static const char *const letter[3] = { "W", "D", "R" };
    static const char *const st[] = { "WAIT", "SENT", "ERROR", "NOKEY", "EMPTY" };
    static const uint16_t sc[] = { C_WHITE, C_VOLT, C_PINK, C_GREY, C_GREY };
    char b[24];
    int y = HEAD_H + 2;
    text(8, y, s->log_d_date[0] ? s->log_d_date : (s->log_d_loading ? ".." : "--"), s->log_d_date[0] ? C_WHITE : C_GREY, 1, 1);
    size_str(b, sizeof b, s->log_d_bytes);
    text(UI_W - 4 - text_w(b, 1), y, b, C_WHITE, 1, 1);
    if (s->log_d_rows >= 0) snprintf(b, sizeof b, "%ld", s->log_d_rows);
    else snprintf(b, sizeof b, s->log_d_loading ? "COUNTING" : "--");
    kv(y + 9, "ROWS", b, s->log_d_rows >= 0 ? C_WHITE : C_GREY);
    y += 19;
    divider(y);
    y += 3;
    for (int i = 0; i < 3; i++, y += 9) {
        int v = s->log_d_st[i] > UI_LOG_EMPTY ? 0 : s->log_d_st[i];
        rect(4, y - 1, 10, 9, sc[v] == C_WHITE ? C_GREY : sc[v]);
        text(5, y, letter[i], C_BLACK, 1, 1);
        int x = text(18, y, st[v], sc[v], 1, 1) + 8;
        const char *note = s->log_d_note[i];
        char cut[16];
        snprintf(cut, sizeof cut, "%s", note);
        while (cut[0] && x + text_w(cut, 1) > UI_W - 2) cut[strlen(cut) - 1] = 0;   // trim to fit
        text(x, y, cut, v == UI_LOG_ERROR ? C_PINK : C_GREY, 1, 1);
    }
    log_detail_bar(s);
}

static void screen_log_detail(const ui_stats_t *s) {
    if (UI_SHORT) { screen_log_detail_short(s); return; }
    static const char *const name[3] = { "WIGLE", "WDGWARS", "WARDRIFT" };
    static const char *const st[] = { "WAIT", "SENT", "ERROR", UI_W >= 128 ? "NO KEY" : "NOKEY", "EMPTY" };
    static const uint16_t sc[] = { C_WHITE, C_VOLT, C_PINK, C_GREY, C_GREY };
    char b[24];
    int y = HEAD_H + 2;
    if (s->log_d_date[0]) text(8, y, s->log_d_date, C_WHITE, 1, 1);      // first row's date and time (UTC)
    else kv(y, "DATE", s->log_d_loading ? ".." : "--", C_GREY);
    size_str(b, sizeof b, s->log_d_bytes);
    kv(y + ROW_P, "SIZE", b, C_WHITE);
    if (s->log_d_rows >= 0) snprintf(b, sizeof b, "%ld", s->log_d_rows);
    else snprintf(b, sizeof b, s->log_d_loading ? "COUNTING" : "--");
    kv(y + 2 * ROW_P, "ROWS", b, s->log_d_rows >= 0 ? C_WHITE : C_GREY);
    y += 3 * ROW_P + 1;
    divider(y);
    y += 4;
    for (int i = 0; i < 3; i++, y += 2 * ROW_P + 2) {
        int v = s->log_d_st[i] > UI_LOG_EMPTY ? 0 : s->log_d_st[i];
        kv(y, name[i], st[v], sc[v]);
        text(16, y + ROW_P, s->log_d_note[i], v == UI_LOG_ERROR ? C_PINK : C_GREY, 1, 1);
    }
    log_detail_bar(s);
}

// Only nodes show an ID, so a node just says it is paired (not which core).
static const char *cl_core_str(const ui_stats_t *s, char *b, size_t cap) {
    (void)s; snprintf(b, cap, "PAIRED");
    return b;
}
// Core: one row per linked node (ID, seconds since last heard, records received), in the
// order they joined. If there are more nodes than rows, the last row says how many more.
static void node_list(const ui_stats_t *s, int y, int pitch, int rows) {
    char b[24];
    if (rows < 1) return;
    if (s->cl_list_n == 0) {
        const char *m = "NO NODES YET";
        text((UI_W - text_w(m, 1)) / 2, y, m, C_GREY, 1, 1);
        return;
    }
    for (int i = 0; i < s->cl_list_n && i < rows; i++, y += pitch) {
        if (i == rows - 1 && s->cl_list_n > rows) {
            snprintf(b, sizeof b, "+%d MORE", s->cl_list_n - i);
            text(8, y, b, C_GREY, 1, 1);
            break;
        }
        rect(4, y, 2, 7, C_PINK);                                // node marker
        text(8, y, s->cl_list[i].id, C_WHITE, 1, 1);
        unsigned a = s->cl_list[i].age;
        if (a < 100) snprintf(b, sizeof b, "%uS", a); else snprintf(b, sizeof b, "%uM", a / 60);
        text(8 + text_w("0000", 1) + 6, y, b, a > 10 ? C_PINK : C_GREY, 1, 1);   // pink: going quiet
        snprintf(b, sizeof b, "%u", s->cl_list[i].rx);
        text(UI_W - 4 - text_w(b, 1), y, b, s->cl_list[i].rx ? C_VOLT : C_GREY, 1, 1);
    }
}

// Cluster: a segmented OFF/CORE/NODE toggle (press to cycle), then the link detail for
// the current role. Core green, node pink, matching the two radios elsewhere.
static void screen_cluster(const ui_stats_t *s) {
    static const char *const role[3] = { "OFF", "CORE", "NODE" };
    const uint16_t accent[3] = { C_GREY, C_VOLT, C_PINK };
    char b[24];
    int y = HEAD_H + 2;
    if (!UI_SHORT) {
        label(y, "ROLE", C_BLUE);
        y += 13;
    }
    // segmented toggle across the full width
    int gap = 2, bw = (UI_W - 6 - 2 * gap) / 3, bh = UI_SHORT ? 11 : 16;
    for (int i = 0; i < 3; i++) {
        int bx = 3 + i * (bw + gap);
        bool on = i == s->cl_role;
        rect(bx, y, bw, bh, on ? accent[i] : RGB(16, 17, 20));
        if (!on) rect(bx, y, bw, bh, RGB(16, 17, 20)), rect(bx, y, 2, bh, C_DIM);
        int tw = text_w(role[i], 1);
        text(bx + (bw - tw) / 2, y + (bh - 7) / 2, role[i], on ? C_BLACK : C_GREY, 1, 1);
    }
    y += bh + 3;
    if (UI_SHORT) {
        // The toggle already names the role, so the detail rows follow straight on.
        y -= 1;
        int p = 9;
        if (s->cl_role == UI_CL_OFF) {
            const char *m = "CLUSTER OFF";
            text((UI_W - text_w(m, 1)) / 2, y + p, m, C_GREY, 1, 1);
        } else if (s->cl_role == UI_CL_CORE) {
            g_x1 = UI_W / 2;
            snprintf(b, sizeof b, "CH%d", s->cl_home); kv(y, "HOME", b, C_WHITE);
            g_x0 = UI_W / 2; g_x1 = UI_W; g_in = 4;
            snprintf(b, sizeof b, "%u", s->cl_rx); kv(y, "RECV", b, s->cl_rx ? C_VOLT : C_GREY);
            g_x0 = 0; g_in = 8;
            node_list(s, y + p, p, 3);
        } else {
            kv(y, "LINK", s->cl_linked ? cl_core_str(s, b, sizeof b) : "SEARCHING", s->cl_linked ? C_VOLT : C_PINK);
            g_x1 = UI_W / 2;
            kv(y + p, "ID", s->cl_id[0] ? s->cl_id : "--", C_WHITE);
            g_x0 = UI_W / 2; g_x1 = UI_W; g_in = 4;
            snprintf(b, sizeof b, "CH%d", s->cl_home); kv(y + p, "HOME", b, s->cl_linked ? C_WHITE : C_GREY);
            g_x0 = 0; g_in = 8;
            g_x1 = UI_W / 2;
            snprintf(b, sizeof b, "%u", s->cl_tx); kv(y + 2 * p, "SENT", b, s->cl_tx ? C_VOLT : C_GREY);
            g_x0 = UI_W / 2; g_x1 = UI_W; g_in = 4;
            snprintf(b, sizeof b, "%u", s->cl_drop); kv(y + 2 * p, "DROP", b, s->cl_drop ? C_PINK : C_GREY);
            g_x0 = 0; g_in = 8;
        }
        msg_bar(ACT " = CHANGE", C_BLUE);
        return;
    }
    divider(y);
    y += 4;
    if (s->cl_role == UI_CL_OFF) {
        label(y, "LINK", C_GREY);
        y += 14;
        const char *m = "CLUSTER OFF";
        text((UI_W - text_w(m, 1)) / 2, y + ROW_P, m, C_GREY, 1, 1);
    } else if (s->cl_role == UI_CL_CORE) {
        label(y, "CORE", C_VOLT);
        snprintf(b, sizeof b, "CH%d", s->cl_home);
        text(UI_W - 4 - text_w(b, 1), y + 1, b, C_WHITE, 1, 1);
        y += 13;
        // Node list down to the message bar, then the total received.
        int rows = (FOOT_Y - y - 2) / ROW_P - 1;
        node_list(s, y, ROW_P, rows);
        snprintf(b, sizeof b, "%u", s->cl_rx); kv(y + rows * ROW_P, "RECV", b, s->cl_rx ? C_VOLT : C_GREY);
    } else {
        snprintf(b, sizeof b, "NODE %s", s->cl_id);
        label(y, s->cl_id[0] ? b : "NODE", C_PINK);
        y += 13;
        kv(y, "LINK", s->cl_linked ? cl_core_str(s, b, sizeof b) : "SEARCHING", s->cl_linked ? C_VOLT : C_PINK);
        snprintf(b, sizeof b, "CH%d", s->cl_home); kv(y + ROW_P, "HOME", b, s->cl_linked ? C_WHITE : C_GREY);
        snprintf(b, sizeof b, "%u", s->cl_tx); kv(y + 2 * ROW_P, "SENT", b, s->cl_tx ? C_VOLT : C_GREY);
        snprintf(b, sizeof b, "%u", s->cl_drop); kv(y + 3 * ROW_P, "DROP", b, s->cl_drop ? C_PINK : C_GREY);
    }
    msg_bar(ACT " = CHANGE", C_BLUE);
}

// Which row a tap at y falls in, given the first row's top y0, the row pitch, and the row
// count. A GUARD band at the top and bottom of each row's pitch is treated as "no row": a
// tap that lands near a boundary (where it is unclear which row was meant) is ignored
// rather than snapping to a neighbour. This tightens the hit boxes so resistive-touch
// jitter near a row edge no longer triggers the wrong setting.
static int row_at(int y, int y0, int pitch, int count) {
    if (pitch <= 0 || y < y0) return -1;
    int idx = (y - y0) / pitch;
    if (idx < 0 || idx >= count) return -1;
    int off = (y - y0) - idx * pitch;       // position within the row's pitch
    int guard = pitch / 4;                   // ~25% dead zone at each edge, min 2px below
    if (guard < 2) guard = 2;
    if (off < guard || off >= pitch - guard) return -1;
    return idx;
}

int ui_log_row_at(int y) { return row_at(y, LOG_Y0 - 1, LOG_P, UI_LOG_ROWS); }

// First selectable row on the Upload screen (mirrors the layout in screen_upload: network
// label + value, divider, SEND label, then the rows). The selection bar is drawn from
// UP_ROW0_Y - 2, which is the top of the first hit box.
#define UP_ROW0_Y (HEAD_H + 2 + 13 + (ROW_P + 2) + 4 + 13)
int ui_upload_row_at(int y) {
    if (UI_COMPACT) { (void)y; return -1; }   // scrolling compact layout: rows move, so pick them with the buttons
    return row_at(y, UP_ROW0_Y - 2, ROW_P + 2, UI_UP_ROWS);
}

int ui_menu_row_y(int row) { return HEAD_H + 4 + row * MENU_P; }
int ui_menu_row_at(int y) { return row_at(y, HEAD_H + 4, MENU_P, UI_MENU_COUNT); }

// ---- LoRa screen ----
// Proportional text for the dense LoRa views: each glyph advances by its ink width plus one
// pixel, a space by 4, so about 23 characters fit across 160 pixels instead of 20.
static void pglyph(unsigned ch, int *first, int *adv) {
    if (ch == ' ') { *first = 0; *adv = 4; return; }
    if (ch < 32 || ch > 126) ch = '?';
    const uint8_t *g = FONT8X8[ch - 32];
    uint8_t cols = 0;
    for (int r = 0; r < 8; r++) cols |= g[r];
    int lo = 0, hi = 7;
    while (lo < 7 && !(cols & (0x80 >> lo))) lo++;
    while (hi > lo && !(cols & (0x80 >> hi))) hi--;
    *first = lo; *adv = hi - lo + 2;
}
static int pchar_w(unsigned ch) { int f, a; pglyph(ch, &f, &a); return a; }
static int ptext_w(const char *s) { int w = 0; for (; *s; s++) w += pchar_w((unsigned char)*s); return w; }
// Draws s from x, stopping before the glyph that would pass x_max; returns the x reached.
static int ptext(int x, int y, const char *s, uint16_t c, int x_max) {
    for (; *s; s++) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32 || ch > 126) ch = '?';
        int first, adv;
        pglyph(ch, &first, &adv);
        if (x + adv - 1 > x_max) break;
        const uint8_t *g = FONT8X8[ch - 32];
        for (int r = 0; r < 8; r++)
            for (int b = first; b < 8; b++)
                if (g[r] & (0x80 >> b)) px(x + b - first, y + r, c);
        x += adv;
    }
    return x;
}
// Splits s into lines no wider than w (breaking at spaces where it can). Fills starts/lens,
// returns the number of lines (at most max).
static int pwrap(const char *s, int w, int *starts, int *lens, int max) {
    int n = 0, i = 0, len = (int)strlen(s);
    while (i < len && n < max) {
        int x = 0, j = i, brk = -1;
        while (j < len && x + pchar_w((unsigned char)s[j]) <= w) { if (s[j] == ' ') brk = j; x += pchar_w((unsigned char)s[j]); j++; }
        if (j < len && brk > i) j = brk;                  // break at the last space that fits
        if (j == i) j = i + 1;
        starts[n] = i; lens[n] = j - i; n++;
        i = j;
        while (i < len && s[i] == ' ') i++;
    }
    return n;
}
static uint16_t lnet_c(int net) { return net == UI_LNET_MT ? C_VOLT : net == UI_LNET_MC ? C_PINK : net == UI_LNET_LW ? C_BLUE : C_GREY; }
static uint16_t lc(int c) { return c == UI_LC_VOLT ? C_VOLT : c == UI_LC_PINK ? C_PINK : c == UI_LC_GREY ? C_GREY : c == UI_LC_BLUE ? C_BLUE : C_WHITE; }

#define LORA_HUB_Y (HEAD_H + 13)
#define LORA_HUB_P ((UI_H - LORA_HUB_Y - 1) / UI_LORA_HUB_ROWS)
#define LORA_LIST_Y (HEAD_H + 3)
#define LORA_LIST_P 11
static void lora_bar(const char *left, const char *right) {           // hint line at the bottom
    int y = UI_H - 10;
    rect(0, y - 2, UI_W, 1, C_DIM);
    int rx = UI_W - 4 - ptext_w(right);
    ptext(4, y, left, C_GREY, rx - 4);                                  // the hint may use all the room left of the right text
    ptext(rx, y, right, C_GREY, UI_W);
}

static void lora_hub(const ui_lora_t *l, unsigned frame) {
    // Status line: what the radio is on, the last signal, and a pink tag while the survey is held.
    int x = ptext(4, HEAD_H + 2, l->tuned, lnet_c(l->tuned_net), UI_W - 40);
    (void)x;
    if (l->held) { rect(UI_W - 33, HEAD_H + 1, 30, 10, C_PINK); text(UI_W - 31, HEAD_H + 2, "HELD", C_BLACK, 1, 1); }
    else if (l->last_rssi) { char r[16]; snprintf(r, sizeof r, "%d", l->last_rssi); ptext(UI_W - 4 - ptext_w(r), HEAD_H + 2, r, C_GREY, UI_W); }
    char v[UI_LORA_HUB_ROWS][16];
    snprintf(v[0], sizeof v[0], "%u >", l->mt_msgs);
    snprintf(v[1], sizeof v[1], "%u >", l->mc_msgs);
    snprintf(v[2], sizeof v[2], "%u >", l->nodes);
    snprintf(v[3], sizeof v[3], "%u >", l->pkts);
    snprintf(v[4], sizeof v[4], ">");
    snprintf(v[5], sizeof v[5], "%s", l->radio);
    static const char *const name[UI_LORA_HUB_ROWS] = { "MESHTASTIC", "MESHCORE", "NODES", "PACKETS", "SPECTRUM", "RADIO" };
    static const uint8_t accent[UI_LORA_HUB_ROWS] = { UI_LC_VOLT, UI_LC_PINK, UI_LC_WHITE, UI_LC_WHITE, UI_LC_BLUE, UI_LC_GREY };
    int h = LORA_HUB_P - 2;
    for (int i = 0; i < UI_LORA_HUB_ROWS; i++) {
        int y = LORA_HUB_Y + i * LORA_HUB_P;
        bool sel = i == l->sel;
        rect(0, y, UI_W, h, sel ? C_VOLT : RGB(16, 17, 20));
        rect(0, y, 4, h, sel ? C_BLACK : lc(accent[i]));
        int ty = y + (h - 7) / 2;
        uint16_t fg = sel ? C_BLACK : C_WHITE;
        text(8, ty, name[i], fg, 1, 1);
        if (sel) text(9, ty, name[i], fg, 1, 1);
        uint16_t vc = sel ? C_BLACK : (i == UI_LORA_HUB_RADIO && l->held ? C_PINK : C_VOLT);
        ptext(UI_W - 4 - ptext_w(v[i]), ty, v[i], vc, UI_W);
    }
    (void)frame;
}

static void lora_list(const ui_lora_t *l, bool packets) {
    if (l->total == 0) {
        const char *m = packets ? "NOTHING HEARD YET" : "NO NODES YET";
        text((UI_W - text_w(m, 1)) / 2, UI_H / 2 - 8, m, C_GREY, 1, 1);
    }
    for (int i = 0; i < l->n; i++) {
        int y = LORA_LIST_Y + i * LORA_LIST_P;
        bool sel = l->top + i == l->sel;
        if (sel) rect(0, y - 1, UI_W, LORA_LIST_P, RGB(40, 44, 20));
        rect(0, y - 1, 3, LORA_LIST_P - 1, lnet_c(l->row[i].net));
        int rx = UI_W - 3 - ptext_w(l->row[i].right);
        ptext(rx, y + 1, l->row[i].right, lc(l->row[i].right_c), UI_W);
        ptext(6, y + 1, l->row[i].name, sel ? C_VOLT : C_WHITE, rx - 4);
    }
    char pos[32];
    snprintf(pos, sizeof pos, "%d/%d", l->total ? l->sel + 1 : 0, l->total);
    lora_bar("< BACK", pos);
}

static void lora_detail(const ui_lora_t *l) {
    int y = HEAD_H + 3;
    for (int i = l->kv_top; i < l->kv_n && i < l->kv_top + UI_KV_VIS; i++, y += 10) {
        int vx = l->kv[i].k[0] ? 6 + ptext_w(l->kv[i].k) + 6 : 6;
        if (l->kv[i].k[0]) ptext(4, y, l->kv[i].k, C_GREY, UI_W);
        if (l->kv[i].k[0] && vx < UI_LORA_KV_X) vx = UI_LORA_KV_X;                       // values line up after short keys
        ptext(vx, y, l->kv[i].v, lc(l->kv[i].c), UI_W - 2);
    }
    char more[32] = "";
    if (l->kv_n > UI_KV_VIS) snprintf(more, sizeof more, "%d/%d", l->kv_top + 1, l->kv_n - UI_KV_VIS + 1);
    lora_bar("< BACK", more);
}

static void lora_chat(const ui_lora_t *l, unsigned frame) {
    // Messages from the newest (bottom) up, wrapped; then the line being typed.
    uint16_t acc = l->chat_net == UI_LNET_MT ? C_VOLT : C_PINK;
    int bottom = UI_H - 14, top = HEAD_H + 2, line_h = 10;
    int skip = l->chat_scroll;                                        // lines hidden below
    int y = bottom - line_h;
    if (l->chat_n == 0) {
        const char *m = "NO MESSAGES YET";
        text((UI_W - text_w(m, 1)) / 2, (top + bottom) / 2 - 4, m, C_GREY, 1, 1);
    }
    for (int i = 0; i < l->chat_n && y >= top; i++) {
        char full[240];
        snprintf(full, sizeof full, "%s: %s", l->chat[i].who, l->chat[i].text);
        int st[24], ln[24];
        int n = pwrap(full, UI_W - 8, st, ln, 24);
        int who_len = (int)strlen(l->chat[i].who) + 1;               // "who:" in the accent colour
        for (int k = n - 1; k >= 0 && y >= top; k--) {
            if (skip > 0) { skip--; continue; }
            char seg[240];
            memcpy(seg, full + st[k], (size_t)ln[k]); seg[ln[k]] = 0;
            int x = 4;
            if (l->chat[i].mine) rect(1, y, 2, 8, l->chat[i].sent ? C_PINK : C_GREY);
            if (k == 0) {
                char who[40];
                int wl = who_len < ln[k] ? who_len : ln[k];
                memcpy(who, seg, (size_t)wl); who[wl] = 0;
                x = ptext(x, y, who, l->chat[i].mine ? C_PINK : acc, UI_W);
                ptext(x, y, seg + wl, l->chat[i].mine && !l->chat[i].sent ? C_GREY : C_WHITE, UI_W - 2);
            } else ptext(x, y, seg, l->chat[i].mine && !l->chat[i].sent ? C_GREY : C_WHITE, UI_W - 2);
            y -= line_h;
        }
    }
    // Compose line: the end of what is typed, with a blinking cursor.
    int cy = UI_H - 12;
    rect(0, cy - 2, UI_W, 12, RGB(16, 17, 20));
    rect(0, cy - 2, 3, 12, acc);
    const char *c = l->compose;
    int maxw = UI_W - 16;
    while (*c && ptext_w(c) > maxw) c++;                              // show the tail
    int x = ptext(6, cy, *c ? c : "", C_WHITE, UI_W - 6);
    if (!*l->compose) ptext(6, cy, "TYPE, ENTER SENDS", C_GREY, UI_W - 6);
    else if (frame & 2) rect(x + 1, cy, 2, 8, acc);
}

static void lora_spectrum(const ui_lora_t *l) {
    // Peak-held level across 902-928 MHz, -130 dBm at the bottom to -50 at the top; ticks under
    // it mark the mesh presets (green Meshtastic, pink MeshCore).
    int x0 = 4, w = UI_W - 8, base = UI_H - 24, hgt = base - (HEAD_H + 14);
    int peak_i = -1;
    for (int i = 0; i < UI_LORA_BINS; i++) if (l->spec[i] != -128 && (peak_i < 0 || l->spec[i] > l->spec[peak_i])) peak_i = i;
    for (int col = 0; col < w; col++) {
        int b = col * UI_LORA_BINS / w;
        int v = l->spec[b];
        rect(x0 + col, HEAD_H + 14, 1, hgt, (col % 20 == 0) ? C_DIM : C_BLACK);
        if (v == -128) continue;
        int hh = (v + 130) * hgt / 80;
        if (hh < 1) hh = 1;
        if (hh > hgt) hh = hgt;
        uint16_t c = v > -80 ? C_PINK : v > -100 ? C_VOLT : RGB(60, 110, 20);
        rect(x0 + col, base - hh, 1, hh, c);
    }
    rect(x0, base, w, 1, C_GREY);
    for (int m = 0; m < l->marks; m++) {
        int col = (int)((l->mark_mhz[m] - 902.0) / 26.0 * w);
        if (col >= 0 && col < w) rect(x0 + col, base + 2, 1, 4, lnet_c(l->mark_net[m]));
    }
    ptext(x0, base + 7, "902", C_GREY, UI_W);
    ptext(x0 + w / 2 - 8, base + 7, "915", C_GREY, UI_W);
    ptext(x0 + w - ptext_w("928"), base + 7, "928", C_GREY, UI_W);
    char t[32];
    if (peak_i >= 0) snprintf(t, sizeof t, "PEAK %.2f %d", 902.125 + peak_i * 0.25, l->spec[peak_i]);
    else snprintf(t, sizeof t, "SWEEPING...");
    ptext(4, HEAD_H + 2, t, C_WHITE, UI_W);
}

static void screen_lora(const ui_stats_t *s, unsigned frame) {
    const ui_lora_t *l = s->lora;
    if (!l || !l->present) {
        header(s, frame, "LORA");
        const char *m = "NO LORA RADIO";
        text((UI_W - text_w(m, 1)) / 2, UI_H / 2 - 4, m, C_GREY, 1, 1);
        return;
    }
    switch (l->view) {
    case UI_LORA_NODES: header(s, frame, "NODES"); lora_list(l, false); break;
    case UI_LORA_PKTS:  header(s, frame, "PACKETS"); lora_list(l, true); break;
    case UI_LORA_NODE: case UI_LORA_PKT: header(s, frame, l->title); lora_detail(l); break;
    case UI_LORA_CHAT_VIEW: {
        char t[24];
        snprintf(t, sizeof t, "%s %s", l->chat_net == UI_LNET_MT ? "MT" : "MC", l->chat_preset);
        header(s, frame, t);
        lora_chat(l, frame);
        break;
    }
    case UI_LORA_SPECTRUM: header(s, frame, "SPECTRUM"); lora_spectrum(l); break;
    default: header(s, frame, "LORA"); lora_hub(l, frame); break;
    }
}
int ui_ptext_w(const char *s) { return ptext_w(s); }
int ui_lora_hub_row_at(int y) { return row_at(y, LORA_HUB_Y, LORA_HUB_P, UI_LORA_HUB_ROWS); }
int ui_lora_list_row_at(int y) { return row_at(y, LORA_LIST_Y - 1, LORA_LIST_P, UI_LIST_VIS); }

// ---- Detect screen ----
static uint16_t det_c(int c) { return lc(c); }
static void det_list(const ui_det_t *d) {
    if (d->total == 0) {
        // One line each where they fit; on narrow screens (120 px) each splits in two.
        const char *m = "NOTHING DETECTED", *w = "WATCHING WIFI + BLE";
        if (text_w(m, 1) <= UI_W - 4) {
            text((UI_W - text_w(m, 1)) / 2, UI_H / 2 - 10, m, C_GREY, 1, 1);
            ptext((UI_W - ptext_w(w)) / 2, UI_H / 2 + 2, w, C_DIM, UI_W);
        } else {
            static const char *const L[4] = { "NOTHING", "DETECTED", "WATCHING", "WIFI + BLE" };
            int y = UI_H / 2 - 22;
            for (int i = 0; i < 2; i++, y += 10) text((UI_W - text_w(L[i], 1)) / 2, y, L[i], C_GREY, 1, 1);
            y += 4;
            for (int i = 2; i < 4; i++, y += 10) ptext((UI_W - ptext_w(L[i])) / 2, y, L[i], C_DIM, UI_W);
        }
    }
    for (int i = 0; i < d->n; i++) {
        int y = LORA_LIST_Y + i * LORA_LIST_P;
        bool sel = d->top + i == d->sel;
        if (sel) rect(0, y - 1, UI_W, LORA_LIST_P, RGB(40, 44, 20));
        rect(0, y - 1, 3, LORA_LIST_P - 1, det_c(d->row[i].tag_c));
        int rx = UI_W - 3 - ptext_w(d->row[i].right);
        ptext(rx, y + 1, d->row[i].right, d->row[i].alert ? C_WHITE : C_GREY, UI_W);
        int x = ptext(6, y + 1, d->row[i].tag, det_c(d->row[i].tag_c), rx - 4);
        ptext(x + 4, y + 1, d->row[i].name, sel ? C_VOLT : (d->row[i].alert ? C_WHITE : C_GREY), rx - 4);
    }
    char pos[32];
    snprintf(pos, sizeof pos, "%d/%d", d->total ? d->sel + 1 : 0, d->total);
    lora_bar("< SCREENS >", pos);
}
// Value text that may run past x_max: broken at the last space that fits onto a second line
// (narrow screens only). Returns the lines used; draws nothing past y_end.
static int ptext_wrap(int x, int y, const char *s, uint16_t c, int x_max, int y_end) {
    if (!UI_KV_WRAP || x + ptext_w(s) <= x_max) { ptext(x, y, s, c, x_max); return 1; }
    char a[32]; strlcpy(a, s, sizeof a);
    int cut = -1;
    for (int i = 0; a[i]; i++)
        if (a[i] == ' ') { a[i] = 0; if (x + ptext_w(a) <= x_max) cut = i; a[i] = ' '; }
    if (cut < 0 || y + 10 > y_end) { ptext(x, y, s, c, x_max); return 1; }
    a[cut] = 0;
    ptext(x, y, a, c, x_max);
    ptext(x, y + 10, a + cut + 1, c, x_max);
    return 2;
}
static int wrap_lines(int x, const char *s, int x_max) {      // lines ptext_wrap would use
    if (!UI_KV_WRAP || x + ptext_w(s) <= x_max) return 1;
    char a[32]; strlcpy(a, s, sizeof a);
    for (int i = 0; a[i]; i++)
        if (a[i] == ' ') { a[i] = 0; if (x + ptext_w(a) <= x_max) { a[i] = ' '; return 2; } a[i] = ' '; }
    return 1;
}
static void det_item(const ui_det_t *d) {
    int y = HEAD_H + 3;
    const int y_end = UI_H - 12 - 8;                     // last text row above the hint bar
    for (int i = d->kv_top; i < d->kv_n && (UI_KV_WRAP || i < d->kv_top + UI_KV_VIS); i++, y += 10) {
        int vx = d->kv[i].k[0] ? 6 + ptext_w(d->kv[i].k) + 6 : 6;
        if (d->kv[i].k[0] && vx < UI_LORA_KV_X) vx = UI_LORA_KV_X;
        bool wrap = UI_KV_WRAP && d->kv[i].k[0] && vx + ptext_w(d->kv[i].v) > UI_W - 2;
        int need = (wrap ? 1 + wrap_lines(6, d->kv[i].v, UI_W - 2) : 1) - 1;   // extra rows below this one
        if (y > y_end || (i > d->kv_top && y + 10 * need > y_end)) break;
        if (d->kv[i].k[0]) ptext(4, y, d->kv[i].k, C_GREY, UI_W);
        if (wrap) { y += 10; vx = 6; }                   // value on its own line, under the key
        y += 10 * (ptext_wrap(vx, y, d->kv[i].v, lc(d->kv[i].c), UI_W - 2, y_end) - 1);
    }
    lora_bar("< BACK", UI_W < 140 ? "OK = HUNT" : "PRESS = HUNT");
}
static void det_hunt(const ui_det_t *d, unsigned frame) {
    ptext(4, HEAD_H + 3, d->hunt_name, C_WHITE, UI_W - 4);
    char b[16];
    if (d->hunt_live) snprintf(b, sizeof b, "%d", d->hunt_rssi); else snprintf(b, sizeof b, "--");
    int sx = UI_H >= 120 ? 4 : 3;
    text((UI_W - text_w(b, sx)) / 2, HEAD_H + 16, b, d->hunt_live ? C_WHITE : C_GREY, sx, sx);
    // gauge from -100 to -30 dBm
    int gy = HEAD_H + 16 + 8 * sx + 6, gw = UI_W - 16;
    rect(8, gy, gw, 8, C_DIM);
    if (d->hunt_live) {
        int v = d->hunt_rssi < -100 ? -100 : d->hunt_rssi > -30 ? -30 : d->hunt_rssi;
        int w = (v + 100) * gw / 70;
        rect(8, gy, w, 8, v > -60 ? C_PINK : C_VOLT);
    }
    const char *tr = !d->hunt_live ? "NOT HEARD" : d->hunt_trend > 0 ? "CLOSER" : d->hunt_trend < 0 ? "FURTHER" : "STEADY";
    uint16_t tc = !d->hunt_live ? C_GREY : d->hunt_trend > 0 ? C_PINK : C_WHITE;
    if (d->hunt_live || (frame & 2)) text((UI_W - text_w(tr, 1)) / 2, gy + 12, tr, tc, 1, 1);
    snprintf(b, sizeof b, "BEST %d", d->hunt_best);
    if (d->hunt_best > -127 && gy + 24 < UI_H - 12) ptext((UI_W - ptext_w(b)) / 2, gy + 24, b, C_GREY, UI_W);
    lora_bar("< BACK", "");
}
static void screen_detect(const ui_stats_t *s, unsigned frame) {
    const ui_det_t *d = s->det;
    if (!d) { header(s, frame, "DETECT"); return; }
    if (d->view == UI_DET_ITEM) { header(s, frame, d->title); det_item(d); }
    else if (d->view == UI_DET_HUNT) { header(s, frame, "HUNT"); det_hunt(d, frame); }
    else { header(s, frame, "DETECT"); det_list(d); }
}
int ui_det_row_at(int y) { return row_at(y, LORA_LIST_Y - 1, LORA_LIST_P, UI_LIST_VIS); }
bool ui_eye_at(int x, int y) { return y < HEAD_H + 4 && x >= s_eye_x - 8 && x < s_eye_x + 20; }

static void draw_screen(const ui_stats_t *s, unsigned frame) {
    backdrop(s->screen == UI_SCREEN_LIVE);
    switch (s->screen) {
    case UI_SCREEN_STATUS: header(s, frame, "STATUS"); screen_status(s); footer(s, frame); break;
    case UI_SCREEN_MENU:   header(s, frame, "MENU");   screen_menu(s);   break;   // rows fill the screen
    case UI_SCREEN_UPLOAD: header(s, frame, "UPLOAD"); screen_upload(s, frame); break;
    case UI_SCREEN_CLUSTER: header(s, frame, "CLUSTER"); screen_cluster(s); break;
    case UI_SCREEN_LORA: screen_lora(s, frame); break;
    case UI_SCREEN_DETECT: screen_detect(s, frame); break;
    case UI_SCREEN_LOGS: {
        char t[32];
        if (s->log_detail && s->log_confirm) snprintf(t, sizeof t, UI_W >= 128 ? "DELETE %04d?" : "DEL %04d?", s->log_d_no % 10000);
        else if (s->log_detail) snprintf(t, sizeof t, s->log_d_node ? "LOG %04d*" : "LOG %04d", s->log_d_no % 10000);
        else if (s->log_total > 0 && s->log_total < 100) snprintf(t, sizeof t, "LOGS %d/%d", s->log_sel + 1, s->log_total);
        else snprintf(t, sizeof t, "LOGS");
        header(s, frame, t);
        if (s->log_detail) screen_log_detail(s); else screen_logs(s);
        break;
    }
    default:               header(s, frame, NULL);     screen_live(s);   footer(s, frame); break;
    }
}

// Small padlock in the header while the screen is locked, left of the SD tag.
static void padlock(int x, int y, uint16_t c) {
    rect(x + 2, y, 5, 1, c); rect(x + 1, y + 1, 1, 3, c); rect(x + 7, y + 1, 1, 3, c);   // shackle
    rect(x, y + 4, 9, 6, c); rect(x + 4, y + 6, 1, 2, C_VOLT);                          // body + keyhole
}
// Large padlocks for the lock panel, 11 x 15 pixel art ('#' = ink), drawn scaled up.
// Closed: the shackle runs into the body on both sides. Open: the right leg is lifted out.
static const char *const PADLOCK_SHUT[15] = {
    "...........", "...........",
    "..#######..", ".##.....##.", ".#.......#.", ".#.......#.", ".#.......#.",
    "###########", "###########", "#####.#####", "####...####", "#####.#####",
    "#####.#####", "###########", "###########" };
static const char *const PADLOCK_OPEN[15] = {
    "..#######..", ".##.....##.", ".#.......#.", ".#.......#.", ".#.........",
    ".#.........", ".#.........",
    "###########", "###########", "#####.#####", "####...####", "#####.#####",
    "#####.#####", "###########", "###########" };
static void art(const char *const *rows, int nrows, int x, int y, int sc, uint16_t c) {
    for (int r = 0; r < nrows; r++)
        for (int k = 0; rows[r][k]; k++)
            if (rows[r][k] == '#') rect(x + k * sc, y + r * sc, sc, sc, c);
}
// Panel over the screen just after locking, after a tap while locked, or on unlocking:
// a closed padlock with one dot per tap counted toward unlocking, or an open padlock.
static void lock_panel(const ui_stats_t *s) {
    bool unlocked = s->lock_msg == UI_LOCK_UNLOCKED;
    int sc = UI_H >= 120 ? 3 : 2;                              // padlock scale
    int iw = 11 * sc, ih = 15 * sc;
    int w = iw + 40, h = ih + (unlocked ? 16 : 26);
    int x = (UI_W - w) / 2, y = (UI_H - h) / 2;
    uint16_t edge = unlocked ? C_VOLT : C_PINK;
    rect(x, y, w, h, edge); rect(x + 2, y + 2, w - 4, h - 4, C_BLACK);
    art(unlocked ? PADLOCK_OPEN : PADLOCK_SHUT, 15, x + (w - iw) / 2, y + 8, sc, edge);
    if (unlocked) return;
    for (int i = 0; i < UI_UNLOCK_TAPS; i++) {                 // one dot per tap counted
        int dx = x + w / 2 - UI_UNLOCK_TAPS * 5 + i * 10 + 2;
        rect(dx, y + h - 12, 6, 4, i < s->unlock_n ? C_PINK : C_DIM);
    }
}

// Bluetooth pairing: the 6-digit code the phone asks for, as large as fits.
// Pairing: the code to type on Rune, or (confirm) the number Rune also shows, confirmed on Rune.
static void pair_panel(uint32_t code, bool confirm) {
    char d[8];
    snprintf(d, sizeof d, "%06u", (unsigned)(code % 1000000));
    const char *head = "PAIR", *foot = "CONFIRM ON RUNE";
    int sx = text_w(d, 3) <= UI_W - 24 ? 3 : 2, sy = UI_H >= 120 ? 3 : 2;
    int w = text_w(d, sx) + 20, h = 8 * sy + 26 + (confirm ? 12 : 0);
    int hw = text_w(confirm ? foot : head, 1) + 12;
    if (w < hw) w = hw;
    if (w > UI_W - 4) w = UI_W - 4;
    int x = (UI_W - w) / 2, y = (UI_H - h) / 2;
    rect(x, y, w, h, C_BLUE); rect(x + 2, y + 2, w - 4, h - 4, C_BLACK);
    text(x + (w - text_w(head, 1)) / 2, y + 5, head, C_BLUE, 1, 1);
    text(x + (w - text_w(d, sx)) / 2, y + 17, d, C_WHITE, sx, sy);
    if (confirm) text(x + (w - text_w(foot, 1)) / 2, y + 17 + 8 * sy + 4, foot, C_BLUE, 1, 1);
}

void ui_render(uint16_t *fb, const ui_stats_t *s, unsigned frame, bool swap_bytes) {
    g_fb = fb; g_swap = swap_bytes;
    draw_screen(s, frame);
    if (s->locked) padlock(UI_W - 40, 2, C_BLACK);
    if (s->lock_msg != UI_LOCK_NONE) lock_panel(s);
    if (s->pair_code) pair_panel(s->pair_code, s->pair_confirm);
}

// The content area below the header is a 2 x 3 grid of cells, numbered
//   0 1
//   2 3
//   4 5
// Each wipe step lists the cells that are solid green (bit n = cell n).
static const uint8_t WIPE_MASK[UI_WIPE_STEPS] = {
    0x02,        // cover: top right
    0x0B,        //        top row and middle right
    0x2F,        //        all but bottom left
    0x3F,        // hold:  everything
    0x3C,        // reveal: top row first
    0x30,        //         then the middle
    0x20,        //         bottom right goes last
};

uint8_t ui_wipe_mask(int step) {
    return step >= 0 && step < UI_WIPE_STEPS ? WIPE_MASK[step] : 0;
}
void ui_wipe_cell(int c, int *x, int *y, int *w, int *h) {
    if (c < 0) { *x = 0; *y = 0; *w = UI_W; *h = HEAD_H; return; }      // the header strip
    int top = HEAD_H, cw = UI_W / 2, chh = (UI_H - top + 2) / 3;
    *x = (c & 1) * cw; *y = top + (c / 2) * chh;
    *w = (c & 1) ? UI_W - cw : cw; *h = (c / 2 == 2) ? UI_H - *y : chh;
}

void ui_render_wipe(uint16_t *fb, const ui_stats_t *s, unsigned frame, bool swap_bytes,
                    int from_screen, int to_screen, int step) {
    g_fb = fb; g_swap = swap_bytes;
    if (step < 0) step = 0;
    if (step >= UI_WIPE_STEPS) step = UI_WIPE_STEPS - 1;
    ui_stats_t t = *s;
    t.menu_anim = 256;
    t.screen = step < UI_WIPE_SWAP ? from_screen : to_screen;   // the screen swaps under full cover
    draw_screen(&t, frame);
    for (int c = 0; c < 6; c++) {
        if (!(WIPE_MASK[step] >> c & 1)) continue;
        int x, y, w, h;
        ui_wipe_cell(c, &x, &y, &w, &h);
        rect(x, y, w, h, C_WIPE);
        int mx = x + w / 2, my = y + h / 2;              // registration mark in each block
        rect(mx - 3, my, 7, 1, C_WIPE2); rect(mx, my - 3, 1, 7, C_WIPE2);
    }
}
