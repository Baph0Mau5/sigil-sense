// One addressable RGB status LED (WS2812-type, boards.conf periph "led=<gpio>").
// Shows the pattern described in led_pattern.h. Compiles to a stub on boards without one.
#pragma once
#include "led_pattern.h"

// Called from the LED task about 20 times a second to learn what to show.
typedef void (*status_led_state_fn)(led_state_t *out);
void status_led_start(status_led_state_fn fn);
