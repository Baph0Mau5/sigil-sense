// Sub-GHz survey: hop the common sub-GHz channels on the BFFB's CC1101 (the Flipper's own CC1101
// if no external one answers), decode with the firmware's protocol list, and log each find with the
// Sigil board's GPS fix to /ext/apps_data/sigil/subghz_<date>.csv and over the Bluetooth bridge.
//
// Dual (band 3): both radios at once, the board's CC1101 on the 433 band and the Flipper's own on
// the 900 band, each with its own receiver, worker and hop loop (the second on its own thread).
// The two drivers use separate SPI buses, timers (TIM2 internal, TIM17 external) and DMA channels.
// Finds from both go to one log, one repeat list and one set of counts, under log_mtx.
// Memory is what limits Dual: each radio's worker takes ~19 KB, so each radio gets its own decoder
// list without RAW/BinRAW/POCSAG and, in Dual, only its band's protocols. Measured on a Flipper with
// Rune connected over Bluetooth: ~6 KB + 1.5 KB of decoders, ~23 KB heap left with both running.
// If a Dual setup would leave less than DUAL_MIN_FREE, it runs the board's CC1101 alone instead.
//
// Receive only. Nothing replayable is kept: remotes and key fobs are logged by protocol plus a hash
// or serial number, never their key; pager (POCSAG) messages and raw captures are ignored.
#include "sigil.h"
#include <lib/subghz/receiver.h>
#include <lib/subghz/subghz_worker.h>
#include <lib/subghz/devices/devices.h>
#include <lib/subghz/devices/cc1101_int/cc1101_int_interconnect.h>
#include <lib/subghz/subghz_protocol_registry.h>
#include <storage/storage.h>
#include <furi_hal_region.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>

#define TAG          "SigilSubGhz"
// Setup-step trace (CLI "log debug"): each radio's begin/reset and its first tune, step by step.
// Used to find where Dual hung; add a furi_delay_ms(30) after each line if it is needed again, so
// the line reaches the CLI before a hang stops USB.
#define DBG(...) FURI_LOG_D(TAG, __VA_ARGS__)
#define EXT_NAME     "cc1101_ext"
#define DIR_PATH     EXT_PATH("apps_data/sigil")
#define RADIO_STACK  (4 * 1024) // hop loops use ~1 KB; was 6 KB
// Dual needs this much heap left once both radios' decoders and workers exist, before the second
// hop thread (RADIO_STACK) starts. A Bluetooth link that connects later takes ~8.5 KB of it.
#define DUAL_MIN_FREE (20 * 1024)
// Hop timing. Sub-GHz devices send short bursts with long gaps (TPMS ~1 s of repeated packets every
// 15-60 s while moving, weather stations every 30-60 s, remotes on a press), so the hop is short to
// keep coming back to every channel quickly, and a channel is HELD once its signal rises above that
// channel's own noise floor, long enough to take in the repeated packets a decoder needs.
#define DWELL_MS     150 // per step when quiet
#define HOLD_MS      2000 // per step once something is transmitting
#define HOLD_DB      10.0f // "transmitting" = this far above the step's noise floor
#define POLL_MS      20
#define ACTIVITY_DBM -60.0f // peaks above this go into the signal map (noise floor is ~ -70)
#define ACTIVITY_GAP 10000 // at most one activity row per channel per 10 s
#define SEEN_MAX     96
#define REPEAT_M     50.0f
#define MHZ(hz)      (unsigned long)((hz) / 1000000), (unsigned long)((hz) / 1000 % 1000) // log a device again once we are this far from where it was logged

typedef struct {
    uint32_t hz;
    FuriHalSubGhzPreset preset;
    const char* mod;
} Step;

// Band 0 = the 433 MHz CC1101 path, 1 = the 900 MHz path, 2 = both lists.
// Low band, busiest first: 433.92 (EU TPMS, weather, remotes) and 315 (US TPMS, car and garage
// remotes) in both modulations, then 345 AM (Honeywell 5800 door/window/alarm sensors, US).
static const Step STEPS_LOW[] = {
    {433920000, FuriHalSubGhzPresetOok650Async, "AM"},
    {315000000, FuriHalSubGhzPresetOok650Async, "AM"},
    {433920000, FuriHalSubGhzPreset2FSKDev476Async, "FM"},
    {315000000, FuriHalSubGhzPreset2FSKDev476Async, "FM"},
    {345000000, FuriHalSubGhzPresetOok650Async, "AM"},
};
// High band: only what the Flipper's region uses (915 in the Americas, 868.35 in Europe), see
// high_allowed(); if the region says neither, all four.
static const Step STEPS_HIGH[] = {
    {915000000, FuriHalSubGhzPresetOok650Async, "AM"},
    {915000000, FuriHalSubGhzPreset2FSKDev476Async, "FM"},
    {868350000, FuriHalSubGhzPresetOok650Async, "AM"},
    {868350000, FuriHalSubGhzPreset2FSKDev476Async, "FM"},
};
#define N_LOW  COUNT_OF(STEPS_LOW)
#define N_HIGH COUNT_OF(STEPS_HIGH)
#define N_STEP (N_LOW + N_HIGH)
static const char* BAND_NAME[] = {"433 band", "900 band", "all bands", "dual EXT+INT"};
#define BAND_DUAL 3

