#include "status_led.h"

#ifndef SIGIL_LED_PIN
void status_led_start(status_led_state_fn fn) { (void)fn; }
#else

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "esp_timer.h"

// WS2812 timing at a 10 MHz RMT clock (0.1 us per tick): a 0 bit is 0.3 us high / 0.9 us
// low, a 1 bit 0.9 us high / 0.3 us low; >50 us low latches the colour.
#define RMT_HZ 10000000
#define BRIGHT 24                    // of 255: plenty to read indoors, gentle on the battery
#define BRIGHT_BREATHE 64            // breathing needs more range, or the fade shows its steps
#ifndef SIGIL_LED_COUNT
#define SIGIL_LED_COUNT 1            // LEDs chained on the pin; every one shows the same colour
#endif

static const char *TAG = "status_led";
static rmt_channel_handle_t s_chan;
static rmt_encoder_handle_t s_enc;
static status_led_state_fn s_fn;

static void show(led_rgb_t c, int bright) {
    static uint8_t grb[3 * SIGIL_LED_COUNT];
    for (int i = 0; i < SIGIL_LED_COUNT; i++) {
        grb[3 * i] = (uint8_t)(c.g * bright / 255);
        grb[3 * i + 1] = (uint8_t)(c.r * bright / 255);
        grb[3 * i + 2] = (uint8_t)(c.b * bright / 255);
    }
    rmt_transmit_config_t tc = { .loop_count = 0 };
    if (rmt_transmit(s_chan, s_enc, grb, sizeof grb, &tc) == ESP_OK) rmt_tx_wait_all_done(s_chan, 20);
}

static void led_task(void *arg) {
    (void)arg;
    led_rgb_t last = { 1, 2, 3 };                    // forces the first write
    for (;;) {
        led_state_t st = { 0 };
        s_fn(&st);
        led_rgb_t c = led_pattern(&st, (uint32_t)(esp_timer_get_time() / 1000));
        if (c.r != last.r || c.g != last.g || c.b != last.b) { show(c, st.breathe ? BRIGHT_BREATHE : BRIGHT); last = c; }
        vTaskDelay(pdMS_TO_TICKS(st.breathe ? 20 : 50));   // 50 steps a second keeps a fade smooth
    }
}

void status_led_start(status_led_state_fn fn) {
    s_fn = fn;
    rmt_tx_channel_config_t cc = { .gpio_num = SIGIL_LED_PIN, .clk_src = RMT_CLK_SRC_DEFAULT,
                                   .resolution_hz = RMT_HZ, .mem_block_symbols = 48, .trans_queue_depth = 2 };
    if (rmt_new_tx_channel(&cc, &s_chan) != ESP_OK) { ESP_LOGW(TAG, "RMT channel on GPIO %d failed", SIGIL_LED_PIN); return; }
    rmt_bytes_encoder_config_t ec = {
        .bit0 = { .level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9 },
        .bit1 = { .level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3 },
        .flags.msb_first = 1,
    };
    if (rmt_new_bytes_encoder(&ec, &s_enc) != ESP_OK || rmt_enable(s_chan) != ESP_OK) {
        ESP_LOGW(TAG, "LED encoder setup failed"); return;
    }
    show((led_rgb_t){ 0, 0, 0 }, BRIGHT);
    xTaskCreate(led_task, "status_led", 2560, NULL, 1, NULL);
}
#endif
