#include "display.h"

#ifndef SIGIL_SPI_SCLK
#define SIGIL_SPI_SCLK -1
#endif
#ifndef SIGIL_TFT_CS
#define SIGIL_TFT_CS -1
#endif
#ifndef SIGIL_SD_CS
#define SIGIL_SD_CS -1
#endif

#ifdef SIGIL_PWR_PIN
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
void board_power_on(void) {
    // T-Deck: one pin powers the keyboard, radio, GPS and touch. The keyboard's own chip
    // needs a moment to boot before it answers on I2C.
    gpio_set_direction(SIGIL_PWR_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(SIGIL_PWR_PIN, 1);
    vTaskDelay(pdMS_TO_TICKS(100));
}
#else
void board_power_on(void) {}
#endif

#if SIGIL_SPI_SCLK < 0
bool board_spi_init(void) { return false; }
#else
#include "driver/gpio.h"
#include "driver/spi_master.h"
bool board_spi_init(void) {
    // Hold every chip select high before the bus starts, so no device sees stray clocks.
#if SIGIL_SD_CS >= 0
    gpio_set_direction(SIGIL_SD_CS, GPIO_MODE_OUTPUT); gpio_set_level(SIGIL_SD_CS, 1);
#endif
#if SIGIL_TFT_CS >= 0
    gpio_set_direction(SIGIL_TFT_CS, GPIO_MODE_OUTPUT); gpio_set_level(SIGIL_TFT_CS, 1);
#endif
#if defined(SIGIL_TOUCH_CS) && SIGIL_TOUCH_CS >= 0
    gpio_set_direction(SIGIL_TOUCH_CS, GPIO_MODE_OUTPUT); gpio_set_level(SIGIL_TOUCH_CS, 1);
#endif
#ifdef SIGIL_LORA_CS
    // The LoRa radio shares the bus; keep it deselected so it never answers for the card or panel.
    gpio_set_direction(SIGIL_LORA_CS, GPIO_MODE_OUTPUT); gpio_set_level(SIGIL_LORA_CS, 1);
#endif
#ifndef SIGIL_SPI_D2
#define SIGIL_SPI_D2 -1                  // QSPI panels (CO5300): data lines 2 and 3
#define SIGIL_SPI_D3 -1
#endif
    spi_bus_config_t bus = { .mosi_io_num = SIGIL_SPI_MOSI, .miso_io_num = SIGIL_SPI_MISO,
                             .sclk_io_num = SIGIL_SPI_SCLK, .quadwp_io_num = SIGIL_SPI_D2, .quadhd_io_num = SIGIL_SPI_D3,
                             .max_transfer_sz = SIGIL_SPI_D2 >= 0 ? 32768 : 8192 };
    return spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO) == ESP_OK;
}
#endif

#if SIGIL_SPI_SCLK < 0 || SIGIL_TFT_CS < 0
bool display_start(display_stats_fn fn, display_button_fn b, display_touch_fn t) { (void)fn; (void)b; (void)t; return false; }
void display_set_key_fn(display_key_fn fn) { (void)fn; }
#else

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "board_io.h"

#ifndef SIGIL_TFT_DRIVER
#define SIGIL_TFT_DRIVER 7735        // 7735 = ST7735, 9341 = ILI9341 240x320, 7796 = ST7796 320x480, 7789 = ST7789 240x320
#endif
#ifndef SIGIL_TFT_SCALE
#define SIGIL_TFT_SCALE 1            // each UI pixel is drawn as SCALE x SCALE panel pixels
#endif
#if SIGIL_TFT_DRIVER == 5300 || SIGIL_TFT_DRIVER == 3031
#define TFT_QSPI 1                      // panels on a 4-line SPI bus with 32-bit command words
#endif
#if SIGIL_TFT_DRIVER == 5300
// CO5300 466x466 round AMOLED on QSPI (Waveshare ESP32-S3-Touch-AMOLED-1.75C). The UI square sits
// in the middle of the circle: SIGIL_TFT_XOFF/YOFF are where it starts in panel RAM, which
// includes the panel's own 6-column gap. Windows must start on even and end on odd coordinates,
// which a 2x scale from an even origin always gives.
#define TFT_XOFF SIGIL_TFT_XOFF
#define TFT_YOFF SIGIL_TFT_YOFF
#define TFT_HZ   (40 * 1000 * 1000)
#define CO5300_GAP 6                    // first visible RAM column
#define CO5300_RES 466
#ifndef SIGIL_TFT_MADCTL
#define SIGIL_TFT_MADCTL 0x00
#endif
#elif SIGIL_TFT_DRIVER == 3031
// NV3031B 240x320 on QSPI (Seeed Wio Tracker L2), used landscape (MADCTL from boards.conf).
#define TFT_XOFF 0
#define TFT_YOFF 0
#define TFT_HZ   (40 * 1000 * 1000)
#ifndef SIGIL_TFT_MADCTL
#define SIGIL_TFT_MADCTL 0xA0
#endif
#elif SIGIL_TFT_DRIVER == 9341 || SIGIL_TFT_DRIVER == 7796 || SIGIL_TFT_DRIVER == 7789
#define TFT_XOFF 0
#define TFT_YOFF 0
#define TFT_HZ   (40 * 1000 * 1000)
#ifndef SIGIL_TFT_MADCTL
#define SIGIL_TFT_MADCTL 0x48        // portrait, MX | BGR
#endif
#else
// The ST7735's RAM is larger than the visible area; these are the window's offsets.
// Defaults suit the 128x128 panel; the 80x160 panel sets its own from boards.conf.
#ifdef SIGIL_TFT_XOFF
#define TFT_XOFF SIGIL_TFT_XOFF
#define TFT_YOFF SIGIL_TFT_YOFF
#else
#define TFT_XOFF 2
#define TFT_YOFF 3
#endif
#define TFT_HZ   (20 * 1000 * 1000)
#ifndef SIGIL_TFT_MADCTL
#define SIGIL_TFT_MADCTL 0xC8        // MX | MY | BGR: same orientation the stock firmware uses
#endif
#endif
#ifndef SIGIL_TFT_INVERT
#define SIGIL_TFT_INVERT 0           // 1 for panels wired for inverted colour (INVON)
#endif
#ifndef SIGIL_TFT_BL_ON
#define SIGIL_TFT_BL_ON 0            // level that turns the backlight on
#endif
#ifndef SIGIL_TOUCH_CS
#define SIGIL_TOUCH_CS -1
#endif

static const char *TAG = "display";
#ifndef TFT_QSPI
static spi_device_handle_t s_spi;
#endif
static uint16_t *s_fb;
static display_stats_fn s_fn;
static display_button_fn s_btn_fn;
static display_touch_fn s_touch_fn;
static display_key_fn s_key_fn;
void display_set_key_fn(display_key_fn fn) { s_key_fn = fn; }

