#pragma once
// Wi-Fi channel hop plan (pure, host-testable).
//
// Access points beacon every ~102 ms, so ~110 ms on a channel catches one beacon from each AP and
// 250 ms catches two. Parked, the board takes the thorough 250 ms. Moving, what matters is how soon
// it comes back to each channel: a full pass is kept to ~2.5 s (at 50 km/h that is ~35 m between
// visits, inside an AP's range) by shortening the dwell, never below one beacon interval.
// 2.4 GHz channels 1, 6 and 11 hold most networks, so a pass visits them twice, half a pass apart.
#include <stdint.h>
#include <stdbool.h>

#define HOP_MAX          48     // longest cycle (13 + 9 + 3 extra, with room for long manual lists)
#define HOP_PARK_MS      250    // dwell when parked or without a GPS speed
#define HOP_MIN_MS       110    // never below one beacon interval (+ switch time)
#define HOP_CYCLE_MS     2500   // target time for one full pass while moving
#define HOP_MOVING_MPS   1.5    // faster than this (~5 km/h) counts as moving

// Interleave two channel lists evenly by position (e.g. 2.4 and 5 GHz). Returns the count.
int hop_merge(const uint8_t *a, int na, const uint8_t *b, int nb, uint8_t *out, int cap);
// One hop cycle from a channel list. With weight_social, 1/6/11 (if present and the list has more
// than 3 channels) get a second visit placed half a cycle after the first. Returns the count.
int hop_build_cycle(const uint8_t *chans, int n, bool weight_social, uint8_t *out, int cap);
// Dwell for a cycle of cycle_len channels at the given speed (have_speed false = parked rule).
int hop_dwell_ms(int cycle_len, bool have_speed, double speed_mps);
