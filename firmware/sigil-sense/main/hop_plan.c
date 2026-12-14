#include "hop_plan.h"
#include <string.h>

typedef struct { double pos; uint8_t ch; } slot_t;

static void sort_slots(slot_t *s, int n) {   // insertion sort: lists are tiny
    for (int i = 1; i < n; i++) {
        slot_t k = s[i]; int j = i - 1;
        while (j >= 0 && s[j].pos > k.pos) { s[j + 1] = s[j]; j--; }
        s[j + 1] = k;
    }
}

int hop_merge(const uint8_t *a, int na, const uint8_t *b, int nb, uint8_t *out, int cap) {
    slot_t s[HOP_MAX];
    int n = 0;
    for (int i = 0; i < na && n < HOP_MAX; i++) s[n++] = (slot_t){ (i + 0.5) / na, a[i] };
    for (int i = 0; i < nb && n < HOP_MAX; i++) s[n++] = (slot_t){ (i + 0.5) / nb + 1e-6, b[i] };
    sort_slots(s, n);
    if (n > cap) n = cap;
    for (int i = 0; i < n; i++) out[i] = s[i].ch;
    return n;
}

static bool social(uint8_t ch) { return ch == 1 || ch == 6 || ch == 11; }

int hop_build_cycle(const uint8_t *chans, int n, bool weight_social, uint8_t *out, int cap) {
    if (n <= 0) return 0;
    if (n > HOP_MAX) n = HOP_MAX;
    slot_t s[HOP_MAX];
    int m = 0;
    for (int i = 0; i < n; i++) s[m++] = (slot_t){ (double)i, chans[i] };
    if (weight_social && n > 3) {
        for (int i = 0; i < n && m < HOP_MAX; i++) {
            if (!social(chans[i])) continue;
            double p = i + n / 2.0;                   // half a cycle later
            if (p >= n) p -= n;
            s[m++] = (slot_t){ p + 0.5, chans[i] };   // between two base slots
        }
    }
    sort_slots(s, m);
    // Never the same channel twice in a row (possible with very short lists): nudge forward.
    for (int i = 1; i < m; i++) {
        if (s[i].ch != s[i - 1].ch) continue;
        for (int j = i + 1; j < m; j++) {
            if (s[j].ch != s[i - 1].ch) { slot_t t = s[i]; s[i] = s[j]; s[j] = t; break; }
        }
    }
    if (m > cap) m = cap;
    for (int i = 0; i < m; i++) out[i] = s[i].ch;
    return m;
}

int hop_dwell_ms(int cycle_len, bool have_speed, double speed_mps) {
    if (cycle_len <= 0 || !have_speed || speed_mps < HOP_MOVING_MPS) return HOP_PARK_MS;
    int d = HOP_CYCLE_MS / cycle_len;
    if (d < HOP_MIN_MS) d = HOP_MIN_MS;
    if (d > HOP_PARK_MS) d = HOP_PARK_MS;
    return d;
}
