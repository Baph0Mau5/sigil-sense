#include "upload.h"
#include <string.h>

#ifndef SIGIL_SD_CS
#define SIGIL_SD_CS -1
#endif

// SD card on the shared SPI bus (sd_cs) or on SDMMC (periph sdmmc=<clk>:<cmd>:<d0>, 1-bit).
#if SIGIL_SD_CS < 0 && !defined(SIGIL_SD_MMC_CLK)
bool upload_saved_net(int i, char *ssid, size_t sc, char *pass, size_t pc) { (void)i; (void)ssid; (void)sc; (void)pass; (void)pc; return false; }
void upload_init(const upload_hooks_t *h) { (void)h; }
bool upload_start(unsigned mask) { (void)mask; return false; }
bool upload_start_file(unsigned mask, int no) { (void)mask; (void)no; return false; }
void upload_status(upload_status_t *out) { memset(out, 0, sizeof *out); }
void upload_emit_status(void) {}
int upload_set(const char *k, const char *v) { (void)k; (void)v; return -1; }
void upload_logs_refresh(void) {}
int upload_logs(int first, upload_log_t *out, int cap, upload_logs_sum_t *sum) {
    (void)first; (void)out; (void)cap;
    if (sum) memset(sum, 0, sizeof *sum);
    return 0;
}
void upload_log_open(int no) { (void)no; }
void upload_log_detail(upload_log_detail_t *out) { memset(out, 0, sizeof *out); out->rows = -1; }
void upload_emit_logs(void) {}
void upload_emit_log(int no) { (void)no; }
void upload_emit_log_get(int no, long off) { (void)no; (void)off; }
int upload_log_delete(int no) { (void)no; return UPDEL_NOCARD; }
void upload_emit_log_delete(int no) { (void)no; }
#else

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "ff.h"
#include "sigil_proto.h"
#include "storage.h"
#include "upload_db.h"
#include <dirent.h>

#define LOGDIR   "/sd/sigil"
#define CFGFILE  LOGDIR "/upload.txt"
#define MAX_FILES 200
#define UA "sigil-sense/1.0"
#define MASK_TEST 0x100          // run flag: check the network and keys, send nothing
#define MASK_RETRY UPLOAD_RETRY  // run flag: only files with a failed attempt, only to that service

static const char *TAG = "upload";
static const char *const SVC_NAME[UP_SVC_COUNT] = { "wigle", "wdg", "wardrift" };
static const char *const SVC_SHORT[UP_SVC_COUNT] = { "WIGLE", "WDG", "WDRFT" };
static const char *const SVC_URL[UP_SVC_COUNT]  = {
    "https://api.wigle.net/api/v2/file/upload",
    "https://wdgwars.pl/api/v2/upload-csv",
    "https://wardrift.net/v1/ingest/signals",
};

// ---- settings (read from the SD card; never printed) ----
#define MAX_NETS 4                 // networks are tried in order: wifi_ssid, wifi_ssid2, ...
static char c_ssid[MAX_NETS][33], c_pass[MAX_NETS][65];
static char c_wname[64], c_wtoken[64], c_wdg[128], c_wdr[128];
static const struct { const char *key; char *buf; size_t cap; } FIELD[] = {
    { "wifi_ssid", c_ssid[0], 33 },   { "wifi_pass", c_pass[0], 65 },
    { "wifi_ssid2", c_ssid[1], 33 },  { "wifi_pass2", c_pass[1], 65 },
    { "wifi_ssid3", c_ssid[2], 33 },  { "wifi_pass3", c_pass[2], 65 },
    { "wifi_ssid4", c_ssid[3], 33 },  { "wifi_pass4", c_pass[3], 65 },
    { "wigle_name", c_wname, sizeof c_wname },  { "wigle_token", c_wtoken, sizeof c_wtoken },
    { "wdg_key", c_wdg, sizeof c_wdg },         { "wardrift_key", c_wdr, sizeof c_wdr },
};
#define NFIELD (sizeof FIELD / sizeof FIELD[0])

static upload_hooks_t H;
static upload_status_t S;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_busy;
static volatile int s_only_file;                    // >0: this run sends only that log file

static bool have_net(void) {
    for (int i = 0; i < MAX_NETS; i++) if (c_ssid[i][0]) return true;
    return false;
}
static bool has_key(int svc) {
    if (svc == UP_WIGLE) return c_wname[0] && c_wtoken[0];
    return svc == UP_WDG ? c_wdg[0] != 0 : c_wdr[0] != 0;
}
static unsigned key_mask(void) {
    unsigned m = 0;
    for (int i = 0; i < UP_SVC_COUNT; i++) if (has_key(i)) m |= 1u << i;
    return m;
}

static void set_msg(const char *m) {
    portENTER_CRITICAL(&s_lock); strlcpy(S.msg, m, sizeof S.msg); portEXIT_CRITICAL(&s_lock);
}
static void set_state(int st, const char *m) {
    portENTER_CRITICAL(&s_lock); S.state = st; strlcpy(S.msg, m, sizeof S.msg); portEXIT_CRITICAL(&s_lock);
}

// Refreshes the parts of the status that follow from the settings.
static void refresh_settings(void) {
    portENTER_CRITICAL(&s_lock);
    S.wifi_set = have_net();
    if (!s_busy) S.ssid[0] = 0;                     // while idle, show the first network on the list
    for (int i = 0; i < MAX_NETS && !S.ssid[0]; i++) strlcpy(S.ssid, c_ssid[i], sizeof S.ssid);
    for (int i = 0; i < UP_SVC_COUNT; i++) {
        if (!has_key(i)) S.svc[i] = UPSVC_NOKEY;
        else if (S.svc[i] == UPSVC_NOKEY) S.svc[i] = UPSVC_READY;
    }
    portEXIT_CRITICAL(&s_lock);
}

void upload_status(upload_status_t *out) {
    portENTER_CRITICAL(&s_lock); *out = S; portEXIT_CRITICAL(&s_lock);
    if (out->state != UPLOAD_IDLE) return;
    const char *m = "PRESS TO SEND";                      // what stands between the user and a run
    if (!storage_present()) m = "NO SD CARD";
    else if (!out->wifi_set) m = "SET WIFI FIRST";
    else if (!key_mask()) m = "NO KEYS SET";
    else if (out->pending == 0) m = "NOTHING TO SEND";
    strlcpy(out->msg, m, sizeof out->msg);
}

