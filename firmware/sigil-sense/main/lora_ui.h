// The LoRa screen's navigation and data: which view is open, what the buttons, keyboard and
// touch do there, and filling ui_lora_t for the renderer. The radio itself is in lora.c.
#pragma once
#include <stdbool.h>
#include "sigil_proto.h"
#include "ui_render.h"

void lora_ui_init(bool (*fix)(sigil_gps_t *out));
void lora_ui_fill(ui_lora_t *u);
// Buttons while the LoRa screen is shown (BTN_* from display.h). Returns false for the ones
// it leaves to the caller: left/right on the hub change screens.
bool lora_ui_button(int btn);
// A key from the keyboard. Returns true if the LoRa screen used it (typing in a chat).
bool lora_ui_key(int ch);
// A tap; returns false if the caller should treat it as usual (screen edges on the hub).
bool lora_ui_touch(int x, int y);
// The LoRa screen was left: close a chat or the spectrum so the survey carries on.
void lora_ui_leave(void);
