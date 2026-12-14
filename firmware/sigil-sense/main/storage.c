#include "storage.h"
#include "upload_fmt.h"

#ifndef SIGIL_SD_CS
#define SIGIL_SD_CS -1
#endif

// SD card on the shared SPI bus (sd_cs) or on SDMMC (periph sdmmc=<clk>:<cmd>:<d0>, 1-bit).
#if SIGIL_SD_CS < 0 && !defined(SIGIL_SD_MMC_CLK)
void storage_start(const char *m, const char *f) { (void)m; (void)f; }
void storage_log(bool b, const char *mac, const char *n, const char *e, int c, int r, const sigil_gps_t *g) {
    (void)b; (void)mac; (void)n; (void)e; (void)c; (void)r; (void)g; }
void storage_set_enabled(bool on) { (void)on; }
bool storage_enabled(void) { return false; }
void storage_new_file(void) {}
unsigned storage_repeats_skipped(void) { return 0; }
void storage_set_node(bool node) { (void)node; }
void storage_status(int *s, int *f, unsigned *r) { *s = STORAGE_NONE; *f = 0; *r = 0; }
void storage_last_row(char *out, size_t cap) { if (cap) out[0] = 0; }
bool storage_present(void) { return false; }
int storage_fat_drive(void) { return 0; }
void storage_close_wait(void) {}
void storage_close_now(void) {}
void storage_lora(const char *row) { (void)row; }
void storage_detect(const char *row) { (void)row; }
#else

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "diskio_sdmmc.h"
#ifdef SIGIL_SD_MMC_CLK
#include "driver/sdmmc_host.h"
#endif
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "wigle.h"
#include "logdedup.h"

#define MOUNT "/sd"
#define LOGDIR MOUNT "/sigil"         // our own folder; other firmware's files are left alone

typedef struct {
    bool ble; char mac[18]; char name[33]; const char *enc; int16_t ch, rssi; sigil_gps_t g;
} rec_t;

static const char *TAG = "storage";
static QueueHandle_t s_q;
static volatile int s_state = STORAGE_NONE;
static volatile bool s_enabled = true, s_rotate;
static volatile int s_file_no;
static volatile unsigned s_rows;
static char s_model[32], s_fw[24];
static char s_last[256];
static int s_drive;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;

// ---- duplicate suppression (logdedup.h: the Biscuit's rule) ----
// One table per drive. A drive starts at boot, at every start (storage_new_file) and after
// STORAGE_DRIVE_GAP_S with no usable sighting (parked, GPS lost). With PSRAM the table holds
// ~49k devices before it starts over; without, ~1.5k.
#ifndef STORAGE_DRIVE_GAP_S
#define STORAGE_DRIVE_GAP_S (30 * 60)
#endif
static logdedup_t s_dd;
static portMUX_TYPE s_dd_lock = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_dd_reset;
static int64_t s_dd_last_us;
static volatile unsigned s_dd_skipped;                  // sightings not logged as repeats this drive

static void dedup_start(void) {
    uint32_t cap = 65536;                                   // 1 MB of PSRAM
    logdedup_ent_t *t = heap_caps_malloc(cap * sizeof *t, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!t) { cap = 2048; t = heap_caps_malloc(cap * sizeof *t, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT); }   // no PSRAM: 32 KB, leaving room for Wi-Fi and TLS
    if (!t) { cap = 0; ESP_LOGW(TAG, "no memory for the repeat filter: every sighting is logged"); }
    else ESP_LOGI(TAG, "repeat filter: %u devices per drive", (unsigned)(cap - cap / 4));
    logdedup_init(&s_dd, t, cap);
    static const esp_mac_type_t kinds[] = { ESP_MAC_WIFI_STA, ESP_MAC_WIFI_SOFTAP, ESP_MAC_BT, ESP_MAC_BASE };
    for (size_t i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        uint8_t m[6];
        if (esp_read_mac(m, kinds[i]) == ESP_OK) logdedup_add_own(&s_dd, m);
    }
}