#ifdef SIGIL_BTN_ONE
// One button. A tap, a double tap, a hold and a long hold become BTN_NEXT, BTN_BACK,
// BTN_SELECT and BTN_SCREEN; the main firmware turns those into moves on the current screen.
// A tap is only reported once the double-tap window has passed without a second tap.
// The hold fires on release, the long hold while still held, so the screen changes
// without waiting for release.
#define DOUBLE_TAP_MS 300
#define HOLD_MS       600
#define LONG_HOLD_MS  1500
static void buttons_init(void) {
    gpio_set_direction(SIGIL_BTN_ONE, GPIO_MODE_INPUT);
    gpio_set_pull_mode(SIGIL_BTN_ONE, GPIO_PULLUP_ONLY);
}
static void btn_send(int ev) { if (s_btn_fn) s_btn_fn(ev); }
static bool buttons_poll(void) {
    static uint8_t debounce;
    static TickType_t t0, tap_at;
    static bool down, fired, tap_pending;
    bool now = gpio_get_level(SIGIL_BTN_ONE) == 0;
    TickType_t t = xTaskGetTickCount();
    if (now) {
        if (!down) {                                     // two polls in a row = a real press
            if (++debounce < 2) return false;
            down = true; fired = false; t0 = t;
            return false;
        }
        if (!fired && (t - t0) * portTICK_PERIOD_MS >= LONG_HOLD_MS) {
            fired = true; tap_pending = false;
            btn_send(BTN_SCREEN);
            return true;
        }
        return false;
    }
    debounce = 0;
    if (down) {
        down = false;
        if (fired) return false;                         // the long hold already acted
        if ((t - t0) * portTICK_PERIOD_MS >= HOLD_MS) { tap_pending = false; btn_send(BTN_SELECT); return true; }
        if (tap_pending) { tap_pending = false; btn_send(BTN_BACK); return true; }   // second tap
        tap_pending = true; tap_at = t;                  // wait to see if a second tap follows
        return false;
    }
    if (tap_pending && (t - tap_at) * portTICK_PERIOD_MS >= DOUBLE_TAP_MS) {
        tap_pending = false;
        btn_send(BTN_NEXT);
        return true;
    }
    return false;
}
#elif defined(SIGIL_TRACKBALL)
// Trackball (LilyGo T-Deck): each direction pin is a hall sensor that toggles as the ball
// rolls, and the centre pin is the ball's push switch. A quick roll toggles faster than the
// 25 ms poll, so the edges are counted in an interrupt. Left/right change screens, so they
// need a longer roll than up/down (rows) and are then ignored for a moment; a partial roll
// that goes quiet is forgotten, so slow drift never adds up to a move. At most one move per
// direction per poll, so a long roll does not queue up a backlog.
#define TB_STEP_V      3                 // edges for one row up/down
#define TB_STEP_H      6                 // edges for one screen left/right
#define TB_H_PAUSE_MS  400               // after a screen change, left/right rest this long
#define TB_FORGET_MS   300               // a partial roll quiet this long starts over
static const int8_t BTN_PIN[BTN_COUNT] = { SIGIL_BTN_L, SIGIL_BTN_C, SIGIL_BTN_U, SIGIL_BTN_R, SIGIL_BTN_D };
static volatile uint16_t s_tb_edges[BTN_COUNT];
static void tb_isr(void *arg) { s_tb_edges[(int)(intptr_t)arg]++; }
static void buttons_init(void) {
    gpio_install_isr_service(0);                         // harmless if already installed
    for (int i = 0; i < BTN_COUNT; i++) {
        gpio_config_t c = { .pin_bit_mask = 1ULL << BTN_PIN[i], .mode = GPIO_MODE_INPUT,
                            .pull_up_en = GPIO_PULLUP_ENABLE,
                            .intr_type = i == BTN_CENTER ? GPIO_INTR_DISABLE : GPIO_INTR_ANYEDGE };
        gpio_config(&c);
        if (i != BTN_CENTER) gpio_isr_handler_add(BTN_PIN[i], tb_isr, (void *)(intptr_t)i);
    }
}
static bool buttons_poll(void) {
    static uint16_t seen[BTN_COUNT], last[BTN_COUNT];    // edges used up / edge count at last change
    static TickType_t moved[BTN_COUNT], h_rest;           // when each count last changed; left/right pause end
    static uint8_t held;
    TickType_t t = xTaskGetTickCount();
    bool any = false;
    for (int i = 0; i < BTN_COUNT; i++) {
        if (i == BTN_CENTER) continue;
        uint16_t e = s_tb_edges[i];
        if (e != last[i]) { last[i] = e; moved[i] = t; }
        else if ((t - moved[i]) * portTICK_PERIOD_MS >= TB_FORGET_MS) seen[i] = e;   // went quiet: start over
        bool h = i == BTN_LEFT || i == BTN_RIGHT;
        if (h && (int32_t)(t - h_rest) < 0) { seen[i] = e; continue; }   // resting after a screen change
        if ((uint16_t)(e - seen[i]) >= (h ? TB_STEP_H : TB_STEP_V)) {
            seen[i] = e;
            if (h) {
                h_rest = t + pdMS_TO_TICKS(TB_H_PAUSE_MS);
                seen[BTN_LEFT] = s_tb_edges[BTN_LEFT]; seen[BTN_RIGHT] = s_tb_edges[BTN_RIGHT];
            }
            if (s_btn_fn) s_btn_fn(i);
            any = true;
        }
    }
    bool down = gpio_get_level(BTN_PIN[BTN_CENTER]) == 0;      // the click, debounced like a button
    if (down && held < 3 && ++held == 2) { if (s_btn_fn) s_btn_fn(BTN_CENTER); any = true; }
    if (!down) held = 0;
    return any;
}
#else
#ifdef SIGIL_BTN_L
static const int8_t BTN_PIN[BTN_COUNT] = { SIGIL_BTN_L, SIGIL_BTN_C, SIGIL_BTN_U, SIGIL_BTN_R, SIGIL_BTN_D };
#else
static const int8_t BTN_PIN[BTN_COUNT] = { -1, -1, -1, -1, -1 };
#endif

#ifdef SIGIL_BTN_HIGH
#define BTN_PRESSED 1                // buttons pull the pin high (board has pull-downs)
#define BTN_PULL GPIO_PULLDOWN_ONLY
#else
#define BTN_PRESSED 0                // buttons pull the pin low
#define BTN_PULL GPIO_PULLUP_ONLY
#endif
#define BTN3_DOUBLE_MS 300           // three-button boards: a second select tap within this = back
#define BTN3_HOLD_MS 700             // three-button boards: holding select this long = next screen

static void buttons_init(void) {
    for (int i = 0; i < BTN_COUNT; i++) {
        if (BTN_PIN[i] < 0) continue;
        gpio_set_direction(BTN_PIN[i], GPIO_MODE_INPUT);
        gpio_set_pull_mode(BTN_PIN[i], BTN_PULL);
    }
}
// Returns true if any button was newly pressed.
static bool buttons_poll(void) {
    static uint8_t held[BTN_COUNT];
    bool any = false;
    for (int i = 0; i < BTN_COUNT; i++) {
        if (BTN_PIN[i] < 0) continue;
        bool down = gpio_get_level(BTN_PIN[i]) == BTN_PRESSED;
#ifdef SIGIL_BTN_THREE
        if (i == BTN_CENTER) {
            // Select: a tap is the centre button, a double tap is BTN_BACK, a hold is BTN_SCREEN
            // (next screen, sent as soon as it is reached). A tap is only sent once no second
            // tap has come within BTN3_DOUBLE_MS of its release; a hold cancels a waiting tap.
            static TickType_t t_press, t_release;
            static bool was_down, tap_pending, held_sent;
            TickType_t t = xTaskGetTickCount();
            if (down && !was_down) { was_down = true; held_sent = false; t_press = t; }
            else if (down && !held_sent && (t - t_press) * portTICK_PERIOD_MS >= BTN3_HOLD_MS) {
                held_sent = true; tap_pending = false;
                if (s_btn_fn) s_btn_fn(BTN_SCREEN);
                any = true;
            }
            else if (!down && was_down) {
                was_down = false;
                if (!held_sent && (t - t_press) * portTICK_PERIOD_MS >= 40) {     // 40 ms debounce
                    if (tap_pending) { tap_pending = false; if (s_btn_fn) s_btn_fn(BTN_BACK); any = true; }
                    else { tap_pending = true; t_release = t; }
                }
            }
            if (tap_pending && !was_down && (t - t_release) * portTICK_PERIOD_MS >= BTN3_DOUBLE_MS) {
                tap_pending = false;
                if (s_btn_fn) s_btn_fn(BTN_CENTER);
                any = true;
            }
            continue;
        }
#endif
        if (down && held[i] < 3 && ++held[i] == 2) {      // two polls in a row = debounced press
            if (s_btn_fn) s_btn_fn(i);
            any = true;
        }
        if (!down) held[i] = 0;
    }
    return any;
}
#endif