typedef struct {
    char proto[24];
    char kind[10];
    char id[24];
    char info[64];
    uint32_t key; // dedup key: proto + id
    float rssi;
    uint32_t hz;
    const char* mod;
    bool ext; // heard on the board's CC1101
} Find;

// One CC1101 and everything that drives it.
typedef struct {
    SubGhzScan* s;
    const SubGhzDevice* dev;
    // Its own decoder list (environment + registry), cut to this radio's band in dual.
    SubGhzEnvironment* env;
    SubGhzProtocolRegistry* reg;
    const SubGhzProtocol** reg_items;
    bool ext;
    int band; // dual: the band this radio keeps (0 or 1); single: -1, follow s->band
    SubGhzReceiver* rx;
    SubGhzWorker* worker;
    FuriThread* thread; // the second radio's hop loop (dual only)
    uint32_t hz;
    const char* mod;
    float rssi;
    FuriHalSubGhzPreset preset_cur;
    bool use[N_STEP];
    float floor_db[N_STEP]; // per-step noise floor (slow average of quiet samples)
    bool traced; // first tune traced step by step
} Radio;

struct SubGhzScan {
    App* app;
    FuriThread* thread;
    volatile bool run;
    volatile int band; // 0 = 433, 1 = 900, 2 = all (one radio), 3 = dual
    FuriMessageQueue* finds;

    Radio radio[2];
    int nradio;

    FuriMutex* mtx; // guards the status fields below and the radios' hz/mod/rssi
    uint32_t n_find, n_logged, n_nofix, n_tpms, n_wx, n_rmt, n_sensor;
    char last[52];
    char err[40];
    char note[40]; // not an error: e.g. dual asked for, but only one radio answered

    FuriMutex* log_mtx; // the log file, the repeat list and write_row's buffers (both radios)

    struct {
        uint32_t key;
        float lat, lon;
    } seen[SEEN_MAX];
    int nseen, seen_next;
    uint32_t activity_at[N_STEP];

    Storage* storage;
    File* file;
    bool file_open;
};

static uint32_t djb2(const char* a, const char* b) {
    uint32_t h = 5381;
    for(; *a; a++) h = h * 33 + (uint8_t)*a;
    h = h * 33 + '|';
    for(; *b; b++) h = h * 33 + (uint8_t)*b;
    return h;
}

// Copy the token after the first of "Id:", "ID:", "Sn:", "Serial:" in s (decoder text).
static bool field_after(const char* s, char* out, size_t cap) {
    static const char* keys[] = {"Id:", "ID:", "Sn:", "Serial:", "Sn "};
    for(size_t k = 0; k < COUNT_OF(keys); k++) {
        const char* p = strstr(s, keys[k]);
        if(!p) continue;
        p += strlen(keys[k]);
        while(*p == ' ') p++;
        size_t n = 0;
        while(*p && *p != ' ' && *p != '\r' && *p != '\n' && n + 1 < cap) out[n++] = *p++;
        out[n] = 0;
        if(n) return true;
    }
    return false;
}

// Sensor text without the first line (the protocol name), on one line, CSV- and JSON-safe.
static void flatten(const char* s, char* out, size_t cap) {
    const char* p = strchr(s, '\n');
    p = p ? p + 1 : s;
    size_t n = 0;
    bool space = false;
    for(; *p && n + 1 < cap; p++) {
        char ch = *p;
        if(ch == '\r' || ch == '\n' || ch == '\t' || ch == ' ') {
            space = n > 0;
            continue;
        }
        if(ch == ',' ) ch = ';';
        if(ch == '"' || ch == '\\') ch = '\'';
        if(space) {
            if(n + 2 >= cap) break;
            out[n++] = ' ';
        }
        space = false;
        out[n++] = ch;
    }
    out[n] = 0;
}