// ---- log files on the card ----
static void log_path(char *out, size_t cap, int no, const char *ext) {
    snprintf(out, cap, LOGDIR "/sigil_%04d.csv%s", no, ext);
}
static void marker_path(char *out, size_t cap, int no, int svc, bool err) {
    snprintf(out, cap, LOGDIR "/sigil_%04d.csv%s%s", no, up_svc_ext(svc), err ? ".err" : "");
}

// ---- upload receipts: sigil/uploads.json (upload_db.h) ----
// Loaded once from the card. Saved whole after every change: written to uploads.tmp, then
// swapped in, so a power cut leaves either the old or the new file. Receipts from before
// uploads.json (marker files beside each log) are moved into it the first time.
#define DBFILE LOGDIR "/uploads.json"
#define DBTMP  LOGDIR "/uploads.tmp"
#define DBBAD  LOGDIR "/uploads.bad"
static updb_t s_db;
static bool s_db_loaded;
static SemaphoreHandle_t s_db_mx;
static void db_lock(void) {
    static portMUX_TYPE m = portMUX_INITIALIZER_UNLOCKED;
    portENTER_CRITICAL(&m);
    bool make = !s_db_mx;
    portEXIT_CRITICAL(&m);
    if (make) {
        SemaphoreHandle_t x = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&m);
        if (!s_db_mx) { s_db_mx = x; x = NULL; }
        portEXIT_CRITICAL(&m);
        if (x) vSemaphoreDelete(x);
    }
    xSemaphoreTake(s_db_mx, portMAX_DELAY);
}
static void db_unlock(void) { xSemaphoreGive(s_db_mx); }

static bool db_save(void) {                             // call with the lock held
    char *j = updb_dump(&s_db);
    if (!j) { ESP_LOGE(TAG, "uploads.json: out of memory"); return false; }
    FILE *f = fopen(DBTMP, "w");
    size_t n = strlen(j);
    bool ok = f && fwrite(j, 1, n, f) == n && fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (f) fclose(f);
    free(j);
    if (ok) { unlink(DBFILE); ok = rename(DBTMP, DBFILE) == 0; }
    if (!ok) ESP_LOGE(TAG, "cannot write uploads.json (errno %d)", errno);
    return ok;
}

static char *read_all(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size > 512 * 1024) return NULL;
    char *b = malloc(st.st_size + 1);
    FILE *f = b ? fopen(path, "r") : NULL;
    size_t n = f ? fread(b, 1, st.st_size, f) : 0;
    if (f) fclose(f);
    if (!f) { free(b); return NULL; }
    b[n] = 0;
    return b;
}

// Old-style marker files -> the table. Returns how many were found; with del, removes them.
static int db_migrate(bool del) {
    DIR *d = opendir(LOGDIR);
    if (!d) return 0;
    int found = 0;
    char p[300], line[160];
    for (struct dirent *e; (e = readdir(d));) {
        int no, kind = up_log_name(e->d_name, &no);
        if (kind < UP_NAME_SENT || kind == UP_NAME_NODE) continue;
        bool err = kind >= UP_NAME_ERR;
        int svc = kind - (err ? UP_NAME_ERR : UP_NAME_SENT);
        snprintf(p, sizeof p, LOGDIR "/%s", e->d_name);
        found++;
        if (del) { unlink(p); continue; }
        updb_file_t *cur = updb_get(&s_db, no, false);
        if (cur && cur->svc[svc].state == UPDB_SENT) continue;     // a success is never undone
        if (err && cur && cur->svc[svc].state == UPDB_FAILED) continue;
        char when[20] = "", result[14] = "failed", msg[100] = ""; int http = 0;
        FILE *f = fopen(p, "r");
        while (f && fgets(line, sizeof line, f)) {
            const char *k, *v;
            if (!up_parse_kv(line, &k, &v)) continue;
            if (!strcmp(k, "uploaded") || !strcmp(k, "when")) strlcpy(when, v, sizeof when);
            else if (!strcmp(k, "result")) strlcpy(result, v, sizeof result);
            else if (!strcmp(k, "http")) http = atoi(v);
            else if (!strcmp(k, "msg")) strlcpy(msg, v, sizeof msg);
        }
        if (f) fclose(f);
        updb_set(&s_db, no, svc, !err, when, result, http, msg);
    }
    closedir(d);
    return found;
}

static void db_load(void) {                             // call with the lock held
    if (s_db_loaded || !storage_present()) return;
    s_db_loaded = true;
    struct stat st;
    if (stat(DBFILE, &st) != 0 && stat(DBTMP, &st) == 0) rename(DBTMP, DBFILE);   // power cut mid-save
    else unlink(DBTMP);                                 // a save that never finished
    char *j = read_all(DBFILE);
    if (j && !updb_parse(&s_db, j)) {                   // unreadable: keep it aside, start empty
        ESP_LOGE(TAG, "uploads.json is unreadable: kept as uploads.bad, starting a new one");
        unlink(DBBAD); rename(DBFILE, DBBAD);
    }
    free(j);
    int old = db_migrate(false);
    if (old) {
        if (db_save()) { db_migrate(true); ESP_LOGI(TAG, "moved %d upload marker files into uploads.json", old); }
        else ESP_LOGW(TAG, "kept the old marker files: uploads.json could not be written");
    }
    ESP_LOGI(TAG, "uploads.json: %d logs with receipts", s_db.n);
}

static uint8_t db_state(int no, int svc) {
    db_lock(); db_load();
    updb_file_t *f = updb_get(&s_db, no, false);
    uint8_t st = f ? f->svc[svc].state : UPDB_NONE;
    db_unlock();
    return st;
}
static bool sent_to(int no, int svc) { return db_state(no, svc) == UPDB_SENT; }
static bool failed_at(int no, int svc) { return db_state(no, svc) == UPDB_FAILED; }
static bool file_has_rows(int no) {
    char p[64];
    char *buf = malloc(700);
    if (!buf) return true;                              // cannot tell: let the upload decide
    log_path(p, sizeof p, no, "");
    FILE *f = fopen(p, "r");
    size_t n = f ? fread(buf, 1, 700, f) : 0;
    if (f) fclose(f);
    bool rows = up_csv_has_rows(buf, n);
    free(buf);
    return rows;
}

// The list of log files, with what the marker files say about each. Kept in memory so the
// screen can show it without touching the card; ascending by number.
typedef struct { int32_t no; uint32_t bytes; uint8_t sent, err, empty, node; } cat_t;   // sent/err: one bit per service; node: has a .node marker
static cat_t s_cat[MAX_FILES];
static int s_ncat;                                      // both guarded by s_lock
static int cmp_cat(const void *a, const void *b) { return ((const cat_t *)a)->no - ((const cat_t *)b)->no; }

