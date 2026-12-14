// Board peripherals on the shared SPI bus: ST7735 128x128 or 80x160, or ILI9341 240x320 panel, the
// status screen task, the five-way switch and an XPT2046 resistive touch panel. Everything compiles to stubs on boards without the hardware.
#pragma once
#include "ui_render.h"

enum { BTN_LEFT, BTN_CENTER, BTN_UP, BTN_RIGHT, BTN_DOWN, BTN_COUNT };
// One-button boards send these instead: tap, hold, long hold, double tap.
enum { BTN_NEXT = BTN_COUNT, BTN_SELECT, BTN_SCREEN, BTN_BACK };

// Fills *s with the current state; called from the display task before each redraw.
typedef void (*display_stats_fn)(ui_stats_t *s);
// Called from the display task when a button is pressed.
typedef void (*display_button_fn)(int btn);

// Sets up the SPI bus shared by the display and the SD card. Safe to call when the board
// has neither (returns false). Call before storage_start() and display_start().
bool board_spi_init(void);

// Switches on board peripheral power where one pin controls it (T-Deck); a no-op elsewhere.
// Call first thing at boot, before the I2C and SPI buses start.
void board_power_on(void);

// Called from the display task when a touch screen is tapped. x,y are in UI coordinates
// (0..UI_W-1, 0..UI_H-1); rawx,rawy are the controller's unscaled readings, for calibration.
typedef void (*display_touch_fn)(int x, int y, int rawx, int rawy);

// Starts the panel, the refresh task and button/touch polling. Returns false if no display.
bool display_start(display_stats_fn stats, display_button_fn button, display_touch_fn touch);

// Keyboard boards: every key goes to fn first; if it returns false the key drives the
// menus as usual (W A S D, Enter, Backspace).
typedef bool (*display_key_fn)(int ch);
void display_set_key_fn(display_key_fn fn);