static void rx_cb(SubGhzReceiver* r, SubGhzProtocolDecoderBase* d, void* ctx) {
    Radio* rd = ctx;
    SubGhzScan* s = rd->s;
    const SubGhzProtocol* p = d->protocol;
    if(p->type == SubGhzProtocolTypeRAW || p->type == SubGhzProtocolTypeBinRAW ||
       !strcmp(p->name, "POCSAG")) {
        subghz_receiver_reset(r);
        return;
    }
    Find f;
    memset(&f, 0, sizeof f);
    strlcpy(f.proto, p->name, sizeof f.proto);
    bool sensor = false;
    if(p->filter & SubGhzProtocolFilter_TPMS) strlcpy(f.kind, "tpms", sizeof f.kind), sensor = true;
    else if(p->filter & SubGhzProtocolFilter_Weather) strlcpy(f.kind, "weather", sizeof f.kind), sensor = true;
    else if(p->filter & (SubGhzProtocolFilter_Sensors | SubGhzProtocolFilter_Alarms))
        strlcpy(f.kind, "sensor", sizeof f.kind), sensor = true;
    else if(p->type == SubGhzProtocolTypeDynamic) strlcpy(f.kind, "fob", sizeof f.kind);
    else strlcpy(f.kind, "remote", sizeof f.kind);

    FuriString* str = furi_string_alloc();
    subghz_protocol_decoder_base_get_string(d, str);
    const char* text = furi_string_get_cstr(str);
    if(sensor) {
        field_after(text, f.id, sizeof f.id);
        flatten(text, f.info, sizeof f.info);
    } else if(p->type == SubGhzProtocolTypeDynamic) {
        // Rolling-code fob: the serial number is fixed per fob; the key itself is never kept.
        field_after(text, f.id, sizeof f.id);
    }
    furi_string_free(str);
    // Fixed-code remotes: their code is the secret, so only a hash of it identifies the remote.
    if(!f.id[0] && p->type != SubGhzProtocolTypeDynamic)
        snprintf(f.id, sizeof f.id, "h%08lX", (unsigned long)subghz_protocol_decoder_base_get_hash_data_long(d));
    f.key = djb2(f.proto, f.id);
    f.rssi = subghz_devices_get_rssi(rd->dev);
    f.hz = rd->hz;
    f.mod = rd->mod;
    f.ext = rd->ext;
    furi_message_queue_put(s->finds, &f, 0);
    subghz_receiver_reset(r);
}

// ---------- logging ----------
static void open_log(SubGhzScan* s) {
    if(s->file_open) return;
    storage_simply_mkdir(s->storage, DIR_PATH);
    DateTime dt;
    furi_hal_rtc_get_datetime(&dt);
    char path[96];
    snprintf(
        path,
        sizeof path,
        DIR_PATH "/subghz_%04u-%02u-%02u_%02u-%02u-%02u.csv",
        dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second);
    if(storage_file_open(s->file, path, FSAM_WRITE, FSOM_CREATE_ALWAYS)) {
        const char* head = "time_local,lat,lon,alt_m,kind,protocol,id,mhz,mod,rssi,info,radio\n";
        storage_file_write(s->file, head, strlen(head));
        s->file_open = true;
    } else {
        furi_mutex_acquire(s->mtx, FuriWaitForever);
        strlcpy(s->err, "Can't write to SD card", sizeof s->err);
        furi_mutex_release(s->mtx);
    }
}

static void write_row(SubGhzScan* s, const Find* f, float lat, float lon, float alt) {
    open_log(s);
    DateTime dt;
    furi_hal_rtc_get_datetime(&dt);
    static char line[256]; // only the scan thread writes rows; keep big buffers off its stack
    int n = snprintf(
        line,
        sizeof line,
        "%04u-%02u-%02u %02u:%02u:%02u,%.6f,%.6f,%.1f,%s,%s,%s,%lu.%03lu,%s,%.0f,%s,%s\n",
        dt.year, dt.month, dt.day, dt.hour, dt.minute, dt.second,
        (double)lat, (double)lon, (double)alt,
        f->kind, f->proto, f->id, MHZ(f->hz), f->mod, (double)f->rssi, f->info, f->ext ? "ext" : "int");
    if(s->file_open && n > 0) {
        storage_file_write(s->file, line, (size_t)n);
        storage_file_sync(s->file);
    }
    static char js[300];
    snprintf(
        js,
        sizeof js,
        "{\"t\":\"subghz\",\"kind\":\"%s\",\"proto\":\"%s\",\"id\":\"%s\",\"mhz\":%lu.%03lu,\"mod\":\"%s\",\"rssi\":%.0f,\"lat\":%.6f,\"lon\":%.6f,\"alt\":%.1f,\"info\":\"%s\",\"radio\":\"%s\"}",
        f->kind, f->proto, f->id, MHZ(f->hz), f->mod, (double)f->rssi,
        (double)lat, (double)lon, (double)alt, f->info, f->ext ? "ext" : "int");
    host_send(s->app, js);
}

static float dist_m(float lat1, float lon1, float lat2, float lon2) {
    const float k = 0.01745329f;
    float x = (lon2 - lon1) * k * cosf((lat1 + lat2) * 0.5f * k);
    float y = (lat2 - lat1) * k;
    return sqrtf(x * x + y * y) * 6371000.0f;
}