// Reads the log folder: one pass for the logs (the newest MAX_FILES), one for their markers.
// The folder is read through FatFs directly because it reports each file's size as it goes.
static void cat_refresh(void) {
    if (!storage_present()) return;
    cat_t *t = calloc(MAX_FILES, sizeof *t);
    if (!t) return;
    char path[16];
    FF_DIR d; FILINFO fi;
    int n = 0, no = 0;
    snprintf(path, sizeof path, "%d:/sigil", storage_fat_drive());
    if (f_opendir(&d, path) != FR_OK) { free(t); return; }
    for (int pass = 0; pass < 2; pass++) {
        f_readdir(&d, NULL);                            // back to the first entry
        while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
            if (fi.fattrib & AM_DIR) continue;
            int kind = up_log_name(fi.fname, &no);
            if (kind == UP_NAME_NONE || (kind == UP_NAME_LOG) != (pass == 0)) continue;
            int i = 0;
            while (i < n && t[i].no != no) i++;
            if (pass == 0) {
                if (i < n) continue;
                if (n < MAX_FILES) i = n++;
                else {                                  // full: the oldest makes way for a newer one
                    i = 0;
                    for (int k = 1; k < n; k++) if (t[k].no < t[i].no) i = k;
                    if (t[i].no > no) continue;
                }
                t[i] = (cat_t){ .no = no, .bytes = (uint32_t)fi.fsize };
            } else if (i < n && kind == UP_NAME_NODE) t[i].node = 1;
        }
    }
    f_closedir(&d);
    db_lock(); db_load();                               // what each service has, from uploads.json
    for (int i = 0; i < n; i++) {
        updb_file_t *r = updb_get(&s_db, t[i].no, false);
        for (int s = 0; r && s < UP_SVC_COUNT; s++) {
            if (r->svc[s].state == UPDB_SENT) t[i].sent |= 1u << s;
            else if (r->svc[s].state == UPDB_FAILED) t[i].err |= 1u << s;
        }
    }
    db_unlock();
    qsort(t, n, sizeof *t, cmp_cat);
    // A file is created with its first row, so only a very small one can be without rows.
    for (int i = 0; i < n; i++) t[i].empty = t[i].bytes < 700 && !file_has_rows(t[i].no);
    portENTER_CRITICAL(&s_lock);
    memcpy(s_cat, t, n * sizeof *t); s_ncat = n;
    portEXIT_CRITICAL(&s_lock);
    free(t);
}

// Records one upload result in the list. Call with s_lock free.
static void cat_mark(int no, int svc, bool ok) {
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < s_ncat; i++) {
        if (s_cat[i].no != no) continue;
        if (ok) { s_cat[i].sent |= 1u << svc; s_cat[i].err &= ~(1u << svc); }
        else s_cat[i].err |= 1u << svc;
        break;
    }
    portEXIT_CRITICAL(&s_lock);
}
static uint8_t log_state(const cat_t *e, int svc) {
    if (e->sent >> svc & 1) return UPLOG_SENT;
    if (e->empty) return UPLOG_EMPTY;
    if (e->err >> svc & 1) return UPLOG_ERROR;
    return has_key(svc) ? UPLOG_WAITING : UPLOG_NOKEY;
}
static bool cat_get(int no, upload_log_t *out) {
    bool found = false;
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < s_ncat && !found; i++) {
        if (s_cat[i].no != no) continue;
        out->no = no; out->bytes = s_cat[i].bytes; out->node = s_cat[i].node;
        for (int s = 0; s < UP_SVC_COUNT; s++) out->st[s] = log_state(&s_cat[i], s);
        found = true;
    }
    portEXIT_CRITICAL(&s_lock);
    return found;
}

int upload_logs(int first, upload_log_t *out, int cap, upload_logs_sum_t *sum) {
    int n = 0;
    portENTER_CRITICAL(&s_lock);
    if (sum) {
        memset(sum, 0, sizeof *sum);
        sum->total = s_ncat;
        for (int i = 0; i < s_ncat; i++) {
            bool err = false, wait = false, sent = false;
            for (int s = 0; s < UP_SVC_COUNT; s++) {
                uint8_t st = log_state(&s_cat[i], s);
                err |= st == UPLOG_ERROR; wait |= st == UPLOG_WAITING; sent |= st == UPLOG_SENT;
            }
            if (err) sum->errors++; else if (wait) sum->waiting++; else if (sent) sum->sent++;
        }
    }
    for (int i = first; out && i >= 0 && i < s_ncat && n < cap; i++, n++) {
        const cat_t *e = &s_cat[s_ncat - 1 - i];        // newest first
        out[n].no = e->no; out[n].bytes = e->bytes; out[n].node = e->node;
        for (int s = 0; s < UP_SVC_COUNT; s++) out[n].st[s] = log_state(e, s);
    }
    portEXIT_CRITICAL(&s_lock);
    return n;
}

// Log files that hold data and have not been sent to every service in mask, oldest first.
// With retry, only files that a service in mask failed on. nos may be NULL to only count.
static int scan_pending(unsigned mask, bool retry, bool refresh, int *nos, int cap) {
    if (refresh) cat_refresh();
    int keep = 0;
    portENTER_CRITICAL(&s_lock);
    for (int i = 0; i < s_ncat && (!nos || keep < cap); i++) {
        unsigned need = mask & ((1u << UP_SVC_COUNT) - 1) & ~s_cat[i].sent;
        if (retry) need &= s_cat[i].err;
        if (s_cat[i].empty || !need) continue;
        if (nos) nos[keep] = s_cat[i].no;
        keep++;
    }
    portEXIT_CRITICAL(&s_lock);
    return keep;
}

static void rescan(void) {
    if (!storage_present()) return;
    unsigned m = key_mask();
    unsigned all = m ? m : (1u << UP_SVC_COUNT) - 1;
    int n = scan_pending(all, false, true, NULL, 0);
    int f = scan_pending(all, true, false, NULL, 0);
    portENTER_CRITICAL(&s_lock); S.pending = n; S.failed_files = f; portEXIT_CRITICAL(&s_lock);
}

// ---- one log file in detail ----
// What the receipt says: when the upload happened, or how the attempt failed.
static void read_marker(int no, int svc, bool err, upload_log_detail_t *d) {
    (void)err;
    db_lock(); db_load();
    updb_file_t *f = updb_get(&s_db, no, false);
    if (f) {
        const updb_svc_t *r = &f->svc[svc];
        strlcpy(d->svc[svc].when, r->when, sizeof d->svc[svc].when);
        strlcpy(d->svc[svc].result, r->result, sizeof d->svc[svc].result);
        strlcpy(d->svc[svc].msg, r->msg, sizeof d->svc[svc].msg);
        d->svc[svc].http = r->http;
    }
    db_unlock();
}

