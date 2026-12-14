// Sigil for Flipper Zero: control a sigil-sense board wired to the GPIO header (BFFB v2 and
// friends) and bridge it to the host over the Flipper's own Bluetooth.
//
// Board side: USART on pins 13 (TX) / 14 (RX) at 115200, the same text commands and
// "@SIGIL {json}" status lines as the board's USB serial.
// Bluetooth side: the Flipper's serial service. Host writes go to the board as command lines;
// board status lines go back to the host without the "@SIGIL " prefix, the way the board's own
// Bluetooth control service sends them. Per-capture lines (wifi/ble/nmea) are only forwarded
// after the host sends "stream on".
#include "sigil.h"
#include <furi_hal_serial.h>
#include <furi_hal_serial_control.h>
#include <furi_hal_power.h>
#include <input/input.h>
#include <expansion/expansion.h>
#include <profiles/serial_profile.h>
#include <notification/notification_messages.h>
#include <storage/storage.h>
#include <stdlib.h>
#include <string.h>

#define TAG        "Sigil"
#define BAUD       115200
#define BLE_RX_BUF 512
#define UART_BUF   8192 // the board streams ~5 KB/s; room while a Bluetooth send waits for its confirmation

#define FLAG_UART (1 << 0)
#define FLAG_BLE  (1 << 1)
#define FLAG_STOP (1 << 2)
#define FLAG_ALL  (FLAG_UART | FLAG_BLE | FLAG_STOP)
#define FLAG_TX_DONE (1 << 0)


struct App {
    Gui* gui;
    ViewPort* vp;
    FuriMessageQueue* input_q;
    FuriMutex* mtx;
    Model m;

    FuriHalSerialHandle* serial;
    FuriStreamBuffer* uart_rx;
    FuriStreamBuffer* ble_rx;
    FuriThread* worker;

    Bt* bt;
    FuriHalBleProfileBase* ble;
    volatile bool stream;

    Expansion* expansion;
    bool otg_ours;
    NotificationApp* notif;

    FuriMutex* uart_mtx; // board_send from the GUI and worker threads
    FuriMutex* ble_mtx; // host_send from the worker and Sub-GHz threads
    Screen screen;
    SubGhzScan* sub;
    volatile bool closing;
    FuriEventFlag* tx_flags; // FLAG_TX_DONE: the host confirmed our last Bluetooth send
};

// ---------- tiny JSON field readers (flat objects from sigil-sense only) ----------
static const char* jfind(const char* j, const char* key) {
    char pat[24];
    snprintf(pat, sizeof pat, "\"%s\":", key);
    const char* p = strstr(j, pat);
    return p ? p + strlen(pat) : NULL;
}
static bool jstr(const char* j, const char* key, char* out, size_t cap) {
    const char* p = jfind(j, key);
    if(!p || *p != '"') return false;
    p++;
    size_t n = 0;
    while(*p && *p != '"' && n + 1 < cap) out[n++] = *p++;
    out[n] = 0;
    return true;
}
static bool jnum(const char* j, const char* key, double* out) {
    const char* p = jfind(j, key);
    if(!p) return false;
    char* e;
    double v = strtod(p, &e);
    if(e == p) return false;
    *out = v;
    return true;
}
static bool jbool(const char* j, const char* key, bool* out) {
    const char* p = jfind(j, key);
    if(!p) return false;
    if(!strncmp(p, "true", 4)) *out = true;
    else if(!strncmp(p, "false", 5)) *out = false;
    else return false;
    return true;
}

// ---------- links ----------
static void board_send(App* app, const char* line) {
    furi_mutex_acquire(app->uart_mtx, FuriWaitForever);
    if(!app->serial) {
        furi_mutex_release(app->uart_mtx);
        return;
    }
    furi_hal_serial_tx(app->serial, (const uint8_t*)line, strlen(line));
    furi_hal_serial_tx(app->serial, (const uint8_t*)"\n", 1);
    furi_mutex_release(app->uart_mtx);
}