static int next_file_no(void) {
    int max = 0;
    DIR *d = opendir(LOGDIR);
    if (!d) return 1;
    for (struct dirent *e; (e = readdir(d));) {
        int n;
        if (sscanf(e->d_name, "sigil_%d.csv", &n) == 1 || sscanf(e->d_name, "SIGIL_%d.CSV", &n) == 1)
            if (n > max) max = n;
    }
    closedir(d);
    return max + 1;
}

static volatile bool s_node;                            // the board is a cluster node (storage_set_node)
static void writer(void *arg) {
    (void)arg;
    FILE *f = NULL;
    rec_t r;
    char line[256];
    TickType_t last_sync = xTaskGetTickCount();
    bool dirty = false;
    long bytes = 0;                                         // size of the open file
    bool marked = false;                                    // the open file has its .node marker
    for (;;) {
        bool got = xQueueReceive(s_q, &r, pdMS_TO_TICKS(1000)) == pdTRUE;
        if (s_rotate || !s_enabled) {
            if (f) { fclose(f); f = NULL; if (s_state == STORAGE_LOGGING) s_state = STORAGE_READY; }
            s_rotate = false;
        }
        if (got && s_enabled && s_state != STORAGE_ERROR) {
            int n = wigle_row(line, sizeof line, r.ble, r.mac, r.name, r.enc, r.ch, r.rssi, &r.g);
            if (n > 0) {
                if (!f) {                                   // first row of a session: create the file
                    char path[48], head[400];
                    int no = next_file_no();
                    snprintf(path, sizeof path, LOGDIR "/sigil_%04d.csv", no);
                    f = fopen(path, "w");
                    int hn = wigle_header(head, sizeof head, s_model, s_fw);
                    if (!f || hn < 0 || fwrite(head, 1, hn, f) != (size_t)hn) {
                        ESP_LOGE(TAG, "cannot create %s (errno %d)", path, errno);
                        if (f) { fclose(f); f = NULL; }
                        s_state = STORAGE_ERROR;
                        continue;
                    }
                    s_file_no = no; s_rows = 0; s_state = STORAGE_LOGGING;
                    bytes = hn; marked = false;
                }
                if (fwrite(line, 1, n, f) != (size_t)n) {
                    ESP_LOGE(TAG, "write failed");
                    fclose(f); f = NULL; s_state = STORAGE_ERROR;
                    continue;
                }
                s_rows++; dirty = true;
                bytes += n;
                if (s_node && !marked) {                    // rows written as a node: mark the file
                    char mp[56];
                    snprintf(mp, sizeof mp, LOGDIR "/sigil_%04d.csv.node", s_file_no);
                    FILE *m = fopen(mp, "w");
                    if (m) { fclose(m); marked = true; }
                }
                if (bytes >= SIGIL_LOG_SPLIT_BYTES) {           // full: the next row starts the next part
                    fflush(f); fsync(fileno(f)); fclose(f); f = NULL; dirty = false;
                    ESP_LOGI(TAG, "log %04d reached %ld bytes: continuing in a new file", s_file_no, bytes);
                }
                portENTER_CRITICAL(&s_lock); memcpy(s_last, line, n); s_last[n > 0 ? n - 1 : 0] = 0; portEXIT_CRITICAL(&s_lock);
            }
        }
        // Push data to the card every few seconds so pulling power loses very little.
        if (f && dirty && xTaskGetTickCount() - last_sync > pdMS_TO_TICKS(5000)) {
            fflush(f); fsync(fileno(f));
            dirty = false; last_sync = xTaskGetTickCount();
        }
    }
}