// Fills *d for one file. count also reads the whole file for its rows. If seq is given the
// work is dropped as soon as *seq differs from want (another file was asked for).
static bool fill_detail(upload_log_detail_t *d, int no, bool count, const volatile unsigned *seq, unsigned want) {
    memset(d, 0, sizeof *d);
    d->no = no; d->rows = -1;
    upload_log_t e;
    if (!cat_get(no, &e)) return false;
    d->bytes = e.bytes;
    for (int s = 0; s < UP_SVC_COUNT; s++) {
        d->svc[s].state = e.st[s];
        if (e.st[s] == UPLOG_SENT) read_marker(no, s, false, d);
        else if (e.st[s] == UPLOG_ERROR) read_marker(no, s, true, d);
    }
    char p[64];
    char *buf = count ? malloc(512) : NULL;
    log_path(p, sizeof p, no, "");
    int fd = buf ? open(p, O_RDONLY) : -1;
    if (fd >= 0) {
        up_scan_t sc;
        up_scan_init(&sc);
        int n;
        bool whole = true;
        while ((n = read(fd, buf, 512)) > 0) {
            up_scan_feed(&sc, buf, (size_t)n);
            if (seq && *seq != want) { whole = false; break; }
        }
        close(fd);
        if (whole) {
            up_scan_end(&sc);
            d->rows = sc.rows; d->partial = sc.partial;
            memcpy(d->first, sc.first, sizeof d->first); memcpy(d->last, sc.last, sizeof d->last);
        }
    }
    free(buf);
    d->loaded = true;
    return true;
}

// Card reads for the Logs screen run in a short-lived task, so the display never waits.
static upload_log_detail_t s_det;                       // guarded by s_lock
static volatile unsigned s_det_seq, s_det_done;         // request counter / last one answered
static volatile bool s_want_scan, s_logs_task;

static void logs_task(void *arg) {
    (void)arg;
    upload_log_detail_t *d = malloc(sizeof *d);
    for (;;) {
        portENTER_CRITICAL(&s_lock);
        bool scan = s_want_scan;
        unsigned seq = s_det_seq;
        bool det = seq != s_det_done;
        int no = s_det.no;
        s_want_scan = false;
        if (!scan && !det) s_logs_task = false;
        portEXIT_CRITICAL(&s_lock);
        if (!scan && !det) break;
        if (scan) cat_refresh();
        if (!det) continue;
        if (d) fill_detail(d, no, !s_busy, &s_det_seq, seq);   // rows are not counted during an upload
        portENTER_CRITICAL(&s_lock);
        if (s_det_seq == seq) {
            if (d) s_det = *d;
            s_det.loaded = true;
            s_det_done = seq;
        }
        portEXIT_CRITICAL(&s_lock);
    }
    free(d);
    vTaskDelete(NULL);
}
static void logs_kick(void) {
    portENTER_CRITICAL(&s_lock);
    bool start = !s_logs_task;
    s_logs_task = true;
    portEXIT_CRITICAL(&s_lock);
    if (start && xTaskCreate(logs_task, "logs", 4096, NULL, 2, NULL) != pdPASS) {
        portENTER_CRITICAL(&s_lock); s_logs_task = false; portEXIT_CRITICAL(&s_lock);
    }
}

void upload_logs_refresh(void) {
    if (!storage_present()) return;
    s_want_scan = true;
    logs_kick();
}

void upload_log_open(int no) {
    if (!storage_present()) return;
    portENTER_CRITICAL(&s_lock);
    memset(&s_det, 0, sizeof s_det);
    s_det.no = no; s_det.rows = -1;
    s_det_seq++;
    portEXIT_CRITICAL(&s_lock);
    logs_kick();
}

void upload_log_detail(upload_log_detail_t *out) {
    portENTER_CRITICAL(&s_lock); *out = s_det; portEXIT_CRITICAL(&s_lock);
    upload_log_t e;                                     // size and states come from the live list
    if (!cat_get(out->no, &e)) return;
    out->bytes = e.bytes;
    for (int s = 0; s < UP_SVC_COUNT; s++) out->svc[s].state = e.st[s];
}

// ---- host messages ----
void upload_emit_status(void) {
    static const char *const st[] = { "idle", "wifi", "sending", "done", "failed" };
    static const char *const sv[] = { "nokey", "ready", "sending", "done", "failed" };
    if (!s_busy) rescan();
    upload_status_t u; upload_status(&u);
    char line[360], q[48];
    sigil_json_quote(q, sizeof q, u.msg);
    int nets = 0;
    for (int i = 0; i < MAX_NETS; i++) nets += c_ssid[i][0] != 0;
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"upload\",\"state\":\"%s\",\"wifi\":%s,\"nets\":%d,\"pending\":%d,\"failed_files\":%d",
                     st[u.state % 5], u.wifi_set ? "true" : "false", nets, u.pending, u.failed_files);
    for (int i = 0; i < UP_SVC_COUNT; i++)
        n += snprintf(line + n, sizeof line - n, ",\"%s\":{\"state\":\"%s\",\"sent\":%u,\"failed\":%u}",
                      SVC_NAME[i], sv[u.svc[i] % 5], u.sent[i], u.failed[i]);
    n += snprintf(line + n, sizeof line - n, ",\"heap\":%u,\"msg\":%s}\n", (unsigned)esp_get_free_heap_size(), q);
    if (H.emit) H.emit(line, n);
}

static void emit_result(int svc, int no, const char *result, int http, const char *detail) {
    char line[256], q[120];
    sigil_json_quote(q, sizeof q, detail);
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"upload\",\"svc\":\"%s\",\"file\":%d,\"result\":\"%s\",\"http\":%d,\"msg\":%s}\n",
                     SVC_NAME[svc], no, result, http, q);
    if (H.emit) H.emit(line, n);
}

static const char *const LOGST[] = { "waiting", "sent", "error", "nokey", "empty" };

