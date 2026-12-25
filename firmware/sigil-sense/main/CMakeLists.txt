idf_component_register(
    SRCS "sigil_sense.c" "sigil_proto.c" "nmea.c" "secparse.c" "display.c" "display_oled.c" "ui_render.c" "storage.c" "logdedup.c" "wigle.c" "upload.c" "upload_db.c" "upload_fmt.c" "cluster_proto.c" "cluster.c" "led_pattern.c" "status_led.c" "battery.c" "board_i2c.c" "gps_i2c.c" "lc76g.c" "board_io.c" "ota.c" "ble_ctl.c" "lora_proto.c" "lora_crypto.c" "sx1262.c" "lora.c" "lora_ui.c" "detect_sig.c" "detect.c" "detect_ui.c" "hop_plan.c"
    INCLUDE_DIRS ".")

# Per-board wiring, passed by build.sh from boards.conf.
foreach(pin SIGIL_GPS_RX_PIN SIGIL_GPS_TX_PIN SIGIL_GPS_BAUD
            SIGIL_SPI_SCLK SIGIL_SPI_MOSI SIGIL_SPI_MISO
            SIGIL_TFT_CS SIGIL_TFT_DC SIGIL_TFT_RST SIGIL_TFT_BL SIGIL_TFT_BL_ON SIGIL_SD_CS
            SIGIL_TFT_DRIVER SIGIL_TFT_SCALE SIGIL_UI_W SIGIL_UI_H SIGIL_TOUCH_CS
            SIGIL_BTN_L SIGIL_BTN_C SIGIL_BTN_U SIGIL_BTN_R SIGIL_BTN_D SIGIL_BTN_ONE
            SIGIL_TFT_XOFF SIGIL_TFT_YOFF SIGIL_TFT_MADCTL SIGIL_TFT_INVERT
            SIGIL_CL_DEFAULT_ROLE SIGIL_DEFAULT_BAND
            SIGIL_LED_PIN SIGIL_LED_BREATHE SIGIL_LED_COUNT SIGIL_I2C_SDA SIGIL_I2C_SCL SIGIL_GAUGE_MAX17048
            SIGIL_EXIO_ADDR SIGIL_TOUCH_FT6336 SIGIL_TOUCH_GT911 SIGIL_PWR_PIN SIGIL_TRACKBALL
            SIGIL_KBD_ADDR SIGIL_BTN_HIGH SIGIL_BTN_THREE SIGIL_BATT_ADC_PIN SIGIL_BATT_ADC_DIV SIGIL_AUTOSTART_CORE SIGIL_BOOT_STOPPED SIGIL_SPI_D2 SIGIL_SPI_D3 SIGIL_TOUCH_CST9217 SIGIL_TOUCH_INT SIGIL_TOUCH_RST SIGIL_GAUGE_AXP2101 SIGIL_LORA_CS SIGIL_LORA_BUSY SIGIL_LORA_RST SIGIL_LORA_DIO1
            SIGIL_PCA9555_ADDR SIGIL_PCA_HIGH SIGIL_PCA_LOW SIGIL_SD_MMC_CLK SIGIL_SD_MMC_CMD SIGIL_SD_MMC_D0
            SIGIL_LP5814_ADDR SIGIL_TOUCH_SWAP SIGIL_TOUCH_INVX SIGIL_TOUCH_INVY SIGIL_PCA_LCD_RST SIGIL_PCA_TP_RST
            SIGIL_LORA_SCLK SIGIL_LORA_MOSI SIGIL_LORA_MISO SIGIL_LORA_TCXO_MV SIGIL_BATT_ADS1115
            SIGIL_VEXT_PIN SIGIL_LORA_FEM_HELTECV4
            SIGIL_BOOT_OUTS SIGIL_BATT_CTL_PIN SIGIL_BATT_ATTEN_DB SIGIL_BATT_ADC_DIV_MILLI SIGIL_OLED_SSD1306 SIGIL_LORA_ONLY SIGIL_GPS_LC76G)
    if(DEFINED ${pin} AND NOT "${${pin}}" STREQUAL "")    # empty = the board does not have it
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ${pin}=${${pin}})
    endif()
endforeach()
target_compile_definitions(${COMPONENT_LIB} PRIVATE SIGIL_VERSION="${SIGIL_VERSION}")   # from ../VERSION
if(SIGIL_BUNDLE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SIGIL_BUNDLE=1)   # tdongle-bundle/build.sh
endif()
if(DEFINED SIGIL_BOARD)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE SIGIL_BOARD="${SIGIL_BOARD}")
endif()