void storage_start(const char *model, const char *fw) {
    strlcpy(s_model, model, sizeof s_model);
    strlcpy(s_fw, fw, sizeof s_fw);
    esp_vfs_fat_sdmmc_mount_config_t mc = { .format_if_mount_failed = false, .max_files = 5 };
    sdmmc_card_t *card;
#ifdef SIGIL_SD_MMC_CLK
    // SDMMC host, 1-bit (Wio Tracker L2: CLK/CMD/D0 only). The S3 routes SDMMC through the GPIO
    // matrix, so any pins work. Default speed (20 MHz): the card's rail comes up just before.
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = SIGIL_SD_MMC_CLK;
    slot.cmd = SIGIL_SD_MMC_CMD;
    slot.d0 = SIGIL_SD_MMC_D0;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    esp_err_t e = esp_vfs_fat_sdmmc_mount(MOUNT, &host, &slot, &mc, &card);
#else
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = SIGIL_SD_CS;
    slot.host_id = SPI2_HOST;
    esp_err_t e = esp_vfs_fat_sdspi_mount(MOUNT, &host, &slot, &mc, &card);
#endif
    if (e != ESP_OK) { ESP_LOGW(TAG, "no usable SD card (%s)", esp_err_to_name(e)); return; }
    int drv = ff_diskio_get_pdrv_card(card);
    s_drive = drv == 0xff ? 0 : drv;
    mkdir(LOGDIR, 0775);
    dedup_start();
    s_q = xQueueCreate(48, sizeof(rec_t));
    if (!s_q) return;
    s_state = STORAGE_READY;
    xTaskCreate(writer, "sdlog", 6144, NULL, 3, NULL);
}

// ---- side logs: LoRa packets and anti-surveillance detections ----
// Each has its own folder under sigil/ so uploads never pick them up, and one numbered file
// per session, started by its first row.
#define SIDE_ROW 400
typedef struct { const char *dir, *prefix, *columns; QueueHandle_t q; volatile bool starting; } side_t;
static side_t s_side[] = {
    { LOGDIR "/lora", "lora", "utc,lat,lon,hdop,net,preset,freq_mhz,sf,bw_khz,rssi,snr,from,what,info,name,node_lat,node_lon,hops,len,hex" },
    { LOGDIR "/detect", "detect", "utc,lat,lon,hdop,type,confidence,label,matched,mac,radio,name,rssi,channel,count,following,span_m,obj_lat,obj_lon" },
};
static void side_writer(void *arg) {
    side_t *sd = arg;
    static char rows[2][SIDE_ROW];
    char *row = rows[sd - s_side];
    FILE *f = NULL;
    TickType_t last_sync = xTaskGetTickCount();
    bool dirty = false;
    for (;;) {
        bool got = xQueueReceive(sd->q, row, pdMS_TO_TICKS(1000)) == pdTRUE;
        if (got && s_enabled && s_state != STORAGE_ERROR) {
            if (!f) {                                       // first row this session: a new file
                mkdir(sd->dir, 0775);
                int max = 0;
                DIR *d = opendir(sd->dir);
                if (d) {
                    char lo[16], up[16];
                    snprintf(lo, sizeof lo, "%s_%%d.csv", sd->prefix);
                    snprintf(up, sizeof up, "%s_%%d.CSV", sd->prefix);
                    for (size_t i = 0; up[i]; i++) if (up[i] >= 'a' && up[i] <= 'z') up[i] -= 32;
                    for (struct dirent *e; (e = readdir(d));) {
                        int n;
                        if ((sscanf(e->d_name, lo, &n) == 1 || sscanf(e->d_name, up, &n) == 1) && n > max) max = n;
                    }
                    closedir(d);
                }
                char path[64];
                snprintf(path, sizeof path, "%s/%s_%04d.csv", sd->dir, sd->prefix, max + 1);
                f = fopen(path, "w");
                if (!f) { ESP_LOGE(TAG, "cannot create %s (errno %d)", path, errno); vTaskDelay(pdMS_TO_TICKS(5000)); continue; }
                fprintf(f, "# Sigil %s log, %s, %s\n%s\n", sd->prefix, s_model, s_fw, sd->columns);
            }
            if (fputs(row, f) < 0) { fclose(f); f = NULL; continue; }
            dirty = true;
        }
        if (f && dirty && xTaskGetTickCount() - last_sync > pdMS_TO_TICKS(5000)) {
            fflush(f); fsync(fileno(f));
            dirty = false; last_sync = xTaskGetTickCount();
        }
    }
}
static void side_log(int which, const char *row) {
    side_t *sd = &s_side[which];
    if (!s_q) return;                                       // no card
    if (!sd->q) {                                           // started by the first row
        static portMUX_TYPE m = portMUX_INITIALIZER_UNLOCKED;
        portENTER_CRITICAL(&m);
        bool me = !sd->starting; sd->starting = true;
        portEXIT_CRITICAL(&m);
        if (!me) return;
        QueueHandle_t q = xQueueCreate(8, SIDE_ROW);
        if (!q) return;
        sd->q = q;
        xTaskCreate(side_writer, which ? "detlog" : "loralog", 4096, sd, 3, NULL);
    }
    char buf[SIDE_ROW];
    strlcpy(buf, row, sizeof buf);
    xQueueSend(sd->q, buf, 0);
}
void storage_lora(const char *row) { side_log(0, row); }
void storage_detect(const char *row) { side_log(1, row); }