static void handle_find(SubGhzScan* s, const Find* f) {
    float lat, lon, alt;
    bool fix = app_fix(s->app, &lat, &lon, &alt);
    furi_mutex_acquire(s->mtx, FuriWaitForever);
    s->n_find++;
    if(!strcmp(f->kind, "tpms")) s->n_tpms++;
    else if(!strcmp(f->kind, "weather")) s->n_wx++;
    else if(!strcmp(f->kind, "sensor")) s->n_sensor++;
    else s->n_rmt++;
    snprintf(s->last, sizeof s->last, "%s %s", f->proto, f->id);
    if(!fix) s->n_nofix++;
    furi_mutex_release(s->mtx);
    if(!fix) return; // like the boards: rows need a position

    // Repeat rule: once per device, again only after moving REPEAT_M away from where it was logged.
    for(int i = 0; i < s->nseen; i++) {
        if(s->seen[i].key != f->key) continue;
        if(dist_m(s->seen[i].lat, s->seen[i].lon, lat, lon) < REPEAT_M) return;
        s->seen[i].lat = lat;
        s->seen[i].lon = lon;
        goto log;
    }
    {
        int i = s->nseen < SEEN_MAX ? s->nseen++ : (s->seen_next++ % SEEN_MAX);
        s->seen[i].key = f->key;
        s->seen[i].lat = lat;
        s->seen[i].lon = lon;
    }
log:
    write_row(s, f, lat, lon, alt);
    furi_mutex_acquire(s->mtx, FuriWaitForever);
    s->n_logged++;
    furi_mutex_release(s->mtx);
}

static void log_activity(SubGhzScan* s, int idx, const Step* st, float peak, bool ext) {
    uint32_t now = furi_get_tick();
    if(idx < (int)N_STEP && s->activity_at[idx] && now - s->activity_at[idx] < ACTIVITY_GAP) return;
    float lat, lon, alt;
    if(!app_fix(s->app, &lat, &lon, &alt)) return;
    if(idx < (int)N_STEP) s->activity_at[idx] = now;
    Find f;
    memset(&f, 0, sizeof f);
    strlcpy(f.kind, "activity", sizeof f.kind);
    f.hz = st->hz;
    f.mod = st->mod;
    f.rssi = peak;
    f.ext = ext;
    write_row(s, &f, lat, lon, alt);
}

// ---------- radio ----------
static void tune(Radio* r, const Step* st) {
    const bool tr = !r->traced;
    const char* nm = r->ext ? "ext" : "int";
    if(subghz_worker_is_running(r->worker)) {
        subghz_worker_stop(r->worker);
        subghz_devices_stop_async_rx(r->dev);
    }
    if(tr) DBG("tune %s: idle", nm);
    subghz_devices_idle(r->dev);
    // Reloading the preset rewrites every CC1101 register; skip it when only the frequency changes.
    if(st->preset != r->preset_cur) {
        if(tr) DBG("tune %s: preset", nm);
        subghz_devices_load_preset(r->dev, st->preset, NULL);
        r->preset_cur = st->preset;
    }
    if(tr) DBG("tune %s: freq %lu", nm, (unsigned long)st->hz);
    uint32_t hz = subghz_devices_set_frequency(r->dev, st->hz);
    furi_mutex_acquire(r->s->mtx, FuriWaitForever);
    r->hz = hz;
    r->mod = st->mod;
    furi_mutex_release(r->s->mtx);
    if(tr) DBG("tune %s: flush + rx", nm);
    subghz_devices_flush_rx(r->dev);
    subghz_devices_set_rx(r->dev);
    subghz_receiver_reset(r->rx);
    if(tr) DBG("tune %s: async rx", nm);
    subghz_devices_start_async_rx(r->dev, subghz_worker_rx_callback, r->worker);
    if(tr) DBG("tune %s: worker", nm);
    subghz_worker_start(r->worker);
    if(tr) DBG("tune %s: receiving", nm);
    r->traced = true;
}

// Finds from either radio: one at a time through the shared log and repeat list.
static void drain_finds(SubGhzScan* s) {
    Find f;
    while(furi_message_queue_get(s->finds, &f, 0) == FuriStatusOk) {
        furi_mutex_acquire(s->log_mtx, FuriWaitForever);
        handle_find(s, &f);
        furi_mutex_release(s->log_mtx);
    }
}