void host_send(App* app, const char* json) {
    if(!app->ble || !app->m.bt_ours) return;
    size_t len = strlen(json);
    static uint8_t buf[LINE_MAX + 1];
    if(len > LINE_MAX) return;
    furi_mutex_acquire(app->ble_mtx, FuriWaitForever);
    if(!app->ble || !app->m.bt_ours) {
        furi_mutex_release(app->ble_mtx);
        return;
    }
    memcpy(buf, json, len);
    buf[len++] = '\n';
    // The serial service sends each update (up to 486 bytes; the link's MTU here is 414) as ONE
    // indication, and the next update is refused (status 12, busy) until the host has confirmed
    // that one. The firmware's own RPC path waits for SerialServiceEventTypeDataSent between
    // sends; do the same (ble_cb sets FLAG_TX_DONE), with a short timeout so a dead link can't
    // hold the worker.
    for(size_t off = 0; off < len;) {
        size_t n = len - off;
        if(n > BLE_PROFILE_SERIAL_PACKET_SIZE_MAX) n = BLE_PROFILE_SERIAL_PACKET_SIZE_MAX;
        bool sent = false;
        for(int attempt = 0; attempt < 3 && !sent; attempt++) {
            furi_event_flag_clear(app->tx_flags, FLAG_TX_DONE);
            sent = ble_profile_serial_tx(app->ble, &buf[off], (uint16_t)n);
            // Sent: wait for the confirmation before the next update. Busy: wait for the one
            // in flight, then try again.
            furi_event_flag_wait(app->tx_flags, FLAG_TX_DONE, FuriFlagWaitAny, 200);
        }
        if(!sent) {
            app->m.tx_drops++;
            break;
        }
        off += n;
    }
    app->m.to_host++;
    furi_mutex_release(app->ble_mtx);
}

bool app_fix(App* app, float* lat, float* lon, float* alt) {
    furi_mutex_acquire(app->mtx, FuriWaitForever);
    bool ok = app->m.fix > 0 && app->m.gps_at && furi_get_tick() - app->m.gps_at < 5000;
    *lat = app->m.lat;
    *lon = app->m.lon;
    *alt = app->m.alt;
    furi_mutex_release(app->mtx);
    return ok;
}

void app_redraw(App* app) {
    if(!app->closing) view_port_update(app->vp);
}

static void ask_board(App* app) {
    board_send(app, "info");
    board_send(app, "sd");
    board_send(app, "gps");
    board_send(app, "cluster");
}

// ---------- board lines ----------
static void on_board_line(App* app, char* line) {
    char* at = strstr(line, "@SIGIL ");
    if(!at) return; // ESP-IDF log output and the like
    const char* j = at + 7;
    char t[12] = {0};
    if(!jstr(j, "t", t, sizeof t)) return;
    bool capture = !strcmp(t, "wifi") || !strcmp(t, "ble") || !strcmp(t, "nmea");
    if(!capture || app->stream) host_send(app, j);
    if(capture) return;

    double d;
    bool b;
    furi_mutex_acquire(app->mtx, FuriWaitForever);
    Model* m = &app->m;
    m->heard_at = furi_get_tick();
    if(!strcmp(t, "info")) {
        jstr(j, "id", m->id, sizeof m->id);
        jstr(j, "board", m->board, sizeof m->board);
        jstr(j, "role", m->role, sizeof m->role);
        if(jbool(j, "sd", &b)) m->info_sd = b;
    } else if(!strcmp(t, "stat")) {
        if(jnum(j, "wifi", &d)) m->wifi = (uint32_t)d;
        if(jnum(j, "ble", &d)) m->ble = (uint32_t)d;
        if(jnum(j, "ch", &d)) m->ch = (int)d;
        if(jbool(j, "run", &b)) m->run = b;
    } else if(!strcmp(t, "drive")) {
        if(jbool(j, "run", &b)) m->run = b;
    } else if(!strcmp(t, "gps")) {
        if(jnum(j, "fix", &d)) m->fix = (int)d;
        if(jnum(j, "sats", &d)) m->sats = (int)d;
        if(jnum(j, "lat", &d)) m->lat = (float)d;
        if(jnum(j, "lon", &d)) m->lon = (float)d;
        if(jnum(j, "alt", &d)) m->alt = (float)d;
        m->gps_at = m->heard_at;
    } else if(!strcmp(t, "sd")) {
        jstr(j, "state", m->sd_state, sizeof m->sd_state);
        if(jnum(j, "rows", &d)) m->sd_rows = (uint32_t)d;
    } else if(!strcmp(t, "cluster")) {
        char ev[10] = {0};
        jstr(j, "ev", ev, sizeof ev);
        if(!ev[0] || !strcmp(ev, "role") || !strcmp(ev, "status")) {
            jstr(j, "role", m->role, sizeof m->role);
            if(jbool(j, "linked", &b)) m->linked = b;
            if(jnum(j, "nodes", &d)) m->nodes = (int)d;
        }
    } else if(!strcmp(t, "detect")) {
        char ev[8] = {0};
        jstr(j, "ev", ev, sizeof ev);
        if(!strcmp(ev, "new")) {
            jstr(j, "label", m->detect, sizeof m->detect);
            m->detect_at = furi_get_tick();
        }
    }
    furi_mutex_release(app->mtx);
}