void storage_log(bool ble, const char *mac, const char *name, const char *enc,
                 int ch, int rssi, const sigil_gps_t *g) {
    if (!s_q || !s_enabled || s_state == STORAGE_ERROR || !g || !g->valid || g->year < 2020) return;
    if (g->hdop <= 0 || g->held_s < STORAGE_LOCK_SETTLE_S) return;     // no full lock yet (see storage.h)
    uint8_t raw[6];
    if (!logdedup_parse_mac(mac, raw)) return;
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&s_dd_lock);
    if (s_dd_reset || (s_dd_last_us && now - s_dd_last_us > (int64_t)STORAGE_DRIVE_GAP_S * 1000000)) {
        logdedup_reset(&s_dd); s_dd_reset = false; s_dd_skipped = 0;
    }
    s_dd_last_us = now;
    bool keep = logdedup_admit(&s_dd, ble, raw, g->lat, g->lon);
    if (!keep) s_dd_skipped++;
    portEXIT_CRITICAL(&s_dd_lock);
    if (!keep) return;
    rec_t r = { .ble = ble, .enc = enc, .ch = (int16_t)ch, .rssi = (int16_t)rssi, .g = *g };
    strlcpy(r.mac, mac, sizeof r.mac);
    strlcpy(r.name, name ? name : "", sizeof r.name);
    xQueueSend(s_q, &r, 0);
}

void storage_set_enabled(bool on) { s_enabled = on; }
bool storage_enabled(void) { return s_enabled && s_q != NULL; }
void storage_new_file(void) { s_rotate = true; s_dd_reset = true; }
unsigned storage_repeats_skipped(void) { return s_dd_skipped; }
void storage_set_node(bool node) { s_node = node; }
void storage_status(int *state, int *file_no, unsigned *rows) { *state = s_state; *file_no = s_file_no; *rows = s_rows; }
void storage_last_row(char *out, size_t cap) {
    portENTER_CRITICAL(&s_lock); strlcpy(out, s_last, cap); portEXIT_CRITICAL(&s_lock);
}
bool storage_present(void) { return s_q != NULL; }
int storage_fat_drive(void) { return s_drive; }
void storage_close_wait(void) {
    if (!s_q) return;
    for (int i = 0; i < 40 && uxQueueMessagesWaiting(s_q); i++) vTaskDelay(pdMS_TO_TICKS(100));
    s_rotate = true;
    for (int i = 0; i < 40 && s_rotate; i++) vTaskDelay(pdMS_TO_TICKS(100));
}
void storage_close_now(void) {
    if (!s_q) return;
    s_rotate = true;
    for (int i = 0; i < 40 && s_rotate; i++) vTaskDelay(pdMS_TO_TICKS(50));
}
#endif
