// Pin maps for the boards Rune Link runs on. Sources: LilyGO T-Dongle-C5 readme and schematic
// (as recovered in sigil-sense HARDWARE.md), LilyGO T-Dongle-S3 docs/en/t-dongle-s3 and its
// TFT_eSPI example, Seeed's XIAO ESP32-C5 and XIAO ESP32-S3 wiki pin tables.
#pragma once
#include "sdkconfig.h"

// RL_LCD: 1 = 0.96" ST7735 160x80 on SPI. RL_RGB: 1 = one APA102 LED. RL_LED: plain user LED.
#if defined(CONFIG_RUNE_LINK_BOARD_TDONGLE_C5)
#define RL_BOARD      "lilygo-t-dongle-c5"
#define RL_LCD        1
#define RL_LCD_SCLK   6
#define RL_LCD_MOSI   2
#define RL_LCD_CS     10
#define RL_LCD_DC     3
#define RL_LCD_RST    1
#define RL_LCD_BL     0
#define RL_LCD_BL_ON  0          // backlight is active-low
#define RL_RGB        1
#define RL_RGB_DI     5
#define RL_RGB_CI     4
#define RL_BUTTON     28         // BOOT
#elif defined(CONFIG_RUNE_LINK_BOARD_TDONGLE_S3)
#define RL_BOARD      "lilygo-t-dongle-s3"
#define RL_LCD        1
#define RL_LCD_SCLK   5
#define RL_LCD_MOSI   3
#define RL_LCD_CS     4
#define RL_LCD_DC     2
#define RL_LCD_RST    1
#define RL_LCD_BL     38
#define RL_LCD_BL_ON  0          // LilyGO's example lights it by writing 0
#define RL_RGB        1
#define RL_RGB_DI     40
#define RL_RGB_CI     39
#define RL_BUTTON     0          // BOOT
#elif defined(CONFIG_RUNE_LINK_BOARD_XIAO_C5)
#define RL_BOARD      "xiao-esp32c5"
#define RL_LED        27         // yellow user LED (polarity not documented: see RL_LED_ON)
#define RL_LED_ON     0
#define RL_BUTTON     28         // BOOT
#elif defined(CONFIG_RUNE_LINK_BOARD_XIAO_S3)
#define RL_BOARD      "xiao-esp32s3"
#define RL_LED        21         // user LED, active-low (Seeed wiki)
#define RL_LED_ON     0
#define RL_BUTTON     0          // BOOT
#else
#error "Pick a board: idf.py menuconfig > Rune Link > Board, or build.sh <board>"
#endif

#ifndef RL_LCD
#define RL_LCD 0
#endif
#ifndef RL_RGB
#define RL_RGB 0
#endif
// ST7735 0.96" 80x160 (GREENTAB160x80), landscape: same settings sigil-sense uses on the
// T-Dongle C5 (MADCTL MX|MV|BGR, RAM offset 1/26, colour inversion on).
#define RL_LCD_W        160
#define RL_LCD_H        80
#define RL_LCD_XOFF     1
#define RL_LCD_YOFF     26
#define RL_LCD_MADCTL   0xA8
#define RL_LCD_INVERT   1
