#!/usr/bin/env bash
# Build sigil-sense for a board listed in boards.conf.  Usage: ./build.sh <board>
# Requires ESP-IDF v5.5 sourced into the shell (so IDF_PATH and idf.py are set).
# Each board gets its own build directory and sdkconfig under build/<board>/.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); cd "$HERE"
board=${1:-}
row=$(grep -E "^${board}\|" boards.conf || true)
[ -n "$board" ] && [ -n "$row" ] || { echo "Unknown board '$board'. Known boards:"; grep -vE '^\s*#' boards.conf | cut -d'|' -f1 | sed 's/^/  /'; exit 1; }
IFS='|' read -r _ target console rx tx gbaud spi tft sd btn touch periph band role _notes <<< "$row"
extra=(-D SIGIL_BOARD="$board")
# CMake remembers -D values between builds, so a part removed from boards.conf would stay
# switched on. Pass every optional setting each time, empty when the board lacks it; the
# CMake side ignores empty ones. (Later -D values below override these.)
for v in SIGIL_SPI_SCLK SIGIL_SPI_MOSI SIGIL_SPI_MISO SIGIL_TFT_DRIVER SIGIL_TFT_SCALE SIGIL_UI_W SIGIL_UI_H \
         SIGIL_TFT_CS SIGIL_TFT_DC SIGIL_TFT_RST SIGIL_TFT_BL SIGIL_TFT_BL_ON SIGIL_TFT_XOFF SIGIL_TFT_YOFF \
         SIGIL_TFT_MADCTL SIGIL_TFT_INVERT SIGIL_SD_CS SIGIL_BTN_L SIGIL_BTN_C SIGIL_BTN_U SIGIL_BTN_R SIGIL_BTN_D \
         SIGIL_BTN_ONE SIGIL_TOUCH_CS SIGIL_LED_PIN SIGIL_LED_BREATHE SIGIL_LED_COUNT SIGIL_I2C_SDA SIGIL_I2C_SCL SIGIL_GAUGE_MAX17048 \
         SIGIL_EXIO_ADDR SIGIL_TOUCH_FT6336 SIGIL_TOUCH_GT911 SIGIL_PWR_PIN SIGIL_TRACKBALL SIGIL_KBD_ADDR SIGIL_BTN_HIGH SIGIL_BTN_THREE SIGIL_BATT_ADC_PIN SIGIL_BATT_ADC_DIV SIGIL_AUTOSTART_CORE SIGIL_BOOT_STOPPED \
         SIGIL_SPI_D2 SIGIL_SPI_D3 SIGIL_TOUCH_CST9217 SIGIL_TOUCH_INT SIGIL_TOUCH_RST SIGIL_GAUGE_AXP2101 \
         SIGIL_LORA_CS SIGIL_LORA_BUSY SIGIL_LORA_RST SIGIL_LORA_DIO1 \
         SIGIL_PCA9555_ADDR SIGIL_PCA_HIGH SIGIL_PCA_LOW SIGIL_SD_MMC_CLK SIGIL_SD_MMC_CMD SIGIL_SD_MMC_D0 \
         SIGIL_LP5814_ADDR SIGIL_TOUCH_SWAP SIGIL_TOUCH_INVX SIGIL_TOUCH_INVY SIGIL_PCA_LCD_RST SIGIL_PCA_TP_RST \
         SIGIL_LORA_SCLK SIGIL_LORA_MOSI SIGIL_LORA_MISO SIGIL_LORA_TCXO_MV SIGIL_BATT_ADS1115 SIGIL_VEXT_PIN SIGIL_LORA_FEM_HELTECV4 \
         SIGIL_BOOT_OUTS SIGIL_BATT_CTL_PIN SIGIL_BATT_ATTEN_DB SIGIL_BATT_ADC_DIV_MILLI SIGIL_OLED_SSD1306 SIGIL_LORA_ONLY SIGIL_GPS_LC76G; do
  extra+=(-D "$v=")
