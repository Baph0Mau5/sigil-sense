#include "board_i2c.h"

#if defined(SIGIL_I2C_SDA) && defined(SIGIL_I2C_SCL)
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"

static const char *TAG = "i2c";
static i2c_master_bus_handle_t s_bus;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_tried;
static SemaphoreHandle_t s_hold;                   // board_i2c_lock

i2c_master_bus_handle_t board_i2c_bus(void) {
    portENTER_CRITICAL(&s_lock);
    bool first = !s_tried;
    s_tried = true;
    portEXIT_CRITICAL(&s_lock);
    if (first) {
        s_hold = xSemaphoreCreateMutex();
        i2c_master_bus_config_t bc = { .i2c_port = -1, .sda_io_num = SIGIL_I2C_SDA, .scl_io_num = SIGIL_I2C_SCL,
                                       .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
                                       .flags.enable_internal_pullup = true };
        if (i2c_new_master_bus(&bc, &s_bus) != ESP_OK) {
            ESP_LOGW(TAG, "I2C bus on SDA %d / SCL %d failed", SIGIL_I2C_SDA, SIGIL_I2C_SCL);
            s_bus = NULL;
        }
    }
    return s_bus;
}

i2c_master_dev_handle_t board_i2c_device(uint8_t addr, uint32_t hz) {
    i2c_master_bus_handle_t bus = board_i2c_bus();
    if (!bus) return NULL;
    i2c_device_config_t dc = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = addr, .scl_speed_hz = hz };
    i2c_master_dev_handle_t dev;
    return i2c_master_bus_add_device(bus, &dc, &dev) == ESP_OK ? dev : NULL;
}

bool board_i2c_lock(uint32_t ms) { return s_hold && xSemaphoreTake(s_hold, pdMS_TO_TICKS(ms)) == pdTRUE; }
void board_i2c_unlock(void) { xSemaphoreGive(s_hold); }
#endif