#ifdef TFT_QSPI
// QSPI framing, through ESP-IDF's panel IO in quad mode: every transfer starts with a 32-bit
// word of opcode << 24 | command << 8. Settings use opcode 0x02 (everything on one line);
// pixels use 0x32, the data going out on four lines. The pixel DMA is waited for before its
// buffer is reused.
// CO5300: RAMWR (0x2C) rides on the first band of a window and RAMWRC (0x3C) on the rest.
// NV3031B (LovyanGFX's Panel_NV3031B): RAMWR is sent on its own after the window, and every
// band then starts with 0x32 / 0x2C, which carries on where the last band stopped.
#include "esp_lcd_panel_io.h"
#include "freertos/semphr.h"
static esp_lcd_panel_io_handle_t s_io;
static SemaphoreHandle_t s_px_done;
#if SIGIL_TFT_DRIVER == 5300
static uint8_t s_ramwr = 0x2C;
#endif
static bool px_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx) {
    (void)io; (void)e; (void)ctx;
    BaseType_t woke = pdFALSE;
    xSemaphoreGiveFromISR(s_px_done, &woke);
    return woke == pdTRUE;
}
static void tx(const void *data, size_t len, int dc) {
    (void)dc;                                                  // only pixel data comes through here
#if SIGIL_TFT_DRIVER == 5300
    esp_lcd_panel_io_tx_color(s_io, (int)(0x32u << 24 | (uint32_t)s_ramwr << 8), data, len);
    s_ramwr = 0x3C;
#else
    esp_lcd_panel_io_tx_color(s_io, (int)(0x32u << 24 | 0x2Cu << 8), data, len);
#endif
    xSemaphoreTake(s_px_done, pdMS_TO_TICKS(200));
}
static void cmd(uint8_t c, const uint8_t *args, size_t n) {
#if SIGIL_TFT_DRIVER == 5300
    if (c == 0x2C) { s_ramwr = 0x2C; return; }                 // RAMWR rides on the next pixel transfer
#endif
    esp_lcd_panel_io_tx_param(s_io, (int)(0x02u << 24 | (uint32_t)c << 8), args, n);
}
#else
static void tx(const void *data, size_t len, int dc) {
    gpio_set_level(SIGIL_TFT_DC, dc);
    spi_transaction_t t = { .length = len * 8, .tx_buffer = data };
    spi_device_polling_transmit(s_spi, &t);
}
static void cmd(uint8_t c, const uint8_t *args, size_t n) {
    tx(&c, 1, 0);
    if (n) tx(args, n, 1);
}
#endif
#define CMD(c, ...) do { static const uint8_t a_[] = { __VA_ARGS__ }; cmd((c), a_, sizeof a_); } while (0)

// ---- I2C I/O expander (Waveshare's CH32V003-based one at 0x24) ----
// It holds the panel and touch controller resets, a power switch, and the backlight PWM.
// Register 0x02 = direction (1 = output), 0x03 = output levels, 0x05 = backlight PWM 0..255.
#ifdef SIGIL_EXIO_ADDR
#include "board_i2c.h"
#define EXIO_TP_RST  0
#define EXIO_LCD_RST 1
#define EXIO_POWER   5
static i2c_master_dev_handle_t s_exio;
static uint8_t s_exio_out;
static bool exio_write(uint8_t reg, uint8_t v) {
    uint8_t b[2] = { reg, v };
    return s_exio && i2c_master_transmit(s_exio, b, 2, 100) == ESP_OK;
}
// Powers the panel and touch controller and pulses both resets (Waveshare's own order).
static void exio_init(void) {
    s_exio = board_i2c_device(SIGIL_EXIO_ADDR, 400000);
    if (!s_exio) { ESP_LOGW(TAG, "no I/O expander at 0x%02x", SIGIL_EXIO_ADDR); return; }
    exio_write(0x02, 0xFF); exio_write(0x03, 0x00); exio_write(0x05, 0x00);   // backlight off
    exio_write(0x02, (1u << EXIO_TP_RST) | (1u << EXIO_LCD_RST) | (1u << EXIO_POWER));
    s_exio_out = (1u << EXIO_TP_RST) | (1u << EXIO_LCD_RST); exio_write(0x03, s_exio_out);
    vTaskDelay(pdMS_TO_TICKS(50));
    s_exio_out = 0; exio_write(0x03, s_exio_out);
    vTaskDelay(pdMS_TO_TICKS(50));
    s_exio_out = (1u << EXIO_TP_RST) | (1u << EXIO_LCD_RST) | (1u << EXIO_POWER); exio_write(0x03, s_exio_out);
    vTaskDelay(pdMS_TO_TICKS(120));
}
#endif

// ---- LP5814 four-channel LED driver as the backlight (Wio Tracker L2, 0x2C) ----
// Meshtastic device-ui's setup: chip on, 51 mA max, outputs off while configuring, dim and
// engine mode, DC current 200 on all four channels, outputs on, then latch (0x0F must get 0x55).
// After that the brightness is the PWM of the four channels (0x18..0x1B) and needs no latch.
#ifdef SIGIL_LP5814_ADDR
#include "board_i2c.h"
#define LP5814_LEVEL 153                                     // 60 %, Meshtastic's default
static i2c_master_dev_handle_t s_lp;
static bool lp_write(uint8_t reg, uint8_t v) {
    uint8_t b[2] = { reg, v };
    return s_lp && i2c_master_transmit(s_lp, b, 2, 50) == ESP_OK;
}
static void lp_pwm(uint8_t v) { for (int i = 0; i < 4; i++) lp_write(0x18 + i, v); }
static void lp5814_init(void) {
    s_lp = board_i2c_device(SIGIL_LP5814_ADDR, 100000);
    if (!lp_write(0x00, 0x01)) { ESP_LOGW(TAG, "no LP5814 backlight at 0x%02x: the screen stays dark", SIGIL_LP5814_ADDR); return; }
    lp_write(0x01, 0x01); lp_write(0x02, 0x00); lp_write(0x04, 0x4E); lp_write(0x05, 0xF0);
    for (int i = 0; i < 4; i++) lp_write(0x14 + i, 200);
    lp_write(0x02, 0x0F); lp_write(0x0F, 0x55);
    vTaskDelay(pdMS_TO_TICKS(10));                           // engine start-up
    lp_pwm(0);                                               // dark until there is a picture
    ESP_LOGI(TAG, "LP5814 backlight at 0x%02x", SIGIL_LP5814_ADDR);
}
#endif

