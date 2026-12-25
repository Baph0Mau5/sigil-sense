// One-button decoding (tap / double tap / hold / long hold), shared by the colour panels
// (display.c) and the OLED (display_oled.c). Include once, after defining
// static void btn_send(int ev), with SIGIL_BTN_ONE set; needs driver/gpio.h and FreeRTOS.
#pragma once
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