done
if [ "$spi" != "-" ]; then
  IFS=',' read -r p1 p2 p3 <<< "$spi"
  extra+=(-D SIGIL_SPI_SCLK="$p1" -D SIGIL_SPI_MOSI="$p2" -D SIGIL_SPI_MISO="$p3")
fi
if [ "$tft" != "-" ]; then
  IFS=',' read -r drv p1 p2 p3 p4 p5 <<< "$tft"
  case "$drv" in
    st7735)  extra+=(-D SIGIL_TFT_DRIVER=7735 -D SIGIL_TFT_SCALE=1 -D SIGIL_UI_W=128 -D SIGIL_UI_H=128) ;;
    ili9341) extra+=(-D SIGIL_TFT_DRIVER=9341 -D SIGIL_TFT_SCALE=2 -D SIGIL_UI_W=120 -D SIGIL_UI_H=160) ;;
    # 3.5" ST7796 320x480 (Waveshare ESP32-C5-Touch-LCD-3.5), portrait, drawn as 160x240 at 2x.
    st7796)  extra+=(-D SIGIL_TFT_DRIVER=7796 -D SIGIL_TFT_SCALE=2 -D SIGIL_UI_W=160 -D SIGIL_UI_H=240
                     -D SIGIL_TFT_MADCTL=0x48 -D SIGIL_TFT_INVERT=1) ;;
    # 0.96" ST7735 80x160 (LilyGo T-Dongle-C5), turned landscape: BGR, inverted colours,
    # RAM window offset 1/26 in this rotation (MADCTL MY|MV|BGR).
    st7735-80x160) extra+=(-D SIGIL_TFT_DRIVER=7735 -D SIGIL_TFT_SCALE=1 -D SIGIL_UI_W=160 -D SIGIL_UI_H=80
                           -D SIGIL_TFT_XOFF=1 -D SIGIL_TFT_YOFF=26 -D SIGIL_TFT_MADCTL=0xA8 -D SIGIL_TFT_INVERT=1) ;;
    # 0.96" ST7735 80x160 breakout (Adafruit "mini 160x80", JCMK C5 Wardriver), landscape like
    # Koko's INITR_MINI160x80 + setRotation(3): MX|MV|RGB, not inverted, RAM offset 0/24.
    st7735-mini160x80) extra+=(-D SIGIL_TFT_DRIVER=7735 -D SIGIL_TFT_SCALE=1 -D SIGIL_UI_W=160 -D SIGIL_UI_H=80
                           -D SIGIL_TFT_XOFF=0 -D SIGIL_TFT_YOFF=24 -D SIGIL_TFT_MADCTL=0x60 -D SIGIL_TFT_INVERT=0) ;;
    # 2.8" ST7789 240x320 (LilyGo T-Deck), turned landscape (MADCTL MX|MV, RGB) and drawn as
    # 160x120 at 2x. The panel is wired for inverted colour.
    st7789)  extra+=(-D SIGIL_TFT_DRIVER=7789 -D SIGIL_TFT_SCALE=2 -D SIGIL_UI_W=160 -D SIGIL_UI_H=120
                     -D SIGIL_TFT_MADCTL=0x60 -D SIGIL_TFT_INVERT=1) ;;
    # 2.8" ST7789 240x320 wired without colour inversion (NM-CYD-C5, TFT_INVERSION_OFF in its
    # TFT_eSPI setup), portrait (MADCTL 0, RGB) and drawn as 120x160 at 2x like the ILI9341 boards.
    # Portrait is the T-Deck landscape turned 90 degrees counter-clockwise (the user's choice).
    st7789-noinv) extra+=(-D SIGIL_TFT_DRIVER=7789 -D SIGIL_TFT_SCALE=2 -D SIGIL_UI_W=120 -D SIGIL_UI_H=160
                     -D SIGIL_TFT_MADCTL=0x00 -D SIGIL_TFT_INVERT=0) ;;
    # 1.75" CO5300 466x466 round AMOLED on QSPI (Waveshare ESP32-S3-Touch-AMOLED-1.75C): a 160x160
    # UI at 2x, centred in the circle (visible 72..391; RAM X adds the panel's 6-column gap).
    co5300-466) extra+=(-D SIGIL_TFT_DRIVER=5300 -D SIGIL_TFT_SCALE=2 -D SIGIL_UI_W=160 -D SIGIL_UI_H=160
                        -D SIGIL_TFT_XOFF=78 -D SIGIL_TFT_YOFF=72) ;;
    # 2.8" NV3031B 240x320 on QSPI (Seeed Wio Tracker L2), turned landscape: MADCTL MY|MV, RGB
    # (LovyanGFX offset_rotation 1 at rotation 0), colour inversion OFF: Meshtastic's config says
    # invert = true, but LovyanGFX's NV3031B setInvert ignores that and sends INVOFF at init.
    # Drawn as 160x120 at 2x like the T-Deck.
    nv3031b) extra+=(-D SIGIL_TFT_DRIVER=3031 -D SIGIL_TFT_SCALE=2 -D SIGIL_UI_W=160 -D SIGIL_UI_H=120
                     -D SIGIL_TFT_MADCTL=0xA0 -D SIGIL_TFT_INVERT=0) ;;
    # 0.96" SSD1306 128x64 monochrome OLED on the board's I2C bus (Heltec V4): its own pages
    # (display_oled.c), not the colour UI. The cs field is its I2C address, rst its reset pin.
    ssd1306) extra+=(-D SIGIL_OLED_SSD1306=1 -D SIGIL_UI_W=128 -D SIGIL_UI_H=64) ;;
    *) echo "boards.conf: unknown display driver '$drv' for $board"; exit 1 ;;
  esac
  extra+=(-D SIGIL_TFT_CS="$p1" -D SIGIL_TFT_DC="$p2" -D SIGIL_TFT_RST="$p3" -D SIGIL_TFT_BL="$p4" -D SIGIL_TFT_BL_ON="$p5")
