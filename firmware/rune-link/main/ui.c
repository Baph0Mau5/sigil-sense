// Screen and LED: how many boards are linked, at a glance.
//   T-Dongles: 0.96" ST7735 160x80 (big count, board names, PC link + scan state) and the APA102.
//   XIAOs:     the user LED blinks the count every 3 s (one long blink = PC attached, no boards).
#include <string.h>
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_timer.h"
#include "boards.h"
#include "font8x8.h"
#include "link.h"

#define HOST_ALIVE_US (6 * 1000 * 1000)   // Rune pings every 2 s
static bool host_alive(void) { int64_t t = proto_last_host_us(); return t && esp_timer_get_time() - t < HOST_ALIVE_US; }

// Sigil theme: acid green / hot pink / grey on black (RGB565).
#define C_BLACK 0x0000
#define C_LIME  0x97E0          // ~ #92fb00
#define C_PINK  0xF92D          // ~ #ff246e
#define C_GREY  0x8431
#define C_DIM   0x2945
#define C_WHITE 0xEF7D

#if RL_RGB
// One APA102: start frame, LED frame (brightness, B, G, R), end frame. Bit-banged; it is one LED.
static void apa_byte(uint8_t b) {
    for (int i = 7; i >= 0; i--) {
        gpio_set_level(RL_RGB_DI, (b >> i) & 1);
        gpio_set_level(RL_RGB_CI, 1);
        gpio_set_level(RL_RGB_CI, 0);
    }
}
static void rgb(uint8_t r, uint8_t g, uint8_t b, uint8_t bright) {
    for (int i = 0; i < 4; i++) apa_byte(0x00);
    apa_byte(0xE0 | (bright & 0x1f)); apa_byte(b); apa_byte(g); apa_byte(r);
    for (int i = 0; i < 4; i++) apa_byte(0xFF);
}
#endif

#if RL_LCD
static spi_device_handle_t s_lcd;
static uint16_t s_fb[RL_LCD_W * RL_LCD_H];

static void lcd_cmd(uint8_t c, const uint8_t *data, int len) {
    spi_transaction_t t = { .length = 8, .tx_buffer = &c };
    gpio_set_level(RL_LCD_DC, 0);
    spi_device_polling_transmit(s_lcd, &t);
    if (len) {
        spi_transaction_t d = { .length = 8 * len, .tx_buffer = data };
        gpio_set_level(RL_LCD_DC, 1);
        spi_device_polling_transmit(s_lcd, &d);
    }
}
#define LCMD(c, ...) do { const uint8_t _d[] = { __VA_ARGS__ }; lcd_cmd(c, _d, sizeof _d); } while (0)

static void lcd_init(void) {
    spi_bus_config_t bus = { .mosi_io_num = RL_LCD_MOSI, .miso_io_num = -1, .sclk_io_num = RL_LCD_SCLK,
                             .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = RL_LCD_W * 16 * 2 };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
    spi_device_interface_config_t dev = { .clock_speed_hz = 20 * 1000 * 1000, .mode = 0, .spics_io_num = RL_LCD_CS, .queue_size = 2 };
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &dev, &s_lcd));
    gpio_config_t io = { .pin_bit_mask = (1ULL << RL_LCD_DC) | (1ULL << RL_LCD_RST) | (1ULL << RL_LCD_BL), .mode = GPIO_MODE_OUTPUT };
    gpio_config(&io);
    gpio_set_level(RL_LCD_BL, !RL_LCD_BL_ON);
    gpio_set_level(RL_LCD_RST, 0); vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(RL_LCD_RST, 1); vTaskDelay(pdMS_TO_TICKS(120));
    // Same sequence sigil-sense drives this panel with (display.c, ST7735 80x160).
    lcd_cmd(0x11, NULL, 0); vTaskDelay(pdMS_TO_TICKS(255));
    LCMD(0xB1, 0x01, 0x2C, 0x2D); LCMD(0xB2, 0x01, 0x2C, 0x2D); LCMD(0xB3, 0x01, 0x2C, 0x2D, 0x01, 0x2C, 0x2D);
    LCMD(0xB4, 0x07);
    LCMD(0xC0, 0xA2, 0x02, 0x84); LCMD(0xC1, 0xC5); LCMD(0xC2, 0x0A, 0x00); LCMD(0xC3, 0x8A, 0x2A); LCMD(0xC4, 0x8A, 0xEE);
    LCMD(0xC5, 0x0E);
    lcd_cmd(RL_LCD_INVERT ? 0x21 : 0x20, NULL, 0);
    LCMD(0x36, RL_LCD_MADCTL);
    LCMD(0x3A, 0x05);
    LCMD(0xE0, 0x02, 0x1C, 0x07, 0x12, 0x37, 0x32, 0x29, 0x2D, 0x29, 0x25, 0x2B, 0x39, 0x00, 0x01, 0x03, 0x10);
    LCMD(0xE1, 0x03, 0x1D, 0x07, 0x06, 0x2E, 0x2C, 0x29, 0x2D, 0x2E, 0x2E, 0x37, 0x3F, 0x00, 0x00, 0x02, 0x10);
    lcd_cmd(0x13, NULL, 0); vTaskDelay(pdMS_TO_TICKS(10));
    lcd_cmd(0x29, NULL, 0); vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level(RL_LCD_BL, RL_LCD_BL_ON);
}