void upload_emit_logs(void) {
    cat_refresh();
    upload_logs_sum_t sum;
    upload_log_t e;
    char line[176];
    upload_logs(0, NULL, 0, &sum);
    for (int i = sum.total - 1, k = 0; i >= 0; i--, k++) {              // oldest first
        if (upload_logs(i, &e, 1, NULL) != 1) continue;
        int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"log\",\"file\":%d,\"bytes\":%u", e.no, (unsigned)e.bytes);
        for (int s = 0; s < UP_SVC_COUNT; s++)
            n += snprintf(line + n, sizeof line - n, ",\"%s\":\"%s\"", SVC_NAME[s], LOGST[e.st[s] % 5]);
        n += snprintf(line + n, sizeof line - n, "}\n");
        if (H.emit) H.emit(line, n);
        if (k % 8 == 7) vTaskDelay(pdMS_TO_TICKS(100));                  // no faster than the serial port drains
    }
    upload_logs(0, NULL, 0, &sum);
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"logs\",\"files\":%d,\"sent\":%d,\"errors\":%d,\"waiting\":%d}\n",
                     sum.total, sum.sent, sum.errors, sum.waiting);
    if (H.emit) H.emit(line, n);
}

// Appends ,"key":"value" with the value escaped; drops the pair if it does not fit.
static int add_str(char *line, int n, size_t cap, const char *key, const char *val) {
    char q[220];
    if (sigil_json_quote(q, sizeof q, val) < 0) return n;
    int m = snprintf(line + n, cap - n, ",\"%s\":%s", key, q);
    return m > 0 && (size_t)(n + m) < cap ? n + m : n;
}

void upload_emit_log(int no) {
    static upload_log_detail_t d;                       // only the command task calls this
    static char line[1200];
    cat_refresh();
    int n;
    if (!fill_detail(&d, no, !s_busy, NULL, 0)) {
        n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"log\",\"file\":%d,\"err\":\"no such file\"}\n", no);
        if (H.emit) H.emit(line, n);
        return;
    }
    const size_t cap = sizeof line - 8;                 // room to close the record
    n = snprintf(line, cap, SIGIL_PREFIX "{\"t\":\"log\",\"file\":%d,\"bytes\":%u", no, (unsigned)d.bytes);
    if (d.rows >= 0) {
        n += snprintf(line + n, cap - n, ",\"rows\":%ld,\"partial\":%s", d.rows, d.partial ? "true" : "false");
        n = add_str(line, n, cap, "first", d.first);
        n = add_str(line, n, cap, "last", d.last);
    }
    for (int s = 0; s < UP_SVC_COUNT; s++) {
        int st = d.svc[s].state % 5;
        n += snprintf(line + n, cap - n, ",\"%s\":{\"state\":\"%s\"", SVC_NAME[s], LOGST[st]);
        if (st == UPLOG_ERROR) {
            n += snprintf(line + n, cap - n, ",\"http\":%d", d.svc[s].http);
            n = add_str(line, n, cap, "result", d.svc[s].result);
            n = add_str(line, n, cap, "msg", d.svc[s].msg);
        }
        if ((st == UPLOG_ERROR || st == UPLOG_SENT) && d.svc[s].when[0]) n = add_str(line, n, cap, "when", d.svc[s].when);
        n += snprintf(line + n, sizeof line - n, "}");
    }
    n += snprintf(line + n, sizeof line - n, "}\n");
    if (H.emit) H.emit(line, n);
}

// `logget <no> [offset]`: send one log file's bytes to the host, a window at a time, so Rune can
// copy a drive's files off the card over Bluetooth at the end of a run. Each call sends up to
// LOGGET_WINDOW bytes from `offset` as {"t":"logchunk","file":N,"o":from,"e":to,"d":text} lines
// (whole rows, so no UTF-8 character is split), then {"t":"logpart","file":N,"next":at,"size":S}.
// The host asks again from `next` until next == size; a chunk the link dropped shows as a gap
// and is asked for again from there. Asked from offset 0 while the board is still writing that
// file, it closes the file first so the copy is complete (the next row starts a new file).
#define LOGGET_WINDOW  (24 * 1024)
#define LOGGET_CHUNK   440
#define LOGGET_GAP_MS  50                               // lets the serial port and the BLE queue drain
void upload_emit_log_get(int no, long off) {
    static char raw[LOGGET_CHUNK + 1];
    static char q[LOGGET_CHUNK * 2 + 8];
    static char line[LOGGET_CHUNK * 2 + 120];
    char p[72];
    int n;
    if (!storage_present()) {
        n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"logpart\",\"file\":%d,\"err\":\"no card\"}\n", no);
        if (H.emit) H.emit(line, n);
        return;
    }
    int state, cur; unsigned rows;
    storage_status(&state, &cur, &rows);
    if (off == 0 && state == STORAGE_LOGGING && cur == no) storage_close_wait();
    log_path(p, sizeof p, no, "");
    int fd = open(p, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        if (fd >= 0) close(fd);
        n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"logpart\",\"file\":%d,\"err\":\"no such file\"}\n", no);
        if (H.emit) H.emit(line, n);
        return;
    }
    long size = (long)st.st_size;
    if (off < 0 || off > size) off = size;
    if (off > 0) lseek(fd, off, SEEK_SET);
    long end = off + LOGGET_WINDOW < size ? off + LOGGET_WINDOW : size;
    while (off < end) {
        int want = end - off < LOGGET_CHUNK ? (int)(end - off) : LOGGET_CHUNK;
        int got = read(fd, raw, want);
        if (got <= 0) break;
        int keep = got;
        if (off + got < size) {                         // end on a row boundary
            while (keep > 0 && raw[keep - 1] != '\n') keep--;
            if (keep == 0) keep = got;                  // a row longer than a chunk: send it as is
        }
        if (keep < got) lseek(fd, off + keep, SEEK_SET);
        raw[keep] = 0;
        if (memchr(raw, 0, keep)) {                     // a zero byte (unflushed tail): stop at it
            keep = (int)strlen(raw);
            if (keep == 0) { end = off; break; }
        }
        if (sigil_json_quote(q, sizeof q, raw) < 0) break;
        n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"logchunk\",\"file\":%d,\"o\":%ld,\"e\":%ld,\"d\":%s}\n",
                     no, off, off + keep, q);
        if (H.emit && n > 0 && n < (int)sizeof line) H.emit(line, n);
        off += keep;
        vTaskDelay(pdMS_TO_TICKS(LOGGET_GAP_MS));
    }
    close(fd);
    n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"logpart\",\"file\":%d,\"next\":%ld,\"size\":%ld}\n", no, off, size);
    if (H.emit) H.emit(line, n);
}

// ---- settings ----
static int field_of(const char *key) {
    for (size_t i = 0; i < NFIELD; i++) if (!strcmp(key, FIELD[i].key)) return (int)i;
    return -1;
}