// The decoders a radio needs. Everything decodable except what rx_cb drops anyway (RAW, BinRAW,
// POCSAG): BinRAW's decoder alone has big buffers. In dual each radio also keeps only its band's
// protocols, by the band flags each protocol declares (315/433 for the board's, 868 for the
// Flipper's on 868/915): two full lists did not fit beside a Bluetooth link.
static bool want_protocol(const SubGhzProtocol* p, int band) {
    if(!(p->flag & SubGhzProtocolFlag_Decodable)) return false;
    if(p->type == SubGhzProtocolTypeRAW || p->type == SubGhzProtocolTypeBinRAW) return false;
    if(!strcmp(p->name, "POCSAG")) return false;
    if(band == 0) return p->flag & (SubGhzProtocolFlag_315 | SubGhzProtocolFlag_433);
    if(band == 1) return p->flag & SubGhzProtocolFlag_868;
    return true;
}

// Software half of a radio: decoder list, receiver, worker. No hardware is touched.
static bool radio_alloc(Radio* r) {
    SubGhzScan* s = r->s;
    const SubGhzProtocolRegistry* all = &subghz_protocol_registry;
    r->reg_items = malloc(sizeof(*r->reg_items) * all->size);
    size_t n = 0;
    for(size_t i = 0; i < all->size; i++)
        if(want_protocol(all->items[i], r->band)) r->reg_items[n++] = all->items[i];
    const SubGhzProtocolRegistry reg = {.items = r->reg_items, .size = n};
    r->reg = malloc(sizeof(SubGhzProtocolRegistry));
    memcpy(r->reg, &reg, sizeof reg);
    r->env = subghz_environment_alloc();
    subghz_environment_set_protocol_registry(r->env, r->reg);
    size_t h0 = memmgr_get_free_heap();
    r->rx = subghz_receiver_alloc_init(r->env);
    subghz_receiver_set_filter(r->rx, SubGhzProtocolFlag_Decodable);
    subghz_receiver_set_rx_callback(r->rx, rx_cb, r);
    size_t h1 = memmgr_get_free_heap();
    r->worker = subghz_worker_alloc();
    subghz_worker_set_overrun_callback(r->worker, (SubGhzWorkerOverrunCallback)subghz_receiver_reset);
    subghz_worker_set_pair_callback(r->worker, (SubGhzWorkerPairCallback)subghz_receiver_decode);
    subghz_worker_set_context(r->worker, r->rx);
    FURI_LOG_I(
        TAG, "radio %s: %u of %u protocols, receiver %u B, worker %u B, heap %lu", r->ext ? "ext" : "int",
        (unsigned)n, (unsigned)all->size, (unsigned)(h0 - h1), (unsigned)(h1 - memmgr_get_free_heap()),
        (unsigned long)memmgr_get_free_heap());
    UNUSED(s);
    return true;
}

static void radio_free(Radio* r) {
    if(r->worker) subghz_worker_free(r->worker);
    if(r->rx) subghz_receiver_free(r->rx);
    if(r->env) subghz_environment_free(r->env);
    free(r->reg);
    free(r->reg_items);
    r->worker = NULL;
    r->rx = NULL;
    r->env = NULL;
    r->reg = NULL;
    r->reg_items = NULL;
}

// Hardware half: take the CC1101 and see which steps it can use here.
static void radio_begin(Radio* r) {
    const char* nm = r->ext ? "ext" : "int";
    DBG("setup %s: begin", nm);
    subghz_devices_begin(r->dev);
    DBG("setup %s: reset", nm);
    subghz_devices_reset(r->dev);
    r->rssi = -130.0f;
    r->hz = 0;
    r->mod = NULL;
    r->preset_cur = FuriHalSubGhzPresetIDLE;

    // Which steps this region uses (the CC1101 can hear the others, nobody here transmits on them).
    bool any_high = false;
    for(size_t i = 0; i < N_STEP; i++) {
        const Step* st = i < N_LOW ? &STEPS_LOW[i] : &STEPS_HIGH[i - N_LOW];
        r->use[i] = subghz_devices_is_frequency_valid(r->dev, st->hz);
        if(i >= N_LOW && r->use[i]) {
            r->use[i] = furi_hal_region_is_frequency_allowed(st->hz);
            any_high |= r->use[i];
        }
        r->floor_db[i] = -100.0f;
    }
    if(!any_high)
        for(size_t i = N_LOW; i < N_STEP; i++) r->use[i] = subghz_devices_is_frequency_valid(r->dev, STEPS_HIGH[i - N_LOW].hz);
    r->traced = false;
    DBG("setup %s: done", nm);
}

static void radio_end(Radio* r) {
    if(subghz_worker_is_running(r->worker)) {
        subghz_worker_stop(r->worker);
        subghz_devices_stop_async_rx(r->dev);
    }
    subghz_devices_idle(r->dev);
    subghz_devices_sleep(r->dev);
    subghz_devices_end(r->dev);
}