fi
[ "$sd" = "-" ] || extra+=(-D SIGIL_SD_CS="$sd")
if [[ "$btn" =~ ^[0-9]+$ ]]; then
  extra+=(-D SIGIL_BTN_ONE="$btn")                     # one button: tap / hold / long hold
elif [ "$btn" != "-" ]; then
  IFS=',' read -r p1 p2 p3 p4 p5 <<< "$btn"
  extra+=(-D SIGIL_BTN_L="$p1" -D SIGIL_BTN_C="$p2" -D SIGIL_BTN_U="$p3" -D SIGIL_BTN_R="$p4" -D SIGIL_BTN_D="$p5")
  # Up, down and select only (no left/right): up/down = rows, then previous/next screen; double-tap select = back; hold select = next screen.
  [ "$p1" = "-1" ] && [ "$p4" = "-1" ] && extra+=(-D SIGIL_BTN_THREE=1)
fi
[ "$touch" = "-" ] || extra+=(-D SIGIL_TOUCH_CS="$touch")
boot_outs=""
if [ "$periph" != "-" ] && [ -n "$periph" ]; then
  IFS=',' read -ra parts <<< "$periph"
  for p in "${parts[@]}"; do
    case "$p" in
      led=*)            extra+=(-D SIGIL_LED_PIN="${p#led=}") ;;
      i2c=*:*)          v=${p#i2c=}; extra+=(-D SIGIL_I2C_SDA="${v%%:*}" -D SIGIL_I2C_SCL="${v##*:}") ;;
      gauge=max17048)   extra+=(-D SIGIL_GAUGE_MAX17048=1) ;;
      gps=lc76g)        extra+=(-D SIGIL_GPS_LC76G=1) ;;
      gauge=axp2101)    extra+=(-D SIGIL_GAUGE_AXP2101=1) ;;
      qspi=*:*)         v=${p#qspi=}; extra+=(-D SIGIL_SPI_D2="${v%%:*}" -D SIGIL_SPI_D3="${v##*:}") ;;
      touch=cst9217:*:*) IFS=':' read -r _ ti tr <<< "$p"; extra+=(-D SIGIL_TOUCH_CST9217=1 -D SIGIL_TOUCH_INT="$ti" -D SIGIL_TOUCH_RST="$tr") ;;
      exio=*)           extra+=(-D SIGIL_EXIO_ADDR="${p#exio=}") ;;
      touch=ft6336)     extra+=(-D SIGIL_TOUCH_FT6336=1) ;;
      touch=gt911)      extra+=(-D SIGIL_TOUCH_GT911=1) ;;
      pwr=*)            extra+=(-D SIGIL_PWR_PIN="${p#pwr=}") ;;
      trackball)        extra+=(-D SIGIL_TRACKBALL=1) ;;
      btnhigh)          extra+=(-D SIGIL_BTN_HIGH=1) ;;
      ledbreathe)       extra+=(-D SIGIL_LED_BREATHE=1) ;;
      leds=*)           extra+=(-D SIGIL_LED_COUNT="${p#leds=}") ;;
      autostart=core)   extra+=(-D SIGIL_AUTOSTART_CORE=1) ;;
      bootstop)         extra+=(-D SIGIL_BOOT_STOPPED=1) ;;
      loraonly)         extra+=(-D SIGIL_LORA_ONLY=1) ;;
      battadc=*:*)      v=${p#battadc=}; d=${v##*:}       # the divider may have decimals (Heltec V4: 5.12)
                        extra+=(-D SIGIL_BATT_ADC_PIN="${v%%:*}" -D SIGIL_BATT_ADC_DIV="$(printf '%.0f' "$d")"
                                -D SIGIL_BATT_ADC_DIV_MILLI="$(awk -v d="$d" 'BEGIN { printf "%d", d * 1000 + 0.5 }')") ;;
      battctl=*)        extra+=(-D SIGIL_BATT_CTL_PIN="${p#battctl=}") ;;
      battatten=0|battatten=2.5|battatten=6|battatten=12)
                        a=${p#battatten=}; extra+=(-D SIGIL_BATT_ATTEN_DB="${a/./}") ;;   # 0 / 25 / 6 / 12
      out=*:[01])       v=${p#out=}; boot_outs+="${boot_outs:+,}${v%%:*},${v##*:}" ;;
      kbd=*)            extra+=(-D SIGIL_KBD_ADDR="${p#kbd=}") ;;
      pca9555=*)        extra+=(-D SIGIL_PCA9555_ADDR="${p#pca9555=}") ;;
      pcahi=*|pcalo=*)  m=0; IFS=':' read -ra pins <<< "${p#*=}"; for n in "${pins[@]}"; do m=$((m | (1 << n))); done
                        if [ "${p%%=*}" = pcahi ]; then extra+=(-D SIGIL_PCA_HIGH="$(printf '0x%04x' $m)"); else extra+=(-D SIGIL_PCA_LOW="$(printf '0x%04x' $m)"); fi ;;
      lorabus=*:*:*)    IFS=':' read -r p1 p2 p3 <<< "${p#lorabus=}"; extra+=(-D SIGIL_LORA_SCLK="$p1" -D SIGIL_LORA_MOSI="$p2" -D SIGIL_LORA_MISO="$p3") ;;
      loratcxo=*)       extra+=(-D SIGIL_LORA_TCXO_MV="${p#loratcxo=}") ;;
      vext=*)           extra+=(-D SIGIL_VEXT_PIN="${p#vext=}") ;;
      lorafem=heltecv4) extra+=(-D SIGIL_LORA_FEM_HELTECV4=1) ;;
      battads=*:*)      v=${p#battads=}; extra+=(-D SIGIL_BATT_ADS1115="${v%%:*}" -D SIGIL_BATT_ADC_DIV="${v##*:}") ;;
      lp5814=*)         extra+=(-D SIGIL_LP5814_ADDR="${p#lp5814=}") ;;
      touchxy=*:*:*)    IFS=':' read -r p1 p2 p3 <<< "${p#touchxy=}"; extra+=(-D SIGIL_TOUCH_SWAP="$p1" -D SIGIL_TOUCH_INVX="$p2" -D SIGIL_TOUCH_INVY="$p3") ;;
      pcalcd=*:*)       v=${p#pcalcd=}; extra+=(-D SIGIL_PCA_LCD_RST="${v%%:*}" -D SIGIL_PCA_TP_RST="${v##*:}") ;;
      sdmmc=*:*:*)      IFS=':' read -r p1 p2 p3 <<< "${p#sdmmc=}"; extra+=(-D SIGIL_SD_MMC_CLK="$p1" -D SIGIL_SD_MMC_CMD="$p2" -D SIGIL_SD_MMC_D0="$p3") ;;
      lora=*:*:*:*)     IFS=':' read -r p1 p2 p3 p4 <<< "${p#lora=}"
                        extra+=(-D SIGIL_LORA_CS="$p1" -D SIGIL_LORA_BUSY="$p2" -D SIGIL_LORA_RST="$p3" -D SIGIL_LORA_DIO1="$p4") ;;
      *) echo "boards.conf: unknown periph '$p' for $board"; exit 1 ;;
    esac
  done