// Backlight: a GPIO when the board has one, otherwise the expander's PWM.
static void backlight(bool on) {
#if SIGIL_TFT_DRIVER == 5300
    const uint8_t v = on ? 0xC0 : 0x00;                        // AMOLED: brightness register
    cmd(0x51, &v, 1);
#elif defined(SIGIL_LP5814_ADDR)
    lp_pwm(on ? LP5814_LEVEL : 0);
#elif SIGIL_TFT_BL >= 0
    gpio_set_level(SIGIL_TFT_BL, on ? SIGIL_TFT_BL_ON : !SIGIL_TFT_BL_ON);
#elif defined(SIGIL_EXIO_ADDR)
    exio_write(0x05, on ? 255 : 0);
#else
    (void)on;
#endif
}

#define PANEL_W (UI_W * SIGIL_TFT_SCALE)
#define PANEL_H (UI_H * SIGIL_TFT_SCALE)
// Animation pacing. The small panel redraws so fast that each step needs a short pause to
// be seen; the big panel's own redraw time is pause enough.
#define ANIM_PAUSE_MS (SIGIL_TFT_SCALE > 1 ? 0 : 30)
#define HILITE_FRAMES 3
#define BAND_ROWS 8                                          // UI rows sent per SPI transfer
// The picture is sent through a small DMA-capable band buffer when it is scaled up, or when
// it lives in PSRAM. Keeping it in PSRAM saves internal RAM that the SD card's DMA needs.
#if SIGIL_TFT_SCALE > 1 || defined(CONFIG_SPIRAM)
#define USE_BAND_BUF 1
static uint16_t *s_band;                                     // one (enlarged) band of the picture
#endif