static void flush(void) {
    const int x1 = RL_LCD_XOFF + RL_LCD_W - 1, y1 = RL_LCD_YOFF + RL_LCD_H - 1;
    LCMD(0x2A, 0, RL_LCD_XOFF, x1 >> 8, x1 & 0xff);
    LCMD(0x2B, 0, RL_LCD_YOFF, y1 >> 8, y1 & 0xff);
    lcd_cmd(0x2C, NULL, 0);
    gpio_set_level(RL_LCD_DC, 1);
    static uint16_t band[RL_LCD_W * 16];
    for (int y = 0; y < RL_LCD_H; y += 16) {
        for (int i = 0; i < RL_LCD_W * 16; i++) { uint16_t c = s_fb[y * RL_LCD_W + i]; band[i] = (c >> 8) | (c << 8); }
        spi_transaction_t t = { .length = RL_LCD_W * 16 * 16, .tx_buffer = band };
        spi_device_polling_transmit(s_lcd, &t);
    }
}

static void fill(int x, int y, int w, int h, uint16_t c) {
    for (int j = y; j < y + h && j < RL_LCD_H; j++)
        for (int i = x; i < x + w && i < RL_LCD_W; i++)
            if (i >= 0 && j >= 0) s_fb[j * RL_LCD_W + i] = c;
}
static int text(int x, int y, const char *s, uint16_t c, int scale) {
    for (; *s; s++, x += 8 * scale) {
        unsigned ch = (unsigned char)*s;
        if (ch < 32 || ch > 126) ch = '?';
        const uint8_t *g = FONT8X8[ch - 32];
        for (int r = 0; r < 8; r++)
            for (int b = 0; b < 8; b++)
                if (g[r] & (0x80 >> b)) fill(x + b * scale, y + r * scale, scale, scale, c);
    }
    return x;
}

static void draw(const link_status_t *st, bool alive, int frame) {
    fill(0, 0, RL_LCD_W, RL_LCD_H, C_BLACK);
    // Header: RUNE LINK, PC link dot, scan marker.
    fill(0, 0, RL_LCD_W, 11, C_LIME);
    text(2, 2, "RUNE LINK", C_BLACK, 1);
    text(RL_LCD_W - 34, 2, alive ? "PC" : "--", C_BLACK, 1);
    fill(RL_LCD_W - 14, 2, 8, 7, alive ? C_BLACK : C_LIME);
    // Big count on the left, label under it.
    char n[4]; snprintf(n, sizeof n, "%d", st->connected);
    uint16_t big = st->pairing ? C_PINK : st->connected ? C_LIME : C_GREY;
    text(st->connected > 9 ? 2 : 10, 18, n, big, 5);
    text(4, 62, st->connected == 1 ? "BOARD" : "BOARDS", C_WHITE, 1);
    // Right column: board names, or what the Link is doing.
    int x = 62, y = 16;
    fill(x - 4, 14, 1, RL_LCD_H - 16, C_DIM);
    if (st->pairing) {
        text(x, y, "PAIRING", C_PINK, 1); text(x, y + 12, "enter the", C_WHITE, 1); text(x, y + 22, "code in", C_WHITE, 1); text(x, y + 32, "Rune", C_WHITE, 1);
    } else if (st->name_count) {
        for (int i = 0; i < st->name_count && i < 5; i++) {
            char nm[13]; snprintf(nm, sizeof nm, "%s", st->names[i]);
            text(x, y + i * 11, nm, C_WHITE, 1);
        }
    } else {
        text(x, y, alive ? "ready" : "plug into", alive ? C_LIME : C_GREY, 1);
        if (!alive) text(x, y + 10, "Rune's PC", C_GREY, 1);
    }
    if (st->wanted > st->connected) { char w[20]; snprintf(w, sizeof w, "%d waiting", st->wanted - st->connected); text(x, RL_LCD_H - 20, w, C_GREY, 1); }
    if (st->scanning) text(x, RL_LCD_H - 10, (frame & 1) ? "scanning ." : "scanning  ", C_LIME, 1);
    flush();
}
#endif

static void ui_task(void *arg) {
    int frame = 0;
#if RL_LED
    gpio_config_t io = { .pin_bit_mask = 1ULL << RL_LED, .mode = GPIO_MODE_OUTPUT };
    gpio_config(&io);
#endif
#if RL_RGB
    gpio_config_t rio = { .pin_bit_mask = (1ULL << RL_RGB_DI) | (1ULL << RL_RGB_CI), .mode = GPIO_MODE_OUTPUT };
    gpio_config(&rio);
#endif
#if RL_LCD
    lcd_init();
#endif
    for (;;) {
        link_status_t st;
        link_get_status(&st);
        bool alive = host_alive();
#if RL_LCD
        draw(&st, alive, frame);
#endif
#if RL_RGB
        // Pink = pairing; green = boards linked (brighter with more); dim purple = no boards yet.
        if (st.pairing) rgb(255, 20, 90, (frame & 1) ? 8 : 2);
        else if (st.connected) rgb(120, 255, 0, 2 + st.connected);
        else rgb(80, 0, 120, alive ? 2 : 1);
#endif
#if RL_LED
        // Every 3 s: one short blink per board; one long blink with the PC attached but no boards.
        if (frame % 6 == 0) {
            int blinks = st.connected;
            if (blinks == 0 && alive) { gpio_set_level(RL_LED, RL_LED_ON); vTaskDelay(pdMS_TO_TICKS(400)); gpio_set_level(RL_LED, !RL_LED_ON); }
            for (int i = 0; i < blinks && i < 9; i++) {
                gpio_set_level(RL_LED, RL_LED_ON); vTaskDelay(pdMS_TO_TICKS(120));
                gpio_set_level(RL_LED, !RL_LED_ON); vTaskDelay(pdMS_TO_TICKS(180));
            }
        }
#endif
        frame++;
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

void ui_start(void) { xTaskCreate(ui_task, "ui", 4096, NULL, 2, NULL); }
