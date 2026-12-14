idf_component_register(
    SRCS "main.c" "link_ble.c" "proto.c" "ui.c"
    INCLUDE_DIRS "."
    REQUIRES bt nvs_flash esp_driver_usb_serial_jtag esp_driver_spi esp_driver_gpio json mbedtls esp_timer app_update)
file(READ "${CMAKE_CURRENT_LIST_DIR}/../VERSION" RL_VERSION)
string(STRIP "${RL_VERSION}" RL_VERSION)
target_compile_definitions(${COMPONENT_LIB} PRIVATE RUNE_LINK_VERSION="${RL_VERSION}")
if(RL_BUNDLE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE RL_BUNDLE=1)   # tdongle-bundle/build.sh
endif()