static void panel_init(void) {
#ifdef SIGIL_EXIO_ADDR
    exio_init();                                             // power + hardware reset via the expander
#endif
#ifdef SIGIL_PCA_LCD_RST
    // Wio Tracker L2: the PCA9555 powered the panel at boot (pcahi) and holds its reset. Pulse
    // it as Meshtastic does: low 10 ms, high, then 500 ms before the first command.
    board_expander_set(SIGIL_PCA_LCD_RST, false); vTaskDelay(pdMS_TO_TICKS(10));
    board_expander_set(SIGIL_PCA_LCD_RST, true);  vTaskDelay(pdMS_TO_TICKS(500));
#endif
#ifdef SIGIL_PCA_TP_RST
    // Touch reset was held low with its INT line low (pcalo); releasing it now picks I2C 0x5D.
    board_expander_set(SIGIL_PCA_TP_RST, true); vTaskDelay(pdMS_TO_TICKS(60));
#endif
#ifdef SIGIL_LP5814_ADDR
    lp5814_init();
#endif
#if SIGIL_TFT_RST >= 0
    gpio_set_direction(SIGIL_TFT_RST, GPIO_MODE_OUTPUT);
    gpio_set_level(SIGIL_TFT_RST, 0); vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(SIGIL_TFT_RST, 1); vTaskDelay(pdMS_TO_TICKS(120));
#endif
#if SIGIL_TFT_DRIVER == 5300
    // CO5300: sleep out, then page 0, SPI mode, 16-bit colour, brightness control on, display
    // on (the sequence Espressif's esp_lcd_co5300 uses), brightness 0 until there is a picture.
    cmd(0x11, NULL, 0); vTaskDelay(pdMS_TO_TICKS(120));
    CMD(0xFE, 0x00);
    CMD(0xC4, 0x80);
    CMD(0x3A, 0x55);
    CMD(0x53, 0x20);
    CMD(0x63, 0xFF);
    CMD(0x36, SIGIL_TFT_MADCTL);
    CMD(0x51, 0x00);
    cmd(0x29, NULL, 0); vTaskDelay(pdMS_TO_TICKS(20));
    CMD(0x58, 0x00);
    // Black the whole circle once; the UI square is redrawn every frame, the rest stays black.
    {
        const int x0 = CO5300_GAP, x1 = CO5300_GAP + CO5300_RES - 1, y1 = CO5300_RES - 1;
        const uint8_t ca[] = { x0 >> 8, x0 & 0xff, x1 >> 8, x1 & 0xff };
        const uint8_t ra[] = { 0, 0, y1 >> 8, y1 & 0xff };
        cmd(0x2A, ca, 4); cmd(0x2B, ra, 4); cmd(0x2C, NULL, 0);
        const size_t rows = (size_t)PANEL_W * BAND_ROWS * SIGIL_TFT_SCALE / CO5300_RES;   // rows that fit in the band buffer
        memset(s_band, 0, rows * CO5300_RES * 2);
        for (int y = 0; y < CO5300_RES; y += (int)rows) {
            size_t n = (size_t)(CO5300_RES - y) < rows ? (size_t)(CO5300_RES - y) : rows;
            tx(s_band, n * CO5300_RES * 2, 1);
        }
    }
#elif SIGIL_TFT_DRIVER == 3031
    // NV3031B: LovyanGFX 1.2.35 Panel_NV3031B's sequence (what Meshtastic runs on the L2). A NOP
    // first to settle the bus, the factory registers between the two 0xFD unlock/lock writes,
    // 16-bit colour and sleep out; then what LGFX_Device::init_impl adds: inversion OFF,
    // orientation. DISPON on this chip wants one dummy 0x00 parameter.
    cmd(0x00, NULL, 0);
    CMD(0xFD, 0x06, 0x08);
    CMD(0x60, 0x0C);
    CMD(0x61, 0x07, 0x04);
    CMD(0xB4, 0x01);
    CMD(0xB1, 0x0F, 0x02, 0x03);
    CMD(0xB5, 0x02, 0x02, 0x0A, 0x14);
    CMD(0xB6, 0x44, 0x01, 0x9F, 0x00, 0x02);
    CMD(0xDF, 0x11);
    CMD(0x67, 0x21);
    CMD(0x68, 0x90, 0x4F, 0x27, 0x21);
    CMD(0xE1, 0x20, 0x69);
    CMD(0xE4, 0x69, 0x20);
    CMD(0xE2, 0x10, 0x12, 0x12, 0x30, 0x39, 0x3F);
    CMD(0xE5, 0x3F, 0x33, 0x2D, 0x12, 0x12, 0x10);
    CMD(0xE0, 0x06, 0x06, 0x0B, 0x12, 0x11, 0x11, 0x0E, 0x19);
    CMD(0xE3, 0x19, 0x13, 0x14, 0x14, 0x14, 0x12, 0x08, 0x05);
    CMD(0xE6, 0x00, 0xFF);
    CMD(0xE7, 0x01, 0x04, 0x03, 0x03, 0x00, 0x12);
    CMD(0xE8, 0x00, 0x70, 0x00);
    CMD(0xEC, 0x54);
    CMD(0xFD, 0xFA, 0xFC);
    CMD(0x3A, 0x55);                                         // 16 bits per pixel
    cmd(0x11, NULL, 0); vTaskDelay(pdMS_TO_TICKS(120));      // sleep out
    cmd(SIGIL_TFT_INVERT ? 0x21 : 0x20, NULL, 0);
    CMD(0x36, SIGIL_TFT_MADCTL);
    CMD(0x29, 0x00); vTaskDelay(pdMS_TO_TICKS(20));          // display on
#else
    cmd(0x01, NULL, 0); vTaskDelay(pdMS_TO_TICKS(150));     // software reset
#endif
#ifdef TFT_QSPI
#elif SIGIL_TFT_DRIVER == 7796
    // Waveshare's ST7796 sequence from their working ESP-IDF BSP (ESP32-C5-Touch-LCD-3.5).
    cmd(0x11, NULL, 0); vTaskDelay(pdMS_TO_TICKS(100));      // sleep out
    CMD(0x36, SIGIL_TFT_MADCTL);
    CMD(0x3A, 0x55);                                         // 16 bits per pixel
    CMD(0xF0, 0xC3); CMD(0xF0, 0x96);                        // unlock command set 2
    CMD(0xB4, 0x01);
    CMD(0xB7, 0xC6);
    CMD(0xE8, 0x40, 0x8A, 0x00, 0x00, 0x29, 0x19, 0xA5, 0x33);
    CMD(0xC1, 0x06); CMD(0xC2, 0xA7); CMD(0xC5, 0x18);
    CMD(0xE0, 0xF0, 0x09, 0x0B, 0x06, 0x04, 0x15, 0x2F, 0x54, 0x42, 0x3C, 0x17, 0x14, 0x18, 0x1B);
    CMD(0xE1, 0xF0, 0x09, 0x0B, 0x06, 0x04, 0x03, 0x2D, 0x43, 0x42, 0x3B, 0x16, 0x14, 0x17, 0x1B);
    CMD(0xF0, 0x3C); CMD(0xF0, 0x69);                        // lock it again
    cmd(SIGIL_TFT_INVERT ? 0x21 : 0x20, NULL, 0);            // this panel wants inversion on
    cmd(0x29, NULL, 0); vTaskDelay(pdMS_TO_TICKS(120));      // display on
#elif SIGIL_TFT_DRIVER == 7789
    // ST7789 (T-Deck): its power-on defaults are good; set orientation, 16-bit colour, inversion.
    cmd(0x11, NULL, 0); vTaskDelay(pdMS_TO_TICKS(120));      // sleep out
    CMD(0x36, SIGIL_TFT_MADCTL);
    CMD(0x3A, 0x55);                                         // 16 bits per pixel
    cmd(SIGIL_TFT_INVERT ? 0x21 : 0x20, NULL, 0);
    cmd(0x13, NULL, 0);                                      // normal display mode
    cmd(0x29, NULL, 0); vTaskDelay(pdMS_TO_TICKS(20));       // display on
#elif SIGIL_TFT_DRIVER == 9341
    CMD(0xEF, 0x03, 0x80, 0x02);
    CMD(0xCF, 0x00, 0xC1, 0x30);
    CMD(0xED, 0x64, 0x03, 0x12, 0x81);
    CMD(0xE8, 0x85, 0x00, 0x78);
    CMD(0xCB, 0x39, 0x2C, 0x00, 0x34, 0x02);
    CMD(0xF7, 0x20);
    CMD(0xEA, 0x00, 0x00);
    CMD(0xC0, 0x23);                                         // power control
    CMD(0xC1, 0x10);
    CMD(0xC5, 0x3E, 0x28);                                   // VCOM
    CMD(0xC7, 0x86);
    CMD(0x36, SIGIL_TFT_MADCTL);
    CMD(0x3A, 0x55);                                         // 16 bits per pixel
    CMD(0xB1, 0x00, 0x18);                                   // frame rate
    CMD(0xB6, 0x08, 0x82, 0x27);                             // display function
    CMD(0xF2, 0x00);
    CMD(0x26, 0x01);                                         // gamma curve
    CMD(0xE0, 0x0F, 0x31, 0x2B, 0x0C, 0x0E, 0x08, 0x4E, 0xF1, 0x37, 0x07, 0x10, 0x03, 0x0E, 0x09, 0x00);
    CMD(0xE1, 0x00, 0x0E, 0x14, 0x03, 0x11, 0x07, 0x31, 0xC1, 0x48, 0x08, 0x0F, 0x0C, 0x31, 0x36, 0x0F);
    cmd(0x11, NULL, 0); vTaskDelay(pdMS_TO_TICKS(120));      // sleep out
    cmd(0x29, NULL, 0); vTaskDelay(pdMS_TO_TICKS(20));       // display on
#else
    cmd(0x11, NULL, 0); vTaskDelay(pdMS_TO_TICKS(255));     // sleep out
    CMD(0xB1, 0x01, 0x2C, 0x2D);                             // frame rate, normal mode
    CMD(0xB2, 0x01, 0x2C, 0x2D);
    CMD(0xB3, 0x01, 0x2C, 0x2D, 0x01, 0x2C, 0x2D);
    CMD(0xB4, 0x07);                                         // no display inversion
    CMD(0xC0, 0xA2, 0x02, 0x84);                             // power control
    CMD(0xC1, 0xC5);
    CMD(0xC2, 0x0A, 0x00);
    CMD(0xC3, 0x8A, 0x2A);
    CMD(0xC4, 0x8A, 0xEE);
    CMD(0xC5, 0x0E);                                         // VCOM
    cmd(SIGIL_TFT_INVERT ? 0x21 : 0x20, NULL, 0);            // colour inversion on/off
    CMD(0x36, SIGIL_TFT_MADCTL);
    CMD(0x3A, 0x05);                                         // 16 bits per pixel
    CMD(0xE0, 0x02, 0x1C, 0x07, 0x12, 0x37, 0x32, 0x29, 0x2D, 0x29, 0x25, 0x2B, 0x39, 0x00, 0x01, 0x03, 0x10);
    CMD(0xE1, 0x03, 0x1D, 0x07, 0x06, 0x2E, 0x2C, 0x29, 0x2D, 0x2E, 0x2E, 0x37, 0x3F, 0x00, 0x00, 0x02, 0x10);
    cmd(0x13, NULL, 0); vTaskDelay(pdMS_TO_TICKS(10));       // normal display on
    cmd(0x29, NULL, 0); vTaskDelay(pdMS_TO_TICKS(100));      // display on
#endif
}


static void flush(void) {
    const int x1 = TFT_XOFF + PANEL_W - 1, y1 = TFT_YOFF + PANEL_H - 1;
    const uint8_t ca[] = { TFT_XOFF >> 8, TFT_XOFF & 0xff, x1 >> 8, x1 & 0xff };
    const uint8_t ra[] = { TFT_YOFF >> 8, TFT_YOFF & 0xff, y1 >> 8, y1 & 0xff };
    cmd(0x2A, ca, 4); cmd(0x2B, ra, 4); cmd(0x2C, NULL, 0);
    // One SPI transfer cannot carry the whole frame, so send it in bands of a few rows.
#if SIGIL_TFT_SCALE > 1
    for (int y = 0; y < UI_H; y += BAND_ROWS) {
        uint16_t *o = s_band;
        for (int r = 0; r < BAND_ROWS; r++) {
            const uint16_t *src = s_fb + (y + r) * UI_W;
            for (int rep = 0; rep < SIGIL_TFT_SCALE; rep++)
                for (int x = 0; x < UI_W; x++)
                    for (int k = 0; k < SIGIL_TFT_SCALE; k++) *o++ = src[x];
        }
        tx(s_band, (size_t)PANEL_W * BAND_ROWS * SIGIL_TFT_SCALE * 2, 1);
    }
#elif defined(USE_BAND_BUF)
    const size_t band = UI_W * BAND_ROWS * 2;
    for (size_t off = 0; off < (size_t)UI_W * UI_H * 2; off += band) {
        memcpy(s_band, (const uint8_t *)s_fb + off, band);
        tx(s_band, band, 1);
    }
#else
    const size_t band = UI_W * BAND_ROWS * 2;
    for (size_t off = 0; off < (size_t)UI_W * UI_H * 2; off += band) tx((const uint8_t *)s_fb + off, band, 1);
#endif
}

