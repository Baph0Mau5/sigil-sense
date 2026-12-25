#include "gps_i2c.h"

#if defined(SIGIL_GPS_LC76G) && defined(SIGIL_I2C_SDA) && defined(SIGIL_I2C_SCL)
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include "board_i2c.h"
#include "lc76g.h"

#define GPS_HZ        100000      // the speed the receiver was measured at on the Waveshare 3.5
#define GPS_STRETCH_US 100000     // it holds the clock while it gets an answer ready
#define GPS_XFER_MS   300
#define GPS_LOCK_MS   50

static lc76g_t s_gps;
static bool s_ready;
static volatile bool s_here;
static i2c_master_dev_handle_t s_dev[3];         // request, reply, in: 0x50, 0x54, 0x58

static i2c_master_dev_handle_t dev(uint8_t addr) { return s_dev[(addr - LC76G_ADDR_REQ) / 4]; }
static bool io_probe(uint8_t addr) { return i2c_master_probe(board_i2c_bus(), addr, 50) == ESP_OK; }
static bool io_write(uint8_t addr, const uint8_t *d, size_t n) { return i2c_master_transmit(dev(addr), d, n, GPS_XFER_MS) == ESP_OK; }
static bool io_read(uint8_t addr, uint8_t *d, size_t n) { return i2c_master_receive(dev(addr), d, n, GPS_XFER_MS) == ESP_OK; }
static bool io_lock(void) { return board_i2c_lock(GPS_LOCK_MS); }
// A 5 ms sleep that really is one: the tick is 10 ms, so vTaskDelay would give anything from 0 to 20,
// and two of these pauses are spent holding the bus.
static esp_timer_handle_t s_pause;
static void pause_done(void *task) { xTaskNotifyGive((TaskHandle_t)task); }
static void io_pause(void) {
    ulTaskNotifyTake(pdTRUE, 0);
    if (esp_timer_start_once(s_pause, 5000) == ESP_OK) ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
    else vTaskDelay(2);
}

static uint32_t now_ms(void) { return (uint32_t)(esp_timer_get_time() / 1000); }

static bool start(void) {
    static const lc76g_io_t io = { .probe = io_probe, .write = io_write, .read = io_read,
                                   .lock = io_lock, .unlock = board_i2c_unlock, .pause = io_pause };
    static const uint8_t addr[3] = { LC76G_ADDR_REQ, LC76G_ADDR_REPLY, LC76G_ADDR_IN };
    i2c_master_bus_handle_t bus = board_i2c_bus();
    if (!bus) return false;
    for (int i = 0; i < 3; i++) {
        i2c_device_config_t c = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr[i],
                                  .scl_speed_hz = GPS_HZ, .scl_wait_us = GPS_STRETCH_US };
        if (!s_dev[i] && i2c_master_bus_add_device(bus, &c, &s_dev[i]) != ESP_OK) return false;
    }
    const esp_timer_create_args_t ta = { .callback = pause_done, .arg = xTaskGetCurrentTaskHandle(), .name = "gps_i2c" };
    if (!s_pause && esp_timer_create(&ta, &s_pause) != ESP_OK) return false;
    lc76g_init(&s_gps, &io, now_ms());
    return true;
}

int gps_i2c_read(uint8_t *buf, size_t cap) {
    if (!s_ready && !(s_ready = start())) return 0;
    int n = lc76g_poll(&s_gps, now_ms(), buf, cap);
    s_here = s_gps.present;
    return n;
}
bool gps_i2c_present(void) { return s_here; }
void gps_i2c_rescan(void) { if (s_ready) s_gps.due = now_ms(); }
#else
int gps_i2c_read(uint8_t *buf, size_t cap) { (void)buf; (void)cap; return 0; }
bool gps_i2c_present(void) { return false; }
void gps_i2c_rescan(void) {}
#endif
