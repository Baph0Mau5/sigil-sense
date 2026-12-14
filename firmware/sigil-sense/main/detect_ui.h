// The Detect screen's navigation and data: the list of detections, one detection's details,
// and hunt mode (a live signal gauge for walking to a device). See detect.h.
#pragma once
#include <stdbool.h>
#include "sigil_proto.h"
#include "ui_render.h"

void detect_ui_init(bool (*fix)(sigil_gps_t *out));
void detect_ui_fill(ui_det_t *u);
bool detect_ui_button(int btn);       // false: the caller handles it (left/right on the list)
bool detect_ui_touch(int x, int y);   // false: the caller handles it (screen edges on the list)
void detect_ui_leave(void);           // the screen was left: stop hunting
bool detect_ui_move(bool up);         // three-button boards: one row up/down; false past either end of the list
void detect_ui_land(bool last);       // three-button boards: arriving on the screen, highlight the last or first row