#if SIGIL_TFT_SCALE > 1
// Sends one rectangle of the picture (UI coordinates). The big panels spend most of a frame
// on the SPI transfer, so the screen-change wipe resends only the blocks that changed.
static void flush_rect(int ux, int uy, int uw, int uh) {
    if (uw <= 0 || uh <= 0) return;
    const int S = SIGIL_TFT_SCALE;
    const int x0 = TFT_XOFF + ux * S, x1 = x0 + uw * S - 1, y0 = TFT_YOFF + uy * S, y1 = y0 + uh * S - 1;
    const uint8_t ca[] = { x0 >> 8, x0 & 0xff, x1 >> 8, x1 & 0xff };
    const uint8_t ra[] = { y0 >> 8, y0 & 0xff, y1 >> 8, y1 & 0xff };
    cmd(0x2A, ca, 4); cmd(0x2B, ra, 4); cmd(0x2C, NULL, 0);
    for (int y = uy; y < uy + uh; y += BAND_ROWS) {
        int rows = uy + uh - y < BAND_ROWS ? uy + uh - y : BAND_ROWS;
        uint16_t *o = s_band;
        for (int r = 0; r < rows; r++) {
            const uint16_t *src = s_fb + (y + r) * UI_W + ux;
            for (int rep = 0; rep < S; rep++)
                for (int x = 0; x < uw; x++)
                    for (int k = 0; k < S; k++) *o++ = src[x];
        }
        tx(s_band, (size_t)uw * S * rows * S * 2, 1);
    }
}
#endif

// ---- XPT2046 resistive touch panel on the same SPI bus ----
#if SIGIL_TOUCH_CS >= 0
#ifndef SIGIL_TOUCH_SWAP
#define SIGIL_TOUCH_SWAP 0           // 1 if the controller's X runs along the screen's Y
#endif
#ifndef SIGIL_TOUCH_INVX
#define SIGIL_TOUCH_INVX 0
#endif
#ifndef SIGIL_TOUCH_INVY
#define SIGIL_TOUCH_INVY 0
#endif
#define TOUCH_MIN 300                // usable range of the 12-bit readings
#define TOUCH_MAX 3800
static spi_device_handle_t s_touch;