// A command line from the host. Track "stream on/off" here: the bridge does the filtering.
static void send_subghz_status(App* app) {
    char js[320];
    subghz_scan_status(app->sub, js, sizeof js);
    host_send(app, js);
}

static void on_host_line(App* app, char* line) {
    // "subghz ..." is for this app (the Flipper's CC1101), not for the board.
    if(!strncmp(line, "subghz", 6) && (line[6] == 0 || line[6] == ' ')) {
        const char* arg = line[6] ? line + 7 : "";
        if(!strcmp(arg, "start") && !subghz_scan_running(app->sub)) subghz_scan_toggle(app->sub);
        else if(!strcmp(arg, "stop") && subghz_scan_running(app->sub)) subghz_scan_toggle(app->sub);
        else if(!strncmp(arg, "band ", 5)) subghz_scan_set_band(app->sub, atoi(arg + 5));
        send_subghz_status(app);
        app_redraw(app);
        return;
    }
    if(!strcmp(line, "stream on")) app->stream = true;
    else if(!strcmp(line, "stream off")) app->stream = false;
    board_send(app, line);
}

// Feed bytes into a line buffer; calls fn for each complete line. Over-long lines are dropped.
typedef struct {
    char buf[LINE_MAX];
    size_t len;
    bool skip;
} LineBuf;
static void feed(App* app, LineBuf* lb, const uint8_t* p, size_t n, void (*fn)(App*, char*)) {
    for(size_t i = 0; i < n; i++) {
        char c = (char)p[i];
        if(c == '\n' || c == '\r') {
            if(lb->len && !lb->skip) {
                lb->buf[lb->len] = 0;
                fn(app, lb->buf);
            }
            lb->len = 0;
            lb->skip = false;
        } else if(lb->len + 1 < LINE_MAX) {
            lb->buf[lb->len++] = c;
        } else {
            lb->skip = true;
        }
    }
}

static int32_t worker(void* ctx) {
    App* app = ctx;
    static LineBuf from_board, from_host;
    uint8_t chunk[128];
    uint32_t last_ask = 0;
    ask_board(app);
    for(;;) {
        uint32_t f = furi_thread_flags_wait(FLAG_ALL, FuriFlagWaitAny, 250);
        if(!(f & FuriFlagError) && (f & FLAG_STOP)) break;
        size_t n;
        while((n = furi_stream_buffer_receive(app->uart_rx, chunk, sizeof chunk, 0)) > 0)
            feed(app, &from_board, chunk, n, on_board_line);
        bool got = false;
        while((n = furi_stream_buffer_receive(app->ble_rx, chunk, sizeof chunk, 0)) > 0) {
            feed(app, &from_host, chunk, n, on_host_line);
            got = true;
        }
        if(got && app->ble) ble_profile_serial_notify_buffer_is_empty(app->ble);
        // Nothing heard for a while (board was off, or the switch was on the radio): ask again.
        uint32_t now = furi_get_tick();
        static uint32_t last_sub = 0;
        if(app->m.bt_ours && now - last_sub > 2000) {
            last_sub = now;
            send_subghz_status(app);
        }
        if(now - app->m.heard_at > 5000 && now - last_ask > 3000) {
            last_ask = now;
            ask_board(app);
        }
    }
    return 0;
}