// Hop this radio's steps until the scan stops. In single mode the band can change under it.
static void radio_loop(Radio* r) {
    SubGhzScan* s = r->s;
    while(s->run) {
        int band = r->band >= 0 ? r->band : s->band;
        bool any = false;
        for(size_t i = 0; i < N_STEP && s->run; i++) {
            bool low = i < N_LOW;
            if(!r->use[i] || (band == 0 && !low) || (band == 1 && low)) continue;
            any = true;
            const Step* st = low ? &STEPS_LOW[i] : &STEPS_HIGH[i - N_LOW];
            tune(r, st);
            uint32_t t0 = furi_get_tick(), dwell = DWELL_MS;
            float peak = -130.0f;
            while(s->run && furi_get_tick() - t0 < dwell) {
                float v = subghz_devices_get_rssi(r->dev);
                if(v > peak) peak = v;
                float* fl = &r->floor_db[i];
                if(v < *fl + 6.0f) *fl += (v - *fl) * 0.05f; // learn the floor from quiet samples
                if(v > *fl + HOLD_DB && dwell < HOLD_MS) dwell = HOLD_MS;
                furi_mutex_acquire(s->mtx, FuriWaitForever);
                r->rssi = v;
                furi_mutex_release(s->mtx);
                drain_finds(s);
                furi_delay_ms(POLL_MS);
            }
            if(peak > ACTIVITY_DBM && peak > r->floor_db[i] + 15.0f) {
                furi_mutex_acquire(s->log_mtx, FuriWaitForever);
                log_activity(s, (int)i, st, peak, r->ext);
                furi_mutex_release(s->log_mtx);
            }
            app_redraw(s->app);
            if(r->band < 0 && s->band != band) break;
        }
        if(!any) furi_delay_ms(200); // nothing to hop (shouldn't happen): don't spin
    }
}

static int32_t second_radio_thread(void* ctx) {
    DBG("scan: second radio thread up");
    radio_loop(ctx);
    return 0;
}

static int32_t scan_thread(void* ctx) {
    SubGhzScan* s = ctx;
    subghz_devices_init();
    const SubGhzDevice* ext = subghz_devices_get_by_name(EXT_NAME);
    if(ext && !subghz_devices_is_connect(ext)) ext = NULL;
    const SubGhzDevice* in = subghz_devices_get_by_name(SUBGHZ_DEVICE_CC1101_INT_NAME);
    bool dual = s->band == BAND_DUAL;
    FURI_LOG_I(TAG, "scan: band %d, ext %s, int %s", s->band, ext ? "yes" : "no", in ? "yes" : "no");
    furi_mutex_acquire(s->mtx, FuriWaitForever);
    s->err[0] = 0;
    s->note[0] = 0;
    memset(s->radio, 0, sizeof s->radio);
    if(dual && ext && in) {
        // The board's CC1101 (usually the better antenna) takes the busy 315/345/433 list.
        s->radio[0] = (Radio){.s = s, .dev = ext, .ext = true, .band = 0};
        s->radio[1] = (Radio){.s = s, .dev = in, .ext = false, .band = 1};
        s->nradio = 2;
    } else if(ext || in) {
        s->radio[0] = (Radio){.s = s, .dev = ext ? ext : in, .ext = ext != NULL, .band = dual ? 2 : -1};
        s->nradio = 1;
        if(dual) strlcpy(s->note, ext ? "Only the board CC1101: all bands" : "No board CC1101: INT, all bands", sizeof s->note);
    } else {
        s->nradio = 0;
        strlcpy(s->err, "No CC1101 found", sizeof s->err);
    }
    furi_mutex_release(s->mtx);
    if(!s->nradio) {
        subghz_devices_deinit();
        s->run = false;
        return 0;
    }

    s->storage = furi_record_open(RECORD_STORAGE);
    s->file = storage_file_alloc(s->storage);
    // Software first, for every radio, so a dual that does not fit in memory can drop to one radio
    // before any CC1101 is touched. Running out of heap here froze the Flipper (2026-11-28, with
    // Rune connected over Bluetooth: 6 KB left, then the second hop thread's stack).
    for(int i = 0; i < s->nradio; i++) radio_alloc(&s->radio[i]);
    if(s->nradio == 2 && memmgr_get_free_heap() < DUAL_MIN_FREE + RADIO_STACK) {
        FURI_LOG_W(TAG, "scan: dual does not fit (heap %lu), board CC1101 only", (unsigned long)memmgr_get_free_heap());
        radio_free(&s->radio[1]);
        radio_free(&s->radio[0]);
        furi_mutex_acquire(s->mtx, FuriWaitForever);
        memset(&s->radio[1], 0, sizeof s->radio[1]);
        s->radio[0].band = 2; // all bands on the one radio
        s->nradio = 1;
        strlcpy(s->note, "Low memory: board CC1101 only", sizeof s->note);
        furi_mutex_release(s->mtx);
        radio_alloc(&s->radio[0]);
    }
    // Hardware: the Flipper's own CC1101 first. Taking the board's first froze the Flipper while
    // resetting the internal chip (2026-11-28; both are on SPI1).
    for(int i = s->nradio - 1; i >= 0; i--) radio_begin(&s->radio[i]);
    FURI_LOG_I(TAG, "scan: %d radio(s), free heap %lu", s->nradio, (unsigned long)memmgr_get_free_heap());

    if(s->nradio == 2) {
        Radio* r2 = &s->radio[1];
        DBG("scan: second thread alloc");
        r2->thread = furi_thread_alloc_ex("SigilSubGhz2", RADIO_STACK, second_radio_thread, r2);
        DBG("scan: second thread start");
        furi_thread_start(r2->thread);
        DBG("scan: second thread started (heap %lu)", (unsigned long)memmgr_get_free_heap());
    }
    radio_loop(&s->radio[0]);
    if(s->radio[1].thread) {
        furi_thread_join(s->radio[1].thread);
        furi_thread_free(s->radio[1].thread);
        s->radio[1].thread = NULL;
    }

    FURI_LOG_I(TAG, "scan: stopping");
    drain_finds(s);
    for(int i = 0; i < s->nradio; i++) radio_end(&s->radio[i]);
    subghz_devices_deinit();
    for(int i = 0; i < s->nradio; i++) radio_free(&s->radio[i]);
    FURI_LOG_I(TAG, "scan: radio released");
    if(s->file_open) storage_file_close(s->file);
    s->file_open = false;
    storage_file_free(s->file);
    furi_record_close(RECORD_STORAGE);
    furi_mutex_acquire(s->mtx, FuriWaitForever);
    s->nradio = 0;
    furi_mutex_release(s->mtx);
    FURI_LOG_I(TAG, "scan: done, stack left %lu", (unsigned long)furi_thread_get_stack_space(furi_thread_get_current_id()));
    return 0;
}

