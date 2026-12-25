#include "battery.h"
#include <string.h>

#if defined(SIGIL_BATT_ADC_PIN) || (defined(SIGIL_BATT_ADS1115) && defined(SIGIL_I2C_SDA))
// ---- Battery voltage through a resistor divider, on an ADC pin (LilyGo T-Deck: GPIO 4, 1:2)
// or on channel 0 of an ADS1115 I2C ADC (Seeed Wio Tracker L2: 0x48, 1:2) ----
// No gauge chip, so the charge comes from the voltage on a Li-ion discharge curve. With USB
// in, the T-Deck's pin reads the charger's supply instead of the cell, taken as "charging".
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#ifdef SIGIL_BATT_ADS1115
#include "driver/i2c_master.h"
#include "esp_rom_sys.h"
#include "board_i2c.h"
#else
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#ifdef SIGIL_BATT_CTL_PIN
#include "driver/gpio.h"
#endif
#endif

#ifndef SIGIL_BATT_ADC_DIV
#define SIGIL_BATT_ADC_DIV 2
#endif
#ifndef SIGIL_BATT_ADC_DIV_MILLI
#define SIGIL_BATT_ADC_DIV_MILLI (SIGIL_BATT_ADC_DIV * 1000)    // divider x1000 (Heltec V4: 5120)
#endif
// ADC range (boards.conf battatten=, in dB: 25 = 2.5). A high-resistance divider (Heltec V4)
// reads more accurately on a low range; its 4.2 V cell is ~0.82 V at the pin.
#if !defined(SIGIL_BATT_ATTEN_DB) || SIGIL_BATT_ATTEN_DB == 12
#define BATT_ATTEN ADC_ATTEN_DB_12
#define BATT_FALLBACK_MV 3100
#elif SIGIL_BATT_ATTEN_DB == 6
#define BATT_ATTEN ADC_ATTEN_DB_6
#define BATT_FALLBACK_MV 1750
#elif SIGIL_BATT_ATTEN_DB == 25
#define BATT_ATTEN ADC_ATTEN_DB_2_5
#define BATT_FALLBACK_MV 1250
#else
#define BATT_ATTEN ADC_ATTEN_DB_0
#define BATT_FALLBACK_MV 950
#endif
#define READ_MS     5000
#define BATT_MIN_MV 3000
#define BATT_MAX_MV 4350

static const char *TAG = "battery";
#ifdef SIGIL_BATT_ADS1115
static i2c_master_dev_handle_t s_ads;
#else
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static adc_channel_t s_ch;
#endif
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static battery_t s_bat;