static int touch_read(uint8_t command) {
    uint8_t txb[3] = { command, 0, 0 }, rxb[3] = { 0 };
    spi_transaction_t t = { .length = 24, .tx_buffer = txb, .rx_buffer = rxb };
    if (spi_device_polling_transmit(s_touch, &t) != ESP_OK) return 0;
    return ((rxb[1] << 8) | rxb[2]) >> 3;
}
// Returns true once per tap, with the raw position at the moment of contact.
static bool touch_poll(void) {
    static uint8_t down;
    int z1 = touch_read(0xB1), z2 = touch_read(0xC1);
    bool pressed = z1 > 80 && (z1 + 4095 - z2) > 500;
    if (!pressed) { touch_read(0xD0); down = 0; return false; }
    int rx = (touch_read(0xD1) + touch_read(0xD1)) / 2;
    int ry = (touch_read(0x91) + touch_read(0x90)) / 2;      // last read powers the ADC down
    if (down < 3 && ++down == 2) {                           // second poll in a row = a real tap
        int a = SIGIL_TOUCH_SWAP ? ry : rx, b = SIGIL_TOUCH_SWAP ? rx : ry;
        int x = (a - TOUCH_MIN) * UI_W / (TOUCH_MAX - TOUCH_MIN);
        int y = (b - TOUCH_MIN) * UI_H / (TOUCH_MAX - TOUCH_MIN);
        if (SIGIL_TOUCH_INVX) x = UI_W - 1 - x;
        if (SIGIL_TOUCH_INVY) y = UI_H - 1 - y;
        if (x < 0) x = 0;
        if (x >= UI_W) x = UI_W - 1;
        if (y < 0) y = 0;
        if (y >= UI_H) y = UI_H - 1;
        if (s_touch_fn) s_touch_fn(x, y, rx, ry);
        return true;
    }
    return false;
}
#elif defined(SIGIL_TOUCH_FT6336)
// ---- FT6336 capacitive touch controller on the board's I2C bus (address 0x38) ----
// Register 0x02 holds the number of touches; 0x03..0x06 the first point (12-bit X and Y).
// Raw coordinates are in panel pixels (320 x 480 portrait); SWAP/INVX/INVY fix orientation.
#include "board_i2c.h"
#ifndef SIGIL_TOUCH_SWAP
#define SIGIL_TOUCH_SWAP 0
#endif
#ifndef SIGIL_TOUCH_INVX
#define SIGIL_TOUCH_INVX 0
#endif
#ifndef SIGIL_TOUCH_INVY
#define SIGIL_TOUCH_INVY 0
#endif
static i2c_master_dev_handle_t s_ft;
// Returns true once per tap, with the position where the finger first came down.
static bool touch_poll(void) {
    static uint8_t down;
    static bool tried;
    if (!s_ft) {
        if (tried) return false;
        tried = true;
        s_ft = board_i2c_device(0x38, 400000);
        if (!s_ft) return false;
    }
    uint8_t reg = 0x02, b[5];
    if (i2c_master_transmit_receive(s_ft, &reg, 1, b, sizeof b, 50) != ESP_OK) return false;
    int n = b[0] & 0x0F;
    if (n == 0 || n > 2) { down = 0; return false; }
    int rx = ((b[1] & 0x0F) << 8) | b[2], ry = ((b[3] & 0x0F) << 8) | b[4];
    if (down < 3 && ++down == 2) {                           // second poll in a row = a real tap
        int a = SIGIL_TOUCH_SWAP ? ry : rx, c = SIGIL_TOUCH_SWAP ? rx : ry;
        int x = a / SIGIL_TFT_SCALE, y = c / SIGIL_TFT_SCALE;
        if (SIGIL_TOUCH_INVX) x = UI_W - 1 - x;
        if (SIGIL_TOUCH_INVY) y = UI_H - 1 - y;
        if (x < 0) x = 0;
        if (x >= UI_W) x = UI_W - 1;
        if (y < 0) y = 0;
        if (y >= UI_H) y = UI_H - 1;
        if (s_touch_fn) s_touch_fn(x, y, rx, ry);
        return true;
    }
    return false;
}
#elif defined(SIGIL_TOUCH_GT911)
// ---- GT911 capacitive touch controller on the board's I2C bus (0x5D, or 0x14) ----
// 16-bit registers: 0x814E = status (bit 7 new report, low nibble = touches, write 0 to
// clear), 0x8150.. = first point, X then Y, little-endian, in panel pixels. On the T-Deck the
// controller's X runs down the landscape screen and its Y across it (as in LilyGo's demo:
// swap X/Y, mirror Y).
#include "board_i2c.h"
#ifndef SIGIL_TOUCH_SWAP
#define SIGIL_TOUCH_SWAP 1
#endif
#ifndef SIGIL_TOUCH_INVX
#define SIGIL_TOUCH_INVX 0
#endif
#ifndef SIGIL_TOUCH_INVY
#define SIGIL_TOUCH_INVY 1
#endif
static i2c_master_dev_handle_t s_gt;
static bool gt_read(uint16_t reg, uint8_t *b, size_t n) {
    uint8_t r[2] = { reg >> 8, reg & 0xff };
    return i2c_master_transmit_receive(s_gt, r, 2, b, n, 50) == ESP_OK;
}
// Returns true once per tap, with the position where the finger first came down.
static bool touch_poll(void) {
    static uint8_t down;
    static TickType_t next_try;
    if (!s_gt) {                                         // look for it every 2 s until it answers
        TickType_t t = xTaskGetTickCount();
        if ((int32_t)(t - next_try) < 0) return false;
        next_try = t + pdMS_TO_TICKS(2000);
        i2c_master_bus_handle_t bus = board_i2c_bus();
        if (!bus) return false;
        uint8_t a = i2c_master_probe(bus, 0x5D, 50) == ESP_OK ? 0x5D : (i2c_master_probe(bus, 0x14, 50) == ESP_OK ? 0x14 : 0);
        if (!a || !(s_gt = board_i2c_device(a, 400000))) return false;
        ESP_LOGI(TAG, "GT911 touch at 0x%02x", a);
    }
    uint8_t st;
    if (!gt_read(0x814E, &st, 1) || !(st & 0x80)) return false;   // no new report: nothing changed
    int n = st & 0x0F;
    uint8_t p[4] = { 0 };
    bool ok = n >= 1 && n <= 5 && gt_read(0x8150, p, sizeof p);
    uint8_t clr[3] = { 0x81, 0x4E, 0 };
    i2c_master_transmit(s_gt, clr, sizeof clr, 50);
    if (!ok) { down = 0; return false; }
    int rx = p[0] | (p[1] << 8), ry = p[2] | (p[3] << 8);
    if (down < 3 && ++down == 2) {                           // second report in a row = a real tap
        int a = SIGIL_TOUCH_SWAP ? ry : rx, c = SIGIL_TOUCH_SWAP ? rx : ry;
        int x = a / SIGIL_TFT_SCALE, y = c / SIGIL_TFT_SCALE;
        if (SIGIL_TOUCH_INVX) x = UI_W - 1 - x;
        if (SIGIL_TOUCH_INVY) y = UI_H - 1 - y;
        if (x < 0) x = 0;
        if (x >= UI_W) x = UI_W - 1;
        if (y < 0) y = 0;
        if (y >= UI_H) y = UI_H - 1;
        if (s_touch_fn) s_touch_fn(x, y, rx, ry);
        return true;
    }
    return false;
}
#elif defined(SIGIL_TOUCH_CST9217)
// ---- CST9217 capacitive touch (Waveshare AMOLED 1.75C) at 0x5A on the board's I2C bus ----
// It sleeps between touches and NACKs polls, so it is read only after its interrupt (falling
// edge): write 0xD000, read 15 bytes, then write 0xD000 0xAB to acknowledge. Byte 6 must be
// 0xAB, byte 5 & 0x7F is the number of touches, and the first touch is bytes 0..3 (low nibble
// of byte 0 = 6 while pressed; X = b1 << 4 | b3 >> 4, Y = b2 << 4 | b3 & 15). The panel's
// coordinates are mirrored on both axes relative to the picture (as Waveshare's demo sets them).
#include "board_i2c.h"
#include "esp_attr.h"
#ifndef SIGIL_TOUCH_INT
#define SIGIL_TOUCH_INT -1
#endif
#ifndef SIGIL_TOUCH_RST
#define SIGIL_TOUCH_RST -1
#endif
static i2c_master_dev_handle_t s_cst;
static volatile bool s_cst_irq;
static void IRAM_ATTR cst_isr(void *arg) { (void)arg; s_cst_irq = true; }
static bool touch_poll(void) {
    static bool tried;
    static uint8_t down;
    static TickType_t last;
    if (!tried) {
        tried = true;
#if SIGIL_TOUCH_RST >= 0
        gpio_set_direction(SIGIL_TOUCH_RST, GPIO_MODE_OUTPUT);
        gpio_set_level(SIGIL_TOUCH_RST, 0); vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(SIGIL_TOUCH_RST, 1); vTaskDelay(pdMS_TO_TICKS(50));
#endif
#if SIGIL_TOUCH_INT >= 0
        gpio_config_t io = { .pin_bit_mask = 1ULL << SIGIL_TOUCH_INT, .mode = GPIO_MODE_INPUT,
                             .pull_up_en = GPIO_PULLUP_ENABLE, .intr_type = GPIO_INTR_NEGEDGE };
        gpio_config(&io);
        gpio_install_isr_service(0);
        gpio_isr_handler_add(SIGIL_TOUCH_INT, cst_isr, NULL);
#endif
        s_cst = board_i2c_device(0x5A, 400000);
        if (s_cst) ESP_LOGI(TAG, "CST9217 touch on I2C 0x5A");
    }
    if (!s_cst) return false;
    if (!s_cst_irq) {
        if (down && xTaskGetTickCount() - last > pdMS_TO_TICKS(200)) down = 0;   // finger lifted
        return false;
    }
    s_cst_irq = false;
    uint8_t reg[3] = { 0xD0, 0x00, 0xAB }, b[15] = { 0 };
    bool ok = i2c_master_transmit_receive(s_cst, reg, 2, b, sizeof b, 50) == ESP_OK;
    i2c_master_transmit(s_cst, reg, 3, 50);
    if (!ok || b[6] != 0xAB || (b[5] & 0x7F) == 0 || (b[0] & 0x0F) != 0x06) { down = 0; return false; }
    last = xTaskGetTickCount();
    int rx = b[1] << 4 | b[3] >> 4, ry = b[2] << 4 | (b[3] & 0x0F);
    if (down < 3 && ++down == 2) {                           // second report in a row = a real tap
        int px = CO5300_RES - 1 - rx, py = CO5300_RES - 1 - ry;   // mirrored on both axes
        int x = (px - (TFT_XOFF - CO5300_GAP)) / SIGIL_TFT_SCALE, y = (py - TFT_YOFF) / SIGIL_TFT_SCALE;
        if (x < 0) x = 0;
        if (x >= UI_W) x = UI_W - 1;
        if (y < 0) y = 0;
        if (y >= UI_H) y = UI_H - 1;
        if (s_touch_fn) s_touch_fn(x, y, rx, ry);
        return true;
    }
    return false;
}
#else
static bool touch_poll(void) { return false; }
#endif