// ---------- public ----------
SubGhzScan* subghz_scan_alloc(App* app) {
    SubGhzScan* s = malloc(sizeof(SubGhzScan));
    memset(s, 0, sizeof(SubGhzScan));
    s->app = app;
    s->mtx = furi_mutex_alloc(FuriMutexTypeNormal);
    s->log_mtx = furi_mutex_alloc(FuriMutexTypeNormal);
    s->finds = furi_message_queue_alloc(16, sizeof(Find));
    return s;
}

static void stop(SubGhzScan* s) {
    if(!s->thread) return;
    s->run = false;
    furi_thread_join(s->thread);
    furi_thread_free(s->thread);
    s->thread = NULL;
}

void subghz_scan_free(SubGhzScan* s) {
    stop(s);
    furi_message_queue_free(s->finds);
    furi_mutex_free(s->log_mtx);
    furi_mutex_free(s->mtx);
    free(s);
}

bool subghz_scan_running(SubGhzScan* s) {
    return s->run;
}

static void start(SubGhzScan* s) {
    s->run = true;
    s->thread = furi_thread_alloc_ex("SigilSubGhz", RADIO_STACK, scan_thread, s);
    furi_thread_start(s->thread);
}

void subghz_scan_toggle(SubGhzScan* s) {
    if(s->thread) {
        stop(s);
        return;
    }
    // A new run starts a new log file and forgets what it saw.
    s->nseen = s->seen_next = 0;
    memset(s->activity_at, 0, sizeof s->activity_at);
    s->n_find = s->n_logged = s->n_nofix = s->n_tpms = s->n_wx = s->n_rmt = s->n_sensor = 0;
    s->last[0] = 0;
    start(s);
}

// Bands 0..2 change live. Going into or out of dual changes which radios run, so a running scan
// restarts (same counts and repeat list; the log continues in a new file).
void subghz_scan_set_band(SubGhzScan* s, int band) {
    if(band < 0 || band > BAND_DUAL || band == s->band) return;
    bool restart = s->thread && ((band == BAND_DUAL) != (s->band == BAND_DUAL));
    if(restart) stop(s);
    s->band = band;
    if(restart) start(s);
}

void subghz_scan_band(SubGhzScan* s, int dir) {
    subghz_scan_set_band(s, (s->band + (dir > 0 ? 1 : BAND_DUAL)) % (BAND_DUAL + 1));
}