// Settings live in one plain text file on the SD card, /sigil/upload.txt, as key=value
// lines. They are never compiled into the firmware or kept in the board's flash, so they
// travel with the card. The file can be edited on a PC or written with `set`.
static bool save_settings(void) {
    FILE *f = fopen(CFGFILE, "w");
    if (!f) return false;
    fputs("# sigil-sense upload settings. Keep this file private.\n", f);
    for (size_t i = 0; i < NFIELD; i++) if (FIELD[i].buf[0]) fprintf(f, "%s=%s\n", FIELD[i].key, FIELD[i].buf);
    bool ok = !ferror(f);
    return fclose(f) == 0 && ok;
}

int upload_set(const char *key, const char *value) {
    int i = field_of(key);
    if (i < 0) return 0;
    if (s_busy || !storage_present() || strlen(value) >= FIELD[i].cap || strpbrk(value, "\r\n")) return -1;
    strlcpy(FIELD[i].buf, value, FIELD[i].cap);
    bool ok = save_settings();
    refresh_settings();
    portENTER_CRITICAL(&s_lock); S.state = UPLOAD_IDLE; portEXIT_CRITICAL(&s_lock);   // drop an old result line
    rescan();
    return ok ? 1 : -1;
}

static void load_settings(void) {
    FILE *f = fopen(CFGFILE, "r");
    if (!f) return;
    char line[220];
    while (fgets(line, sizeof line, f)) {
        const char *k, *v;
        if (!up_parse_kv(line, &k, &v)) continue;
        int i = field_of(k);
        if (i >= 0 && strlen(v) < FIELD[i].cap) strlcpy(FIELD[i].buf, v, FIELD[i].cap);
    }
    fclose(f);
}

// ---- Wi-Fi ----
#define BIT_IP   1
#define BIT_FAIL 2
static EventGroupHandle_t s_ev;
static volatile bool s_joining;
static volatile int s_tries, s_reason;

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) { xEventGroupSetBits(s_ev, BIT_IP); return; }
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED && s_joining) {
        s_reason = ((wifi_event_sta_disconnected_t *)data)->reason;
        // A network that is not there fails at once; anything else gets three attempts.
        if (s_reason != WIFI_REASON_NO_AP_FOUND && ++s_tries < 3) esp_wifi_connect();
        else xEventGroupSetBits(s_ev, BIT_FAIL);
    }
}

static bool wifi_join(void) {
    if (!s_ev) {                                            // first run: event handlers (the station's
        s_ev = xEventGroupCreate();                         // interface is made at boot, see app_main)
        if (!s_ev) return false;
        esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_event, NULL);
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL);
    }
    // Saved networks are tried in order; the first one that gives an address wins.
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) return false;
    // The list is gone through twice: a phone hotspot is easily missed by a single scan.
    for (int k = 0; k < 2 * MAX_NETS; k++) {
        int i = k % MAX_NETS;
        if (!c_ssid[i][0]) continue;
        wifi_config_t wc = {0};
        strlcpy((char *)wc.sta.ssid, c_ssid[i], sizeof wc.sta.ssid);
        strlcpy((char *)wc.sta.password, c_pass[i], sizeof wc.sta.password);
        wc.sta.scan_method = WIFI_FAST_SCAN;             // stop at the first match: a two-band sweep is slow
        portENTER_CRITICAL(&s_lock); strlcpy(S.ssid, c_ssid[i], sizeof S.ssid); portEXIT_CRITICAL(&s_lock);
        xEventGroupClearBits(s_ev, BIT_IP | BIT_FAIL);
        s_tries = 0; s_reason = 0; s_joining = true;
        esp_err_t e = esp_wifi_set_config(WIFI_IF_STA, &wc);
        if (e == ESP_OK) e = esp_wifi_connect();
        EventBits_t b = e == ESP_OK ? xEventGroupWaitBits(s_ev, BIT_IP | BIT_FAIL, pdFALSE, pdFALSE, pdMS_TO_TICKS(40000)) : 0;
        if (e != ESP_OK) s_reason = -(int)(e & 0xFFFF);
        char line[96];                                      // which network (by position), never its name
        int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"upload\",\"net\":%d,\"joined\":%s,\"reason\":%d}\n",
                         i + 1, (b & BIT_IP) ? "true" : "false", (b & BIT_IP) ? 0 : s_reason);
        if (H.emit) H.emit(line, n);
        if (b & BIT_IP) return true;
        s_joining = false;
        esp_wifi_disconnect();
        vTaskDelay(pdMS_TO_TICKS(1000));                    // let the last disconnect event pass
    }
    return false;
}

bool upload_saved_net(int i, char *ssid, size_t sc, char *pass, size_t pc) {
    if (i < 0 || i >= MAX_NETS || !c_ssid[i][0]) return false;
    strlcpy(ssid, c_ssid[i], sc); strlcpy(pass, c_pass[i], pc);
    return true;
}

static void wifi_leave(void) {
    s_joining = false;
    esp_wifi_disconnect();
    esp_wifi_set_mode(WIFI_MODE_NULL);
}

// ---- one file to one service ----
static bool write_all(esp_http_client_handle_t c, const char *p, int len) {
    while (len > 0) {
        int w = esp_http_client_write(c, p, len);
        if (w <= 0) return false;
        p += w; len -= w;
    }
    return true;
}

