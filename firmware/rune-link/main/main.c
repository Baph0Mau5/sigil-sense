// Rune Link: a USB Bluetooth relay that holds Rune's links to boards (Sigil, Biscuit, Flipper, ...),
// so the computer's own Wi-Fi and Bluetooth adapters are free to scan. See README.md.
#include "nvs_flash.h"
#include "link.h"

void app_main(void) {
    esp_err_t err = nvs_flash_init();   // bonds live in NVS
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    proto_start();
    ui_start();
    link_ble_start();
}
