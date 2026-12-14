// PCA9555 / TCA9535 16-bit I2C I/O expander that switches a board's power rails and holds its
// resets (boards.conf periph "pca9555=<addr>,pcahi=<pins>,pcalo=<pins>"). Seeed Wio Tracker L2:
// GNSS, SD card, screen and battery-ADC rails, GNSS and screen resets, audio amp, USB OTG.
#pragma once
#include <stdbool.h>

// Drives the pins listed in pcahi high and those in pcalo low, as outputs. The lows are applied
// 20 ms after the highs, so an active-high reset (the L2's GNSS reset) is held, then released.
// Leaves every other pin an input. Returns false when the expander does not answer.
// Without an expander on the board this does nothing and returns true.
bool board_expander_on(void);

// Sets one expander output (pins 0..15). False if there is no expander or the write failed.
bool board_expander_set(int pin, bool high);
