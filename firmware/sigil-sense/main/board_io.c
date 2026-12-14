#include "board_io.h"

#if defined(SIGIL_PCA9555_ADDR) && defined(SIGIL_I2C_SDA) && defined(SIGIL_I2C_SCL)
#include "board_i2c.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

#ifndef SIGIL_PCA_HIGH
#define SIGIL_PCA_HIGH 0
#endif
#ifndef SIGIL_PCA_LOW
#define SIGIL_PCA_LOW 0
#endif

static const char *TAG = "pca9555";
// PCA9555 registers come in pairs (port 0, port 1): output 0x02/0x03, configuration 0x06/0x07
// (1 = input, the power-on default). Outputs also power up high.
#define REG_OUT 0x02
#define REG_CFG 0x06
static i2c_master_dev_handle_t s_dev;
static uint16_t s_out = 0xFFFF;

static bool write16(uint8_t reg, uint16_t v) {
    uint8_t b[3] = { reg, (uint8_t)(v & 0xFF), (uint8_t)(v >> 8) };
    // A busy bus (touch, codec) can fail one transfer: try a few times before giving up.
    for (int i = 0; i < 3; i++) if (i2c_master_transmit(s_dev, b, sizeof b, 50) == ESP_OK) return true;
    return false;
}

bool board_expander_on(void) {
    s_dev = board_i2c_device(SIGIL_PCA9555_ADDR, 100000);   // 100 kHz, as Meshtastic runs this bus
    const uint16_t hi = SIGIL_PCA_HIGH, lo = SIGIL_PCA_LOW, outs = hi | lo;
    // Outputs high first (as they power up), then switch the listed pins to outputs: nothing is
    // driven low until the rails that need to be on are on.
    s_out = 0xFFFF;
    if (!s_dev || !write16(REG_OUT, s_out) || !write16(REG_CFG, (uint16_t)~outs)) {
        ESP_LOGE(TAG, "no I/O expander at 0x%02x on I2C %d/%d: GPS, SD card and screen stay unpowered",
                 SIGIL_PCA9555_ADDR, SIGIL_I2C_SDA, SIGIL_I2C_SCL);
        s_dev = NULL;
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    s_out = (uint16_t)(0xFFFF & ~lo);
    if (!write16(REG_OUT, s_out)) { ESP_LOGE(TAG, "expander write failed"); return false; }
    ESP_LOGI(TAG, "expander 0x%02x: high 0x%04x, low 0x%04x", SIGIL_PCA9555_ADDR, hi, lo);
    vTaskDelay(pdMS_TO_TICKS(50));                           // rails settle before the card is mounted
    return true;
}

bool board_expander_set(int pin, bool high) {
    if (!s_dev || pin < 0 || pin > 15) return false;
    uint16_t v = high ? (uint16_t)(s_out | (1u << pin)) : (uint16_t)(s_out & ~(1u << pin));
    if (!write16(REG_OUT, v)) return false;
    s_out = v;
    return true;
}
#else
bool board_expander_on(void) { return true; }
bool board_expander_set(int pin, bool high) { (void)pin; (void)high; return false; }
#endif