void subghz_scan_status(SubGhzScan* s, char* out, size_t cap) {
    furi_mutex_acquire(s->mtx, FuriWaitForever);
    // Short on purpose (one Bluetooth piece): the host counts the kinds itself from the finds.
    // Radio 1 is "mhz"/"mod"/"rssi" as before; in dual, radio 2 (the Flipper's own) adds mhz2/mod2/rssi2.
    const Radio* a = &s->radio[0];
    const Radio* b = &s->radio[1];
    bool on = s->run && s->nradio > 0;
    const char* radio = s->nradio == 2 ? "dual" : (s->nradio == 1 ? (a->ext ? "ext" : "int") : "");
    int n = snprintf(
        out,
        cap,
        "{\"t\":\"subghzstat\",\"run\":%s,\"radio\":\"%s\",\"band\":%d,\"mhz\":%lu.%03lu,\"mod\":\"%s\",\"rssi\":%.0f,\"finds\":%lu,\"logged\":%lu,\"nofix\":%lu",
        s->run ? "true" : "false", radio, s->band, MHZ(on ? a->hz : 0),
        on && a->mod ? a->mod : "", (double)(on ? a->rssi : -130.0f),
        (unsigned long)s->n_find, (unsigned long)s->n_logged, (unsigned long)s->n_nofix);
    if(on && s->nradio == 2 && n > 0 && (size_t)n < cap)
        n += snprintf(out + n, cap - n, ",\"mhz2\":%lu.%03lu,\"mod2\":\"%s\",\"rssi2\":%.0f", MHZ(b->hz), b->mod ? b->mod : "", (double)b->rssi);
    if(s->note[0] && n > 0 && (size_t)n < cap) n += snprintf(out + n, cap - n, ",\"note\":\"%s\"", s->note);
    if(n > 0 && (size_t)n < cap) snprintf(out + n, cap - n, s->err[0] ? ",\"err\":\"%s\"}" : "}", s->err);
    furi_mutex_release(s->mtx);
}

void subghz_scan_draw(SubGhzScan* s, Canvas* c) {
    furi_mutex_acquire(s->mtx, FuriWaitForever);
    char line[56];
    bool run = s->run;
    canvas_set_font(c, FontSecondary);
    if(s->err[0]) {
        canvas_draw_str(c, 0, 22, s->err);
    } else if(run && s->nradio == 2) {
        // Dual: one line per radio, then the counts on two lines.
        for(int i = 0; i < 2; i++) {
            const Radio* r = &s->radio[i];
            snprintf(line, sizeof line, "%s %lu.%02lu %s %.0f dBm", r->ext ? "EXT" : "INT", (unsigned long)(r->hz / 1000000), (unsigned long)(r->hz / 10000 % 100), r->mod ? r->mod : "", (double)r->rssi);
            canvas_draw_str(c, 0, 22 + 10 * i, line);
        }
        snprintf(line, sizeof line, "Finds %lu log %lu nofix %lu", (unsigned long)s->n_find, (unsigned long)s->n_logged, (unsigned long)s->n_nofix);
        canvas_draw_str(c, 0, 42, line);
        snprintf(line, sizeof line, "TPMS %lu WX %lu RMT %lu SNS %lu", (unsigned long)s->n_tpms, (unsigned long)s->n_wx, (unsigned long)s->n_rmt, (unsigned long)s->n_sensor);
        canvas_draw_str(c, 0, 52, line);
        furi_mutex_release(s->mtx);
        return;
    } else if(run && s->nradio == 1) {
        const Radio* r = &s->radio[0];
        snprintf(line, sizeof line, "%s %lu.%02lu %s %.0f dBm", r->ext ? "EXT" : "INT", (unsigned long)(r->hz / 1000000), (unsigned long)(r->hz / 10000 % 100), r->mod ? r->mod : "", (double)r->rssi);
        canvas_draw_str(c, 0, 22, line);
    } else if(run) {
        canvas_draw_str(c, 0, 22, "Starting...");
    } else {
        snprintf(line, sizeof line, "STOPPED  %s", BAND_NAME[s->band]);
        canvas_draw_str(c, 0, 22, line);
    }
    snprintf(line, sizeof line, "Finds %lu  logged %lu", (unsigned long)s->n_find, (unsigned long)s->n_logged);
    canvas_draw_str(c, 0, 32, line);
    snprintf(line, sizeof line, "TPMS %lu WX %lu RMT %lu SNS %lu", (unsigned long)s->n_tpms, (unsigned long)s->n_wx, (unsigned long)s->n_rmt, (unsigned long)s->n_sensor);
    canvas_draw_str(c, 0, 42, line);
    if(s->note[0] && run) snprintf(line, sizeof line, "%s", s->note);
    else if(s->n_nofix && run) snprintf(line, sizeof line, "No GPS fix: %lu not logged", (unsigned long)s->n_nofix);
    else if(s->last[0]) snprintf(line, sizeof line, "%s", s->last);
    else if(run) snprintf(line, sizeof line, "%s", BAND_NAME[s->band]);
    else line[0] = 0;
    canvas_draw_str(c, 0, 52, line);
    furi_mutex_release(s->mtx);
}
