#include "led_pattern.h"
#include <math.h>

#define FLASH_MS 150            // one flash
#define GAP_MS   150            // between the two flashes of a double, and before the battery flash

static const led_rgb_t OFF    = { 0, 0, 0 };
static const led_rgb_t PINK   = { 255, 20, 110 };
static const led_rgb_t WHITE  = { 255, 255, 255 };
static const led_rgb_t CYAN   = { 0, 220, 255 };
static const led_rgb_t BLUE   = { 20, 40, 255 };
static const led_rgb_t PURPLE = { 150, 0, 255 };
static const led_rgb_t DIMRED = { 90, 0, 0 };
static const led_rgb_t GREEN  = { 0, 255, 0 };
static const led_rgb_t ORANGE = { 255, 80, 0 };
static const led_rgb_t RED    = { 255, 0, 0 };

// A single or double flash starting at time 0 of a window: returns true while lit.
static bool flash(uint32_t t, bool twice) {
    if (t < FLASH_MS) return true;
    if (twice && t >= FLASH_MS + GAP_MS && t < 2 * FLASH_MS + GAP_MS) return true;
    return false;
}
#define WINDOW_MS (2 * FLASH_MS + 2 * GAP_MS)   // room for a double flash and the gap after it

// Breathing: a raised cosine (smooth at both ends), squared so the fade looks even to the eye.
static led_rgb_t breathe(uint32_t t_ms) {
    static const led_rgb_t B_PURPLE = { 150, 0, 255 }, B_GREEN = { 0, 255, 0 };
    led_rgb_t c = (t_ms / LED_BREATH_MS) % 2 ? B_GREEN : B_PURPLE;
    float x = (float)(t_ms % LED_BREATH_MS) / LED_BREATH_MS;
    float k = 0.5f - 0.5f * cosf(2.0f * 3.14159265f * x);
    k *= k;
    return (led_rgb_t){ (uint8_t)(c.r * k + 0.5f), (uint8_t)(c.g * k + 0.5f), (uint8_t)(c.b * k + 0.5f) };
}

led_rgb_t led_pattern(const led_state_t *s, uint32_t t_ms) {
    if (s->breathe) return breathe(t_ms);
    uint32_t t = t_ms % LED_CYCLE_MS;
    if (t < WINDOW_MS) {                                    // status
        led_rgb_t c; bool twice = false;
        switch (s->status) {
        case LED_ST_CORE:        c = CYAN; break;
        case LED_ST_NODE_PAIRED: c = PINK; break;
        case LED_ST_NODE_SEARCH: c = WHITE; twice = true; break;
        case LED_ST_UPLOAD:      c = PURPLE; break;
        case LED_ST_PAUSED:      c = DIMRED; break;
        default:                 c = BLUE; break;
        }
        return flash(t, twice) ? c : OFF;
    }
    t -= WINDOW_MS;
    if (!s->batt_present || t >= WINDOW_MS) return OFF;    // battery, then dark
    led_rgb_t c; bool twice = false;
    if (s->charging)           { c = GREEN; twice = true; }
    else if (s->batt_pct >= 50) c = GREEN;
    else if (s->batt_pct >= 20) c = ORANGE;
    else                       { c = RED; twice = s->batt_pct < 10; }
    return flash(t, twice) ? c : OFF;
}
