// What the single RGB status LED shows, as a pure function of the board's state and the
// time, so the pattern can be tested on a PC (test/test_firmware.c). status_led.c drives it.
//
// Every LED_CYCLE_MS the LED gives a STATUS flash, then (when a battery gauge is fitted) a
// BATTERY flash, then stays dark. Status and battery use separate colours so the two never
// read alike:
//   status:  pink = node paired to a core      double white = node searching for a core
//            cyan = core                       blue = scanning on its own
//            purple = uploading                dim red = scanning paused
//   battery: green >= 50%   orange 20-49%   red < 20%   double red < 10%   double green = charging
//
// Boards built with the "ledbreathe" part (boards.conf; the Biscuit Crumbs, at the user's
// request 2026-11-22) show none of that: the LED breathes, fading in and out over
// LED_BREATH_MS, purple on one breath and green on the next.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define LED_CYCLE_MS 3000
#define LED_BREATH_MS 4000          // one breath: dark -> full -> dark

enum { LED_ST_SOLO, LED_ST_CORE, LED_ST_NODE_PAIRED, LED_ST_NODE_SEARCH, LED_ST_UPLOAD, LED_ST_PAUSED };

typedef struct {
    int status;                 // LED_ST_*
    bool batt_present;          // a fuel gauge answered
    int batt_pct;               // 0..100
    bool charging;
    bool breathe;               // breathing purple/green instead of status flashes
} led_state_t;

typedef struct { uint8_t r, g, b; } led_rgb_t;

// Colour at time t_ms (any running clock), full brightness; the driver scales it down.
led_rgb_t led_pattern(const led_state_t *s, uint32_t t_ms);
