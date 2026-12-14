// USB protocol: JSON lines over the chip's native USB serial (USB-Serial-JTAG, /dev/ttyACM* on the PC).
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "driver/usb_serial_jtag.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include "link.h"

#define LINE_MAX 2048

static SemaphoreHandle_t s_tx_lock;
static volatile int64_t s_last_host_us;

int64_t proto_last_host_us(void) { return s_last_host_us; }

void proto_send(cJSON *obj) {
    if (!obj) return;
    char *text = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (!text) return;
    xSemaphoreTake(s_tx_lock, portMAX_DELAY);
    // Nobody listening (PC not attached): drop instead of blocking the BLE host.
    TickType_t wait = pdMS_TO_TICKS(50);
    usb_serial_jtag_write_bytes("@L ", 3, wait);
    usb_serial_jtag_write_bytes(text, strlen(text), wait);
    usb_serial_jtag_write_bytes("\n", 1, wait);
    xSemaphoreGive(s_tx_lock);
    cJSON_free(text);
}

void proto_event(const char *type, cJSON *obj) {
    if (!obj) obj = cJSON_CreateObject();
    cJSON_AddStringToObject(obj, "t", type);
    proto_send(obj);
}

char *b64_encode(const uint8_t *data, size_t len) {
    size_t n = 0;
    mbedtls_base64_encode(NULL, 0, &n, data, len);
    char *out = malloc(n + 1);
    if (!out) return NULL;
    if (mbedtls_base64_encode((unsigned char *)out, n + 1, &n, data, len) != 0) { free(out); return NULL; }
    out[n] = 0;
    return out;
}

uint8_t *b64_decode(const char *s, size_t *out_len) {
    size_t n = 0, len = strlen(s);
    if (mbedtls_base64_decode(NULL, 0, &n, (const unsigned char *)s, len) == MBEDTLS_ERR_BASE64_INVALID_CHARACTER) return NULL;
    uint8_t *out = malloc(n ? n : 1);
    if (!out) return NULL;
    if (mbedtls_base64_decode(out, n, out_len, (const unsigned char *)s, len) != 0) { free(out); return NULL; }
    return out;
}

static void handle_line(char *line) {
    char *p = line;
    while (*p == ' ' || *p == '\r') p++;
    if (!strncmp(p, "@L", 2)) p += 2;
    while (*p == ' ') p++;
    if (*p != '{') return;
    cJSON *msg = cJSON_Parse(p);
    if (!msg) { proto_event("err", cJSON_CreateObject()); return; }
    s_last_host_us = esp_timer_get_time();
    link_cmd(msg);
    cJSON_Delete(msg);
}

static void rx_task(void *arg) {
    static char line[LINE_MAX];
    size_t n = 0;
    uint8_t buf[128];
    for (;;) {
        int got = usb_serial_jtag_read_bytes(buf, sizeof buf, pdMS_TO_TICKS(200));
        for (int i = 0; i < got; i++) {
            char c = (char)buf[i];
            if (c == '\n') { line[n] = 0; if (n) handle_line(line); n = 0; }
            else if (n < LINE_MAX - 1) line[n++] = c;
            else n = 0;                         // over-long line: drop it
        }
    }
}

void proto_start(void) {
    s_tx_lock = xSemaphoreCreateMutex();
    usb_serial_jtag_driver_config_t cfg = { .tx_buffer_size = 4096, .rx_buffer_size = 2048 };
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&cfg));
    xTaskCreate(rx_task, "proto_rx", 6144, NULL, 5, NULL);
}