static up_result_t send_file(int svc, int no, int *http, char *detail, size_t dcap, int *wait_s) {
    char path[64], name[32], head[220], tail[64], auth[300];
    *http = 0; detail[0] = 0;
    log_path(path, sizeof path, no, "");
    snprintf(name, sizeof name, "sigil_%04d.csv", no);
    struct stat st;
    if (stat(path, &st) != 0) { strlcpy(detail, "file missing", dcap); return UP_R_FAIL; }
    if (svc == UP_WARDRIFT && st.st_size > UP_WARDRIFT_MAX_BYTES) { strlcpy(detail, "over 10 MiB", dcap); return UP_R_TOOBIG; }

    bool multipart = svc != UP_WARDRIFT;                    // Wardrift takes the CSV as the raw body
    int hn = multipart ? up_multipart_head(head, sizeof head, name) : 0;
    int tn = multipart ? up_multipart_tail(tail, sizeof tail) : 0;
    if (hn < 0 || tn < 0) return UP_R_FAIL;

    FILE *f = fopen(path, "r");
    char *buf = malloc(1024), *body = malloc(512);
    esp_http_client_config_t cfg = {
        .url = SVC_URL[svc], .method = HTTP_METHOD_POST, .timeout_ms = 60000,
        .crt_bundle_attach = esp_crt_bundle_attach,         // servers are checked against the CA bundle
        .user_agent = UA, .buffer_size_tx = 2048,
    };
    esp_http_client_handle_t c = (f && buf && body) ? esp_http_client_init(&cfg) : NULL;
    up_result_t r = UP_R_FAIL;
    if (!c) { strlcpy(detail, "out of memory", dcap); goto out; }

    esp_http_client_set_header(c, "Accept", "application/json");
    esp_http_client_set_header(c, "Content-Type", multipart ? "multipart/form-data; boundary=" UP_BOUNDARY : "text/csv");
    if (svc == UP_WIGLE) {
        if (up_basic_auth(auth, sizeof auth, c_wname, c_wtoken) < 0) { strlcpy(detail, "key too long", dcap); goto out; }
        esp_http_client_set_header(c, "Authorization", auth);
    } else {
        esp_http_client_set_header(c, "X-API-Key", svc == UP_WDG ? c_wdg : c_wdr);
        if (svc == UP_WARDRIFT) esp_http_client_set_header(c, "X-File-Name", name);
    }

    esp_err_t e = esp_http_client_open(c, hn + (int)st.st_size + tn);
    if (e != ESP_OK) { snprintf(detail, dcap, "connect: %s", esp_err_to_name(e)); goto out; }
    bool ok = !hn || write_all(c, head, hn);
    long done = 0;
    int last_pct = -1;
    while (ok && done < st.st_size) {
        size_t n = fread(buf, 1, 1024, f);
        if (!n) break;
        ok = write_all(c, buf, (int)n);
        done += (long)n;
        int pct = (int)(done * 100 / (st.st_size ? st.st_size : 1));
        if (pct != last_pct) {
            char m[20];
            snprintf(m, sizeof m, "%04d %s %d%%", no % 10000, SVC_SHORT[svc], pct);
            set_msg(m);
            last_pct = pct;
        }
    }
    ok = ok && done == st.st_size && (!tn || write_all(c, tail, tn));
    if (!ok) { strlcpy(detail, "connection lost while sending", dcap); goto out; }
    if (esp_http_client_fetch_headers(c) < 0) { strlcpy(detail, "no reply", dcap); goto out; }
    *http = esp_http_client_get_status_code(c);
    int bn = esp_http_client_read_response(c, body, 511);
    body[bn > 0 ? bn : 0] = 0;
    r = up_classify(svc, *http, body);
    if (r == UP_R_WAIT) *wait_s = up_retry_after(body);
    up_body_message(body, detail, dcap);
out:
    if (c) { esp_http_client_close(c); esp_http_client_cleanup(c); }
    if (f) fclose(f);
    free(buf); free(body);
    return r;
}

// Asks a service who the key belongs to. Proves the Wi-Fi, the secure connection and
// the key without sending any data. Wardrift has no such request, so it is not checked.
static void test_key(int svc) {
    static const char *const url[] = { "https://api.wigle.net/api/v2/profile/user", "https://wdgwars.pl/api/me" };
    char auth[300], line[160];
    esp_http_client_config_t cfg = { .url = url[svc], .method = HTTP_METHOD_GET, .timeout_ms = 30000,
        .crt_bundle_attach = esp_crt_bundle_attach, .user_agent = UA, .buffer_size_tx = 2048 };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    int http = 0;
    esp_err_t e = ESP_FAIL;
    if (c) {
        esp_http_client_set_header(c, "Accept", "application/json");
        if (svc == UP_WIGLE) { up_basic_auth(auth, sizeof auth, c_wname, c_wtoken); esp_http_client_set_header(c, "Authorization", auth); }
        else esp_http_client_set_header(c, "X-API-Key", c_wdg);
        e = esp_http_client_open(c, 0);
        if (e == ESP_OK && esp_http_client_fetch_headers(c) >= 0) http = esp_http_client_get_status_code(c);
        esp_http_client_close(c); esp_http_client_cleanup(c);
    }
    bool ok = http == 200;
    portENTER_CRITICAL(&s_lock); S.svc[svc] = ok ? UPSVC_READY : UPSVC_FAILED; portEXIT_CRITICAL(&s_lock);
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"upload\",\"test\":\"%s\",\"key_ok\":%s,\"http\":%d,\"err\":\"%s\"}\n",
                     SVC_NAME[svc], ok ? "true" : "false", http, e == ESP_OK ? "" : esp_err_to_name(e));
    if (H.emit) H.emit(line, n);
}

// uploads.json records that a service has the file; a failed attempt is recorded instead,
// saying what went wrong, until a later run succeeds.
static void mark_result(int no, int svc, bool ok, const char *result, int http, const char *detail) {
    char when[32] = "";
    if (H.now) H.now(when, sizeof when);
    db_lock(); db_load();
    updb_file_t *cur = updb_get(&s_db, no, false);
    if (ok || !cur || cur->svc[svc].state != UPDB_SENT) {   // a failed resend does not undo a success
        updb_set(&s_db, no, svc, ok, when, result, http, detail);
        db_save();
    }
    db_unlock();
    cat_mark(no, svc, ok);
}