// ---------- callbacks ----------
static void uart_cb(FuriHalSerialHandle* h, FuriHalSerialRxEvent ev, void* ctx) {
    App* app = ctx;
    if(ev & FuriHalSerialRxEventData) {
        uint8_t b = furi_hal_serial_async_rx(h);
        furi_stream_buffer_send(app->uart_rx, &b, 1, 0);
        furi_thread_flags_set(furi_thread_get_id(app->worker), FLAG_UART);
    }
}

static uint16_t ble_cb(SerialServiceEvent ev, void* ctx) {
    App* app = ctx;
    if(ev.event == SerialServiceEventTypeDataSent) {
        furi_event_flag_set(app->tx_flags, FLAG_TX_DONE); // host confirmed our last indication
        return (uint16_t)furi_stream_buffer_spaces_available(app->ble_rx);
    }
    if(app->closing) return BLE_RX_BUF;
    if(ev.event == SerialServiceEventTypeDataReceived) {
        furi_stream_buffer_send(app->ble_rx, ev.data.buffer, ev.data.size, 0);
        furi_thread_flags_set(furi_thread_get_id(app->worker), FLAG_BLE);
    }
    return (uint16_t)furi_stream_buffer_spaces_available(app->ble_rx);
}

// The bt service opens its own RPC session (the phone app's protocol) on every connection.
// Take the serial service back once it has, so host bytes come to us instead.
static void bt_status_cb(BtStatus st, void* ctx) {
    App* app = ctx;
    if(app->closing) return;
    app->m.bt = st;
    if(st == BtStatusConnected && app->ble) {
        ble_profile_serial_set_event_callback(app->ble, BLE_RX_BUF, ble_cb, app);
        ble_profile_serial_set_rpc_active(app->ble, FuriHalBtSerialRpcStatusNotActive);
        app->stream = false;
        app->m.bt_ours = true;
        if(app->worker) furi_thread_flags_set(furi_thread_get_id(app->worker), FLAG_BLE);
    } else if(st != BtStatusConnected) {
        app->m.bt_ours = false;
        app->stream = false;
    }
    view_port_update(app->vp);
}