fi
[ -n "$boot_outs" ] && extra+=(-D SIGIL_BOOT_OUTS="$boot_outs")
case "$band" in
  2g4|"") extra+=(-D SIGIL_DEFAULT_BAND=0) ;;
  5g)     extra+=(-D SIGIL_DEFAULT_BAND=1) ;;
  dual)   extra+=(-D SIGIL_DEFAULT_BAND=2) ;;
  *) echo "boards.conf: unknown band '$band' for $board (2g4 | 5g | dual)"; exit 1 ;;
esac
case "$role" in
  off|"") extra+=(-D SIGIL_CL_DEFAULT_ROLE=0) ;;
  core)   extra+=(-D SIGIL_CL_DEFAULT_ROLE=1) ;;
  node)   extra+=(-D SIGIL_CL_DEFAULT_ROLE=2) ;;
  *) echo "boards.conf: unknown role '$role' for $board (off | core | node)"; exit 1 ;;
esac
command -v idf.py >/dev/null || { echo "idf.py not found. Install ESP-IDF v5.5 and run: . \$IDF_PATH/export.sh"; exit 1; }

BUILD="build/$board"
# T-Dongle bundle (../tdongle-bundle/build.sh): same board, built to sit beside Rune Link in the
# bundle's partition table, with the "mode link" switch. Its own build directory.
bundle_cfg=""; bundle_def=(-D SIGIL_BUNDLE=)
if [ -n "${SIGIL_BUNDLE_DEFAULTS:-}" ]; then BUILD="build/$board-bundle"; bundle_cfg=";$SIGIL_BUNDLE_DEFAULTS"; bundle_def=(-D SIGIL_BUNDLE=1); fi
# sdkconfig is only generated from the defaults files once, so regenerate it when they change.
# A board can add its own settings in sdkconfig.board.<board> (e.g. PSRAM for a big screen).
board_cfg=""
[ -f "sdkconfig.board.$board" ] && board_cfg=";sdkconfig.board.$board"
for f in sdkconfig.defaults sdkconfig.defaults."$target" sdkconfig.console."$console" sdkconfig.board."$board" ${SIGIL_BUNDLE_DEFAULTS:-}; do
  if [ -f "$f" ] && [ -f "$BUILD/sdkconfig" ] && [ "$f" -nt "$BUILD/sdkconfig" ]; then rm -f "$BUILD/sdkconfig"; fi
done
idf.py -B "$BUILD" \
  -D SDKCONFIG="$BUILD/sdkconfig" \
  -D IDF_TARGET="$target" \
  -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.console.$console$board_cfg$bundle_cfg" "${bundle_def[@]}" \
  -D SIGIL_GPS_RX_PIN="$rx" -D SIGIL_GPS_TX_PIN="$tx" -D SIGIL_GPS_BAUD="$gbaud" "${extra[@]}" \
  build
echo
echo "Built $board ($target, console=$console, GPS rx=$rx tx=$tx @ $gbaud, display=$tft, SD cs=$sd, buttons=$btn, touch cs=$touch, periph=${periph:--}, default band=${band:-2g4}, default role=${role:-off})."
echo "Flash with:  ./flash.sh $board <serial-port>"
echo "The band (2g4 | 5g | dual) is set per chip at runtime and saved on the board."