static void run(void *arg) {
    unsigned mask = (unsigned)(uintptr_t)arg;
    bool test = mask & MASK_TEST, retry = mask & MASK_RETRY;
    int *nos = malloc(MAX_FILES * sizeof *nos);
    int total_ok = 0, total_bad = 0;
    bool joined = false;

    portENTER_CRITICAL(&s_lock);
    S.state = UPLOAD_WIFI; strlcpy(S.msg, "JOINING WIFI", sizeof S.msg);
    for (int i = 0; i < UP_SVC_COUNT; i++) { S.sent[i] = S.failed[i] = 0; S.svc[i] = has_key(i) ? UPSVC_READY : UPSVC_NOKEY; }
    portEXIT_CRITICAL(&s_lock);
    upload_emit_status();

    if (H.radio) H.radio(true);
    storage_close_wait();                                   // the session's file has to be complete on the card
    int n = nos && !test ? scan_pending(mask, retry, true, nos, MAX_FILES) : 0;
    if (s_only_file > 0) {                                  // one file only (upload <service> <n>)
        int k = 0;
        for (int i = 0; i < n; i++) if (nos[i] == s_only_file) nos[k++] = nos[i];
        n = k;
    }
    if (n == 0 && !test) { set_state(UPLOAD_DONE, retry ? "NOTHING TO RETRY" : "NOTHING TO SEND"); goto out; }
    joined = wifi_join();
    if (!joined) { set_state(UPLOAD_FAILED, "WIFI FAILED"); goto out; }
    if (test) {
        set_msg("CHECKING KEYS");
        bool all = true;
        for (int svc = 0; svc <= UP_WDG; svc++) {
            if (!(mask >> svc & 1)) continue;
            test_key(svc);
            if (S.svc[svc] == UPSVC_FAILED) all = false;
        }
        set_state(all ? UPLOAD_DONE : UPLOAD_FAILED, all ? "WIFI + KEYS OK" : "KEY CHECK FAILED");
        goto out;
    }

    portENTER_CRITICAL(&s_lock); S.state = UPLOAD_SENDING; portEXIT_CRITICAL(&s_lock);
    for (int svc = 0; svc < UP_SVC_COUNT; svc++) {
        if (!(mask >> svc & 1)) continue;
        portENTER_CRITICAL(&s_lock); S.svc[svc] = UPSVC_SENDING; portEXIT_CRITICAL(&s_lock);
        int ok = 0, bad = 0;
        for (int i = 0; i < n; i++) {
            if (sent_to(nos[i], svc)) continue;
            if (retry && !failed_at(nos[i], svc)) continue;   // this service did not fail on it
            int http, wait_s = 0; char detail[100];
            up_result_t r = send_file(svc, nos[i], &http, detail, sizeof detail, &wait_s);
            // A service that asks us to slow down gets its pause, then the same file again.
            for (int tries = 0; r == UP_R_WAIT && tries < 4; tries++) {
                emit_result(svc, nos[i], "wait", http, detail);
                for (int left = wait_s + 2; left > 0; left--) {
                    char m[20];
                    snprintf(m, sizeof m, "%s WAIT %dS", SVC_SHORT[svc], left);
                    set_msg(m);
                    vTaskDelay(pdMS_TO_TICKS(1000));
                }
                r = send_file(svc, nos[i], &http, detail, sizeof detail, &wait_s);
            }
            static const char *const rn[] = { "ok", "duplicate", "bad_key", "too_big", "failed", "rate_limited" };
            emit_result(svc, nos[i], rn[r], http, detail);
            bool good = r == UP_R_OK || r == UP_R_DUP;
            mark_result(nos[i], svc, good, rn[r], http, detail);
            if (good) ok++; else bad++;
            portENTER_CRITICAL(&s_lock); S.sent[svc] = (uint16_t)ok; S.failed[svc] = (uint16_t)bad; portEXIT_CRITICAL(&s_lock);
            if (r == UP_R_AUTH) break;                      // the key is wrong: the rest would fail the same way
        }
        portENTER_CRITICAL(&s_lock); S.svc[svc] = bad ? UPSVC_FAILED : UPSVC_DONE; portEXIT_CRITICAL(&s_lock);
        total_ok += ok; total_bad += bad;
    }
    char m[20];
    snprintf(m, sizeof m, "SENT %d FAIL %d", total_ok, total_bad);
    set_state(total_bad ? UPLOAD_FAILED : UPLOAD_DONE, m);
out:
    if (joined || s_joining) wifi_leave();
    if (H.radio) H.radio(false);
    free(nos);
    rescan();
    s_only_file = 0;
    s_busy = false;
    upload_emit_status();
    vTaskDelete(NULL);
}

bool upload_start_file(unsigned mask, int no) {
    if (s_busy || no <= 0) return false;
    s_only_file = no;
    if (upload_start(mask)) return true;
    s_only_file = 0;
    return false;
}

bool upload_start(unsigned mask) {
    if (s_busy) return false;
    unsigned have = key_mask(), flags = mask & (MASK_TEST | MASK_RETRY);
    mask &= ~(MASK_TEST | MASK_RETRY);
    mask = mask ? mask & have : have;
    const char *why = NULL;
    if (!storage_present()) why = "NO SD CARD";
    else if (!have_net()) why = "SET WIFI FIRST";
    else if (!mask) why = "NO KEYS SET";
    if (why) { set_state(UPLOAD_FAILED, why); return false; }
    s_busy = true;
    if (xTaskCreate(run, "upload", 10240, (void *)(uintptr_t)(mask | flags), 3, NULL) != pdPASS) {
        s_busy = false;
        set_state(UPLOAD_FAILED, "OUT OF MEMORY");
        return false;
    }
    return true;
}

void upload_init(const upload_hooks_t *hooks) {
    H = *hooks;
    if (storage_present()) load_settings();
    refresh_settings();
    rescan();
}

// ---- deleting a saved session ----
int upload_log_delete(int no) {
    if (!storage_present()) return UPDEL_NOCARD;
    if (s_busy) return UPDEL_BUSY;                      // an upload may be reading this file
    char p[72]; struct stat st;
    log_path(p, sizeof p, no, "");
    if (stat(p, &st) != 0) return UPDEL_MISSING;
    int state, cur; unsigned rows;
    storage_status(&state, &cur, &rows);
    if (state == STORAGE_LOGGING && cur == no) storage_close_now();   // stop writing to it first
    bool ok = unlink(p) == 0;
    for (int svc = 0; svc < UP_SVC_COUNT; svc++) {      // its sent / failed markers
        marker_path(p, sizeof p, no, svc, false); unlink(p);
        marker_path(p, sizeof p, no, svc, true);  unlink(p);
    }
    log_path(p, sizeof p, no, ".node"); unlink(p);      // and the "written as a node" marker
    db_lock(); db_load();                               // and its receipts
    if (updb_get(&s_db, no, false)) { updb_remove(&s_db, no); db_save(); }
    db_unlock();
    portENTER_CRITICAL(&s_lock);                        // drop it from the list at once
    for (int i = 0; i < s_ncat; i++) {
        if (s_cat[i].no != no) continue;
        memmove(&s_cat[i], &s_cat[i + 1], (s_ncat - i - 1) * sizeof *s_cat);
        s_ncat--;
        break;
    }
    portEXIT_CRITICAL(&s_lock);
    upload_logs_refresh();                              // and re-read the card behind it
    return ok ? UPDEL_OK : UPDEL_FAILED;
}

void upload_emit_log_delete(int no) {
    static const char *const why[] = { "", "upload running", "no card", "no such file", "delete failed" };
    int r = upload_log_delete(no);
    char line[120];
    int n = snprintf(line, sizeof line, SIGIL_PREFIX "{\"t\":\"logdel\",\"no\":%d,\"ok\":%s%s%s%s}\n",
                     no, r == UPDEL_OK ? "true" : "false", r ? ",\"why\":\"" : "", r ? why[r] : "", r ? "\"" : "");
    if (H.emit) H.emit(line, n);
}
#endif