#ifdef SIGIL_KBD_ADDR
// ---- I2C keyboard (T-Deck: an ESP32-C3 at 0x55 that returns one byte per key, 0 = none) ----
// For now the keys only drive the menus: W A S D move, Enter or Space select, Backspace back.
#include "board_i2c.h"
static i2c_master_dev_handle_t s_kbd;
static bool kbd_poll(void) {
    static TickType_t next_try;
    if (!s_kbd) {                                        // the keyboard boots after power-on
        TickType_t t = xTaskGetTickCount();
        if ((int32_t)(t - next_try) < 0) return false;
        next_try = t + pdMS_TO_TICKS(2000);
        i2c_master_bus_handle_t bus = board_i2c_bus();
        if (!bus || i2c_master_probe(bus, SIGIL_KBD_ADDR, 50) != ESP_OK) return false;
        if (!(s_kbd = board_i2c_device(SIGIL_KBD_ADDR, 100000))) return false;
        ESP_LOGI(TAG, "keyboard at 0x%02x", SIGIL_KBD_ADDR);
    }
    uint8_t k = 0;
    if (i2c_master_receive(s_kbd, &k, 1, 20) != ESP_OK || k == 0) return false;
    if (s_key_fn && s_key_fn(k)) return true;            // the main firmware wanted the key itself (typing)
    int b;
    switch (k) {
    case 'w': case 'W': b = BTN_UP; break;
    case 's': case 'S': b = BTN_DOWN; break;
    case 'a': case 'A': case 0x08: b = BTN_LEFT; break;
    case 'd': case 'D': b = BTN_RIGHT; break;
    case '\r': case '\n': case ' ': b = BTN_CENTER; break;
    default: return false;
    }
    if (s_btn_fn) s_btn_fn(b);
    return true;
}
#else
static bool kbd_poll(void) { return false; }
#endif

static void display_task(void *arg) {
    (void)arg;
    panel_init();
    buttons_init();
    ui_stats_t st;
    int last_screen = -1, last_sel = 0;
    for (unsigned frame = 0;; frame++) {
        memset(&st, 0, sizeof st);
        s_fn(&st);
        if (last_screen >= 0 && st.screen != last_screen) {
            // Block wipe: green cells cover the old screen, then uncover the new one.
#if SIGIL_TFT_SCALE > 1
            uint8_t prev = 0;                                // cells solid on the panel so far
#endif
            for (int i = 0; i < UI_WIPE_STEPS; i++) {
                ui_render_wipe(s_fb, &st, frame, true, last_screen, st.screen, i);
#if SIGIL_TFT_SCALE > 1
                // Resend only what changed: cells that turned solid or clear, and at the swap
                // the header and any cell left uncovered (they now show the new screen).
                uint8_t m = ui_wipe_mask(i), dirty = m ^ prev;
                int x, y, w, h;
                if (i == UI_WIPE_SWAP) { dirty |= ~m & 0x3F; ui_wipe_cell(-1, &x, &y, &w, &h); flush_rect(x, y, w, h); }
                for (int c = 0; c < 6; c++)
                    if (dirty >> c & 1) { ui_wipe_cell(c, &x, &y, &w, &h); flush_rect(x, y, w, h); }
                prev = m;
#else
                flush();
#endif
                if (ANIM_PAUSE_MS) vTaskDelay(pdMS_TO_TICKS(ANIM_PAUSE_MS));
            }
        } else if (st.screen == UI_SCREEN_MENU && st.menu_sel != last_sel) {
            // The highlight snaps onto the new row, building in from its right edge.
            for (int i = 1; i < HILITE_FRAMES; i++) {
                st.menu_anim = 256 * i / HILITE_FRAMES;
                ui_render(s_fb, &st, frame, true);
                flush();
                if (ANIM_PAUSE_MS) vTaskDelay(pdMS_TO_TICKS(ANIM_PAUSE_MS));
            }
        }
        last_screen = st.screen; last_sel = st.menu_sel;
        st.menu_anim = 256;
        ui_render(s_fb, &st, frame, true);
        flush();
        if (frame == 0) backlight(true);                             // light up once there is a picture
        // Redraw 5 times a second, or at once when a button is pressed.
        for (int i = 0; i < 8; i++) {
            vTaskDelay(pdMS_TO_TICKS(25));
            if (buttons_poll() | touch_poll() | kbd_poll()) break;
        }
    }
}

bool display_start(display_stats_fn fn, display_button_fn btn, display_touch_fn touch) {
    s_fn = fn; s_btn_fn = btn; s_touch_fn = touch;
#ifdef USE_BAND_BUF
    s_band = heap_caps_malloc((size_t)PANEL_W * BAND_ROWS * SIGIL_TFT_SCALE * 2, MALLOC_CAP_DMA);
    if (!s_band) { ESP_LOGE(TAG, "no memory for scaling buffer"); return false; }
#endif
    // Panels that copy each band into s_band before sending can keep the picture itself in
    // PSRAM where there is one; without PSRAM the unscaled panels send straight from it (DMA).
#if defined(USE_BAND_BUF) && defined(CONFIG_SPIRAM)
    s_fb = heap_caps_malloc(UI_W * UI_H * 2, MALLOC_CAP_SPIRAM);
    if (!s_fb) s_fb = heap_caps_malloc(UI_W * UI_H * 2, MALLOC_CAP_DMA);
#else
    s_fb = heap_caps_malloc(UI_W * UI_H * 2, MALLOC_CAP_DMA);
#endif
    if (!s_fb) { ESP_LOGE(TAG, "no memory for framebuffer"); return false; }

#if SIGIL_TFT_BL >= 0
    gpio_set_direction(SIGIL_TFT_BL, GPIO_MODE_OUTPUT);
    gpio_set_level(SIGIL_TFT_BL, !SIGIL_TFT_BL_ON);
#endif
#ifdef TFT_QSPI
    s_px_done = xSemaphoreCreateBinary();
    // SPI mode 0 for the CO5300, 3 for the NV3031B (as LovyanGFX drives it).
    esp_lcd_panel_io_spi_config_t io = { .cs_gpio_num = SIGIL_TFT_CS, .dc_gpio_num = -1,
                                         .spi_mode = SIGIL_TFT_DRIVER == 3031 ? 3 : 0,
                                         .pclk_hz = TFT_HZ, .trans_queue_depth = 2,
                                         .on_color_trans_done = px_done, .lcd_cmd_bits = 32, .lcd_param_bits = 8,
                                         .flags = { .quad_mode = 1 } };
    if (!s_px_done || esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io, &s_io) != ESP_OK) {
        ESP_LOGE(TAG, "QSPI panel setup failed");
        return false;
    }
#else
    gpio_set_direction(SIGIL_TFT_DC, GPIO_MODE_OUTPUT);
    spi_device_interface_config_t dev = { .clock_speed_hz = TFT_HZ, .mode = 0,
                                          .spics_io_num = SIGIL_TFT_CS, .queue_size = 1 };
    if (spi_bus_add_device(SPI2_HOST, &dev, &s_spi) != ESP_OK) {
        ESP_LOGE(TAG, "SPI setup failed");
        return false;
    }
#endif
#if SIGIL_TOUCH_CS >= 0
    spi_device_interface_config_t tdev = { .clock_speed_hz = 2 * 1000 * 1000, .mode = 0,
                                           .spics_io_num = SIGIL_TOUCH_CS, .queue_size = 1 };
    if (spi_bus_add_device(SPI2_HOST, &tdev, &s_touch) != ESP_OK) ESP_LOGE(TAG, "touch setup failed");
#endif
#ifdef SIGIL_LORA_CS
    xTaskCreate(display_task, "display", 8192, NULL, 2, NULL);   // the LoRa views wrap text on this stack
#else
    xTaskCreate(display_task, "display", 4096, NULL, 2, NULL);
#endif
    return true;
}
#endif