static void draw_cb(Canvas* c, void* ctx) {
    App* app = ctx;
    furi_mutex_acquire(app->mtx, FuriWaitForever);
    Model m = app->m;
    furi_mutex_release(app->mtx);
    char s[40];
    uint32_t now = furi_get_tick();
    bool alive = m.heard_at && now - m.heard_at < 6000;

    canvas_clear(c);
    canvas_set_font(c, FontPrimary);
    // Header follows the board's own rule: the ID only shows when the board is a node.
    if(app->screen == ScreenSubGhz) snprintf(s, sizeof s, "SUB-GHZ");
    else snprintf(s, sizeof s, "SIGIL || %s", (m.id[0] && !strcmp(m.role, "node")) ? m.id : "SENSE");
    canvas_draw_str(c, 0, 9, s);
    canvas_set_font(c, FontSecondary);
    const char* bt = m.bt_ours ? "BT LINK" : m.bt == BtStatusAdvertising ? "BT ADV" : "BT OFF";
    canvas_draw_str_aligned(c, 128, 0, AlignRight, AlignTop, bt);
    canvas_draw_line(c, 0, 11, 127, 11);

    if(app->screen == ScreenSubGhz) {
        subghz_scan_draw(app->sub, c);
        canvas_draw_line(c, 0, 54, 127, 54);
        canvas_draw_str(c, 0, 63, subghz_scan_running(app->sub) ? "OK stop" : "OK start");
        canvas_draw_str_aligned(c, 128, 63, AlignRight, AlignBottom, "<> band ^v WiFi");
        return;
    }

    if(!alive) {
        canvas_draw_str(c, 0, 24, "No answer from the board.");
        canvas_draw_str(c, 0, 35, "BFFB: set the switch to C5.");
        canvas_draw_str(c, 0, 46, "Is sigil-sense flashed?");
    } else {
        snprintf(
            s,
            sizeof s,
            "%s  %s  ch %d",
            m.run ? "RUNNING" : "STOPPED",
            m.role[0] ? m.role : "-",
            m.ch);
        canvas_draw_str(c, 0, 22, s);
        snprintf(s, sizeof s, "WiFi %lu   BLE %lu", (unsigned long)m.wifi, (unsigned long)m.ble);
        canvas_draw_str(c, 0, 32, s);
        if(m.fix > 0) snprintf(s, sizeof s, "GPS %.4f,%.4f %d", (double)m.lat, (double)m.lon, m.sats);
        else snprintf(s, sizeof s, "GPS searching (%d sats)", m.sats);
        canvas_draw_str(c, 0, 42, s);
        if(m.detect[0] && now - m.detect_at < 15000) snprintf(s, sizeof s, "! %s", m.detect);
        else if(!strcmp(m.role, "core")) snprintf(s, sizeof s, "SD %s %lu  nodes %d", m.sd_state[0] ? m.sd_state : "-", (unsigned long)m.sd_rows, m.nodes);
        else snprintf(s, sizeof s, "SD %s  rows %lu", m.sd_state[0] ? m.sd_state : "-", (unsigned long)m.sd_rows);
        canvas_draw_str(c, 0, 52, s);
    }
    canvas_draw_line(c, 0, 54, 127, 54);
    canvas_draw_str(c, 0, 63, m.run ? "OK stop" : "OK start");
    canvas_draw_str_aligned(c, 128, 63, AlignRight, AlignBottom, "<> role ^v SubGHz");
}

static void input_cb(InputEvent* ev, void* ctx) {
    App* app = ctx;
    furi_message_queue_put(app->input_q, ev, 0);
}