// Resting Li-ion cell voltage -> state of charge (between points: straight line).
static int mv_to_pct(int mv) {
    static const int16_t T[][2] = { {4200, 100}, {4100, 90}, {4000, 78}, {3900, 65}, {3800, 50}, {3750, 40},
                                    {3700, 30}, {3650, 20}, {3600, 12}, {3500, 5}, {3300, 0} };
    const int n = sizeof T / sizeof T[0];
    if (mv >= T[0][0]) return 100;
    for (int i = 1; i < n; i++)
        if (mv >= T[i][0]) return T[i][1] + (mv - T[i][0]) * (T[i - 1][1] - T[i][1]) / (T[i - 1][0] - T[i][0]);
    return 0;
}
#ifdef SIGIL_BATT_ADS1115
// One single-shot conversion of AIN0 against ground, as Meshtastic reads it: config 0xC3E3 =
// start, AIN0/GND, +-4.096 V (125 uV per count, so mV = count / 8), single shot, 860 samples/s,
// comparator off. A conversion takes ~1.2 ms. Three readings averaged.
static int read_mv(void) {
    int sum = 0, n = 0;
    for (int i = 0; i < 3; i++) {
        const uint8_t cfg[3] = { 0x01, 0xC3, 0xE3 }, reg = 0x00;
        uint8_t b[2];
        if (i2c_master_transmit(s_ads, cfg, sizeof cfg, 50) != ESP_OK) continue;
        esp_rom_delay_us(2000);
        if (i2c_master_transmit_receive(s_ads, &reg, 1, b, 2, 50) != ESP_OK) continue;
        int16_t raw = (int16_t)(b[0] << 8 | b[1]);
        sum += raw < 0 ? 0 : raw / 8;
        n++;
    }
    return n ? sum / n * SIGIL_BATT_ADC_DIV_MILLI / 1000 : 0;
}
#else
static int read_mv(void) {
#ifdef SIGIL_BATT_CTL_PIN
    // The divider is only switched on while it is read, so it does not drain the cell.
    gpio_set_level(SIGIL_BATT_CTL_PIN, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
#endif
    int sum = 0, n = 0;
    for (int i = 0; i < 16; i++) {                   // average out ADC noise
        int raw, mv;
        if (adc_oneshot_read(s_adc, s_ch, &raw) != ESP_OK) continue;
        if (s_cali && adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK) sum += mv;
        else sum += raw * BATT_FALLBACK_MV / 4095;   // uncalibrated fallback
        n++;
    }
#ifdef SIGIL_BATT_CTL_PIN
    gpio_set_level(SIGIL_BATT_CTL_PIN, 0);
#endif
    return n ? sum / n * SIGIL_BATT_ADC_DIV_MILLI / 1000 : 0;
}
#endif
static void battery_task(void *arg) {
    (void)arg;
    int good = 0;                                    // plausible cell readings in a row
    int last_pct = -1;                               // last charge measured on the cell itself
    for (;;) {
        battery_t b = { 0 };
        b.mv = read_mv();
        if (b.mv > BATT_MAX_MV) {
            // On USB the pin reads the charger's supply (~4.6 V on the T-Deck), not the cell:
            // the cell is charging, and its charge is the last one measured on battery
            // (-1 = not known yet: the icon shows without a number).
            b.present = true; b.charging = true; b.pct = last_pct;
            good = 0;
        } else if (b.mv >= BATT_MIN_MV) {
            if (good < 2) good++;
            b.present = good >= 2;                   // two readings in a row (10 s) to settle
            b.pct = mv_to_pct(b.mv);
            if (b.present) last_pct = b.pct;
        } else good = 0;                              // nothing believable on the pin
        portENTER_CRITICAL(&s_lock); s_bat = b; portEXIT_CRITICAL(&s_lock);
        vTaskDelay(pdMS_TO_TICKS(READ_MS));
    }
}
#ifdef SIGIL_BATT_ADS1115
void battery_start(void) {
    s_ads = board_i2c_device(SIGIL_BATT_ADS1115, 100000);   // 100 kHz, as Meshtastic runs this bus
    const uint8_t reg = 0x01;
    uint8_t b[2];
    if (!s_ads || i2c_master_transmit_receive(s_ads, &reg, 1, b, 2, 50) != ESP_OK) {
        ESP_LOGW(TAG, "no ADS1115 at 0x%02x: no battery reading", SIGIL_BATT_ADS1115);
        return;
    }
    ESP_LOGI(TAG, "battery voltage on ADS1115 0x%02x AIN0 (x%d)", SIGIL_BATT_ADS1115, SIGIL_BATT_ADC_DIV);
    xTaskCreate(battery_task, "battery", 3072, NULL, 2, NULL);
}
#else
void battery_start(void) {
    adc_unit_t unit;
    if (adc_oneshot_io_to_channel(SIGIL_BATT_ADC_PIN, &unit, &s_ch) != ESP_OK) { ESP_LOGE(TAG, "GPIO %d is not an ADC pin", SIGIL_BATT_ADC_PIN); return; }
    adc_oneshot_unit_init_cfg_t uc = { .unit_id = unit };
    if (adc_oneshot_new_unit(&uc, &s_adc) != ESP_OK) return;
    adc_oneshot_chan_cfg_t cc = { .atten = BATT_ATTEN, .bitwidth = ADC_BITWIDTH_DEFAULT };
    adc_oneshot_config_channel(s_adc, s_ch, &cc);
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cf = { .unit_id = unit, .chan = s_ch, .atten = BATT_ATTEN, .bitwidth = ADC_BITWIDTH_DEFAULT };
    if (adc_cali_create_scheme_curve_fitting(&cf, &s_cali) != ESP_OK) s_cali = NULL;
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t lf = { .unit_id = unit, .atten = BATT_ATTEN, .bitwidth = ADC_BITWIDTH_DEFAULT };
    if (adc_cali_create_scheme_line_fitting(&lf, &s_cali) != ESP_OK) s_cali = NULL;
#endif
#ifdef SIGIL_BATT_CTL_PIN
    gpio_reset_pin(SIGIL_BATT_CTL_PIN);
    gpio_set_direction(SIGIL_BATT_CTL_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(SIGIL_BATT_CTL_PIN, 0);
#endif
    ESP_LOGI(TAG, "battery voltage on GPIO %d (x%d.%03d)", SIGIL_BATT_ADC_PIN, SIGIL_BATT_ADC_DIV_MILLI / 1000, SIGIL_BATT_ADC_DIV_MILLI % 1000);
    xTaskCreate(battery_task, "battery", 3072, NULL, 2, NULL);
}
#endif
void battery_get(battery_t *out) {
    portENTER_CRITICAL(&s_lock); *out = s_bat; portEXIT_CRITICAL(&s_lock);
}

#elif defined(SIGIL_GAUGE_AXP2101) && defined(SIGIL_I2C_SDA)
// ---- AXP2101 power chip (Waveshare AMOLED 1.75C, C5 Touch LCD 3.5): its own fuel gauge on the board's I2C bus ----
// Registers from the AXP2101 datasheet: 0x00 status 1 (bit 3 = battery present), 0x01
// status 2 (bits 6:5 = 1 charging, 2 discharging), 0x34/0x35 battery voltage (14 bits, mV),
// 0xA4 battery percent. Only the measurement switches are touched (0x68 bit 0 battery detect,
// 0x30 bit 0 voltage ADC, 0x18 bit 3 fuel gauge); the power rails are left as the board set them.
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "board_i2c.h"
#include "esp_log.h"
#define AXP_ADDR 0x34
#define READ_MS  5000
static const char *TAG = "battery";
static i2c_master_dev_handle_t s_axp;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static battery_t s_bat;
static bool axp_read(uint8_t reg, uint8_t *v) {
    if (!board_i2c_lock(1000)) return false;
    bool ok = i2c_master_transmit_receive(s_axp, &reg, 1, v, 1, 100) == ESP_OK;
    board_i2c_unlock();
    return ok;
}
static void axp_set_bits(uint8_t reg, uint8_t bits) {
    uint8_t v;
    if (!axp_read(reg, &v) || (v & bits) == bits) return;
    uint8_t w[2] = { reg, (uint8_t)(v | bits) };
    if (!board_i2c_lock(1000)) return;
    i2c_master_transmit(s_axp, w, 2, 100);
    board_i2c_unlock();
}
static void battery_task(void *arg) {
    (void)arg;
    axp_set_bits(0x68, 0x01);
    axp_set_bits(0x30, 0x01);
    axp_set_bits(0x18, 0x08);
    for (;;) {
        battery_t b = { 0 };
        uint8_t st1, st2, vh, vl, pct;
        if (axp_read(0x00, &st1) && axp_read(0x01, &st2) && (st1 & 0x08)) {
            b.present = true;
            if (axp_read(0x34, &vh) && axp_read(0x35, &vl)) b.mv = ((vh & 0x3F) << 8) | vl;
            if (axp_read(0xA4, &pct) && pct <= 100) b.pct = pct;
            b.charging = ((st2 >> 5) & 0x03) == 1;
        }
        portENTER_CRITICAL(&s_lock); s_bat = b; portEXIT_CRITICAL(&s_lock);
        vTaskDelay(pdMS_TO_TICKS(READ_MS));
    }
}
void battery_start(void) {
    if (!board_i2c_bus() || !(s_axp = board_i2c_device(AXP_ADDR, 400000))) { ESP_LOGW(TAG, "no AXP2101 at 0x%02x", AXP_ADDR); return; }
    ESP_LOGI(TAG, "AXP2101 power chip found");
    xTaskCreate(battery_task, "battery", 3072, NULL, 2, NULL);
}
void battery_get(battery_t *out) { portENTER_CRITICAL(&s_lock); *out = s_bat; portEXIT_CRITICAL(&s_lock); }
#elif !defined(SIGIL_GAUGE_MAX17048) || !defined(SIGIL_I2C_SDA)
void battery_start(void) {}
void battery_get(battery_t *out) { memset(out, 0, sizeof *out); }
#else

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/i2c_master.h"
#include "board_i2c.h"
#include "esp_log.h"

#define MAX17048_ADDR 0x36
#define REG_VCELL 0x02          // 78.125 uV per bit
#define REG_SOC   0x04          // high byte = percent, low byte = 1/256 percent
#define REG_CRATE 0x16          // signed, 0.208 %/hour per bit
#define READ_MS   5000          // between readings once the gauge is found
#define PROBE_MS  10000         // between probes while it is not
#define BATT_MIN_MV 2500        // a real lithium cell reads between these
#define BATT_MAX_MV 4350
#define STEADY_MS 60000         // a real cell keeps the gauge answering; with none it drops out every ~25 s

static const char *TAG = "battery";
static i2c_master_bus_handle_t s_bus;
static i2c_master_dev_handle_t s_dev;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static battery_t s_bat;

static bool read16(uint8_t reg, uint16_t *out) {
    uint8_t b[2];
    if (i2c_master_transmit_receive(s_dev, &reg, 1, b, 2, 100) != ESP_OK) return false;
    *out = (uint16_t)(b[0] << 8 | b[1]);
    return true;
}

// Probes for the gauge until it answers (it may power up late, or the battery may be on a
// clip-on pack fitted later), then reads it; if reads start failing it is treated as gone
// and probed for again.
static void battery_task(void *arg) {
    (void)arg;
    uint32_t steady_ms = 0;                         // how long readings have been plausible without a break
    for (;;) {
        battery_t b = { 0 };
        if (!s_dev && i2c_master_probe(s_bus, MAX17048_ADDR, 50) == ESP_OK) {
            i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = MAX17048_ADDR,
                                       .scl_speed_hz = 100000 };
            if (i2c_master_bus_add_device(s_bus, &dc, &s_dev) == ESP_OK) ESP_LOGI(TAG, "MAX17048 fuel gauge found");
            else s_dev = NULL;
        }
        uint16_t v, soc, crate;
        if (s_dev && read16(REG_VCELL, &v) && read16(REG_SOC, &soc)) {
            b.mv = (int)((uint32_t)v * 5u / 64u);        // 78.125 uV per bit = 5/64 mV, no overflow
            b.pct = soc >> 8;
            if (b.pct > 100) b.pct = 100;
            // Charging when the gauge reports a clear rise (> ~2 %/hour), to ignore noise.
            b.charging = read16(REG_CRATE, &crate) && (int16_t)crate > 10;
            // Only a voltage a lithium cell can have counts as a battery. With no cell fitted the
            // gauge runs off the charger's output: it reads ~4.4 V (or 0 V just after it browns
            // out and restarts), so those readings mean "no battery", not a full or empty one.
            bool plausible = b.mv >= BATT_MIN_MV && b.mv <= BATT_MAX_MV;
            steady_ms = plausible ? steady_ms + READ_MS : 0;
            // The charger's output also passes through 4.2 V as it sags, so a battery is only
            // reported once readings have stayed plausible, without a dropout, for a minute.
            b.present = plausible && steady_ms >= STEADY_MS;
            if (!b.present) { b.pct = 0; b.charging = false; }
        } else if (s_dev) {
            ESP_LOGI(TAG, "fuel gauge stopped answering");
            i2c_master_bus_rm_device(s_dev);
            s_dev = NULL;
            steady_ms = 0;
        }
        portENTER_CRITICAL(&s_lock); s_bat = b; portEXIT_CRITICAL(&s_lock);
        vTaskDelay(pdMS_TO_TICKS(s_dev ? READ_MS : PROBE_MS));
    }
}

void battery_start(void) {
    s_bus = board_i2c_bus();                        // shared with the expander and touch controller
    if (!s_bus) return;
    xTaskCreate(battery_task, "battery", 3072, NULL, 2, NULL);
}

void battery_get(battery_t *out) {
    portENTER_CRITICAL(&s_lock); *out = s_bat; portEXIT_CRITICAL(&s_lock);
}
#endif