// ---------- entry ----------
int32_t sigil_app(void* p) {
    UNUSED(p);
    App* app = malloc(sizeof(App));
    memset(app, 0, sizeof(App));
    app->mtx = furi_mutex_alloc(FuriMutexTypeNormal);
    app->uart_mtx = furi_mutex_alloc(FuriMutexTypeNormal);
    app->ble_mtx = furi_mutex_alloc(FuriMutexTypeNormal);
    app->tx_flags = furi_event_flag_alloc();
    app->input_q = furi_message_queue_alloc(8, sizeof(InputEvent));
    app->uart_rx = furi_stream_buffer_alloc(UART_BUF, 1);
    app->ble_rx = furi_stream_buffer_alloc(BLE_RX_BUF, 1);

    app->sub = subghz_scan_alloc(app);
    app->vp = view_port_alloc();
    view_port_draw_callback_set(app->vp, draw_cb, app);
    view_port_input_callback_set(app->vp, input_cb, app);
    app->gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(app->gui, app->vp, GuiLayerFullscreen);

    app->notif = furi_record_open(RECORD_NOTIFICATION);
    notification_message(app->notif, &sequence_display_backlight_enforce_on);

    // The expansion service listens on the same USART for add-on modules: pause it.
    app->expansion = furi_record_open(RECORD_EXPANSION);
    expansion_disable(app->expansion);
    // Power the board from the header if nothing else already does.
    if(!furi_hal_power_is_otg_enabled()) app->otg_ours = furi_hal_power_enable_otg();

    // Start the worker before any callback can signal it (it asks the board again every 3 s
    // until it answers, so it does not matter that the USART is not open yet).
    app->worker = furi_thread_alloc_ex("SigilWorker", 4096, worker, app);
    furi_thread_start(app->worker);

    app->serial = furi_hal_serial_control_acquire(FuriHalSerialIdUsart);
    if(app->serial) {
        furi_hal_serial_init(app->serial, BAUD);
        furi_hal_serial_async_rx_start(app->serial, uart_cb, app, false);
    } else {
        FURI_LOG_E(TAG, "USART busy");
    }

    // Bluetooth bridge: the Flipper's serial profile, with our own handler once a host connects.
    app->bt = furi_record_open(RECORD_BT);
    bt_disconnect(app->bt);
    furi_delay_ms(200);
    app->ble = bt_profile_start(app->bt, ble_profile_serial, NULL);
    if(app->ble) bt_set_status_changed_callback(app->bt, bt_status_cb, app);

    InputEvent ev;
    bool running = true;
    // Debug hook for testing from a computer: with /ext/apps_data/sigil/autoquit present the app
    // starts a Sub-GHz scan by itself and exits after 12 s, so a CLI log session sees the whole run.
    // A band digit as the file's first byte (0..3, 3 = dual) picks the band; otherwise 30 s for dual.
    uint32_t quit_at = 0, switch_at = 0;
    {
        Storage* st = furi_record_open(RECORD_STORAGE);
        if(storage_common_exists(st, EXT_PATH("apps_data/sigil/autoquit"))) {
            furi_delay_ms(2500); // a CLI log session started right after launch sees the whole run
            File* f = storage_file_alloc(st);
            char b = 0;
            if(storage_file_open(f, EXT_PATH("apps_data/sigil/autoquit"), FSAM_READ, FSOM_OPEN_EXISTING))
                storage_file_read(f, &b, 1);
            storage_file_close(f);
            storage_file_free(f);
            if(b >= '0' && b <= '3') subghz_scan_set_band(app->sub, b - '0');
            // 'S': start on the 433 band, switch to dual after 4 s (what Rune's Dual button does).
            if(b == 'S') {
                subghz_scan_set_band(app->sub, 0);
                switch_at = furi_get_tick() + 4000;
            }
            quit_at = furi_get_tick() + (b == '3' || b == 'S' ? 30000 : 12000);
            FURI_LOG_I(TAG, "autoquit: band '%c', quit at %lu (now %lu)", b ? b : '-', (unsigned long)quit_at, (unsigned long)furi_get_tick());
            app->screen = ScreenSubGhz;
            subghz_scan_toggle(app->sub);
        }
        furi_record_close(RECORD_STORAGE);
    }
    while(running) {
        if(switch_at && furi_get_tick() > switch_at) {
            switch_at = 0;
            FURI_LOG_I(TAG, "autoquit: switching to dual");
            subghz_scan_set_band(app->sub, 3);
        }
        if(quit_at && furi_get_tick() > quit_at) {
            FURI_LOG_I(TAG, "autoquit: time up");
            running = false;
        }
        if(furi_message_queue_get(app->input_q, &ev, 500) == FuriStatusOk) {
            if(ev.type == InputTypeShort || ev.type == InputTypeRepeat) {
                furi_mutex_acquire(app->mtx, FuriWaitForever);
                bool run = app->m.run;
                char role[8];
                strlcpy(role, app->m.role, sizeof role);
                furi_mutex_release(app->mtx);
                if(ev.key == InputKeyBack) running = false;
                else if(ev.key == InputKeyUp || ev.key == InputKeyDown) {
                    app->screen = app->screen == ScreenWifi ? ScreenSubGhz : ScreenWifi;
                    if(app->screen == ScreenWifi) ask_board(app);
                } else if(app->screen == ScreenSubGhz) {
                    if(ev.key == InputKeyOk && ev.type == InputTypeShort) subghz_scan_toggle(app->sub);
                    else if(ev.key == InputKeyRight) subghz_scan_band(app->sub, 1);
                    else if(ev.key == InputKeyLeft) subghz_scan_band(app->sub, -1);
                } else if(ev.key == InputKeyOk) board_send(app, run ? "stop" : "scan");
                else if(ev.key == InputKeyRight || ev.key == InputKeyLeft) {
                    static const char* roles[] = {"off", "core", "node"};
                    int i = 0;
                    for(int k = 0; k < 3; k++)
                        if(!strcmp(role, roles[k])) i = k;
                    i = (i + (ev.key == InputKeyRight ? 1 : 2)) % 3;
                    char cmd[16];
                    snprintf(cmd, sizeof cmd, "role %s", roles[i]);
                    board_send(app, cmd);
                    board_send(app, "info");
                }
            }
        }
        view_port_update(app->vp);
    }

    // ---------- teardown ----------
    FURI_LOG_I(TAG, "exit: start");
    // Take the view off the screen before anything is freed: the GUI redraws it whenever the
    // status bar changes (e.g. Bluetooth stops advertising below), and the Sub-GHz screen reads
    // the scanner's state. Drawing it after subghz_scan_free() was the furi_check crash on exit.
    app->closing = true;
    view_port_enabled_set(app->vp, false);
    gui_remove_view_port(app->gui, app->vp);
    // Order matters: shut every data source down first (their callbacks signal the worker
    // thread), and only then stop the worker. Freeing it first crashed the Flipper on exit
    // whenever a byte arrived in between.
    subghz_scan_free(app->sub);
    FURI_LOG_I(TAG, "exit: subghz freed");

    if(app->serial) {
        furi_mutex_acquire(app->uart_mtx, FuriWaitForever);
        FuriHalSerialHandle* h = app->serial;
        app->serial = NULL; // board_send() is now a no-op
        furi_mutex_release(app->uart_mtx);
        furi_hal_serial_async_rx_stop(h);
        furi_hal_serial_deinit(h);
        furi_hal_serial_control_release(h);
    }
    FURI_LOG_I(TAG, "exit: serial released");

    if(app->ble) {
        // Same order as the firmware's own Bluetooth apps (bt_hid). ble_cb already drops
        // anything that still arrives (app->closing).
        bt_set_status_changed_callback(app->bt, NULL, NULL);
        furi_mutex_acquire(app->ble_mtx, FuriWaitForever);
        app->m.bt_ours = false; // host_send() is now a no-op
        furi_mutex_release(app->ble_mtx);
        FURI_LOG_I(TAG, "exit: bt disconnect");
        bt_disconnect(app->bt);
        FURI_LOG_I(TAG, "exit: bt disconnected");
        furi_delay_ms(200); // let the radio core write its bond storage
        bool ok = bt_profile_restore_default(app->bt);
        FURI_LOG_I(TAG, "exit: bt default profile %s", ok ? "ok" : "FAILED");
        app->ble = NULL;
    }
    furi_record_close(RECORD_BT);
    FURI_LOG_I(TAG, "exit: bt restored");

    furi_thread_flags_set(furi_thread_get_id(app->worker), FLAG_STOP);
    furi_thread_join(app->worker);
    furi_thread_free(app->worker);

    FURI_LOG_I(TAG, "exit: worker freed");
    if(app->otg_ours) furi_hal_power_disable_otg();
    expansion_enable(app->expansion);
    furi_record_close(RECORD_EXPANSION);
    FURI_LOG_I(TAG, "exit: expansion on");

    notification_message(app->notif, &sequence_display_backlight_enforce_auto);
    furi_record_close(RECORD_NOTIFICATION);
    FURI_LOG_I(TAG, "exit: notification");

    view_port_free(app->vp);
    furi_record_close(RECORD_GUI);
    FURI_LOG_I(TAG, "exit: gui closed");
    furi_message_queue_free(app->input_q);
    furi_stream_buffer_free(app->uart_rx);
    furi_stream_buffer_free(app->ble_rx);
    furi_mutex_free(app->mtx);
    furi_mutex_free(app->uart_mtx);
    furi_mutex_free(app->ble_mtx);
    furi_event_flag_free(app->tx_flags);
    free(app);
    return 0;
}
