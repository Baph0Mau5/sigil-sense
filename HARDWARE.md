# Hardware survey

Real boards inspected on the bench, used as the ground truth for `sigil-sense`
and the flasher. Inspection is read-only; every board gets a full flash backup in
`firmware/backups/` (git-ignored) before anything is written to it.

## Biscuit Crumb

Surveyed 2026-11-13.

### USB / chip

| | |
|---|---|
| USB | `303a:1001` Espressif "USB JTAG/serial debug unit" (bcdDevice 1.02), native USB-Serial/JTAG, cdc_acm → `/dev/ttyACM*` |
| USB serial string | base MAC (unique per board, so it works as a stable ID) |
| Chip | ESP32-C5HR8 rev v1.0: dual-band Wi-Fi 6, BLE 5, 802.15.4, 240 MHz single core, 8 MB embedded PSRAM |
| Flash | external 8 MB (JEDEC mfr 0x20 / dev 0x4017) |
| Crystal | 48 MHz |
| eFuses | secure boot off, flash encryption off, download mode enabled, USB-JTAG enabled → freely flashable/restorable |
| Download mode | esptool auto-resets into the ROM bootloader over USB-Serial/JTAG; no buttons needed |
| Plug-in behaviour | enumerates, then drops and re-enumerates ~13 s later (firmware self-restart); the flasher must debounce |

The README is wrong: Biscuits do have a data USB port, at least the Crumb does.
USB-C is the flashing path.

### Serial console

Completely silent at 115200: no boot log, no reply to `help`, `CMD:*:` or newline.
The stock firmware does not use USB for its protocol, so BLE is its only control channel.

### Flash layout

| Partition | Offset | Size |
|---|---|---|
| nvs | 0x9000 | 20 K |
| otadata | 0xe000 | 8 K |
| app0 (ota_0) | 0x10000 | 4032 K (active) |
| app1 (ota_1) | 0x400000 | 4032 K |

The image is Arduino-ESP32 on IDF v5.5.1, built Nov 12 2025, NimBLE-Arduino 2.5.0. Separately, the firmware
mounts a LittleFS on a second external SPI flash ("CrumbFlash", `/crumbflash`) for
`config/settings.json` and portals. That chip is not covered by the backup.

### BLE (verified live)

Advertising: address = base MAC + 2. The advertisement carries
no name, service UUID `4fafc201-…`, and manufacturer data `0xffff: 42 53 03` ("BS" + `03`,
probably the model byte). The GAP name is user-settable (this one reads "Crumbussy3"), so
match on the service UUID, never the name.
It only advertises while no central is connected. The phone's Biscuit app holds the link
even after the app is closed (iOS keeps it), so Bluetooth had to be turned off on the phone
before the PC could see it. Two masters can't share the board.

| UUID | Props | Role |
|---|---|---|
| `4fafc201-1fb5-459e-8fcc-c5c9c331914b` | service | Biscuit control |
| `beb5483e-…-26a8` | write, write-no-rsp | CMD: `CMD:<name>:<args>\n` |
| `beb5483e-…-26a9` | notify | RSP/DATA stream |
| `beb5483e-…-26aa` | read | status JSON: `{"status":1,"battery":100,"sd":false,"c5Partition":"ota_0","otaProtocol":3,"temperatureC":null,"wroomCpuMhz":null,"c5CpuMhz":null}` (`status` 1 = idle) |
| `beb5483e-…-26ab` | read, write, notify | unknown (quiet during scans) |
| `beb5483e-…-26ac` | read | requires pairing: an unpaired read stalls and drops the link. Don't touch it |
| `0000180a` Device Info | read | Model "Biscuit Crumb", FW "v1.6.2", Mfr "Biscuit Shop", serial empty |
| `fb1e4001-…` (`…4002` write, `…4003` read/notify) | | probably BLE OTA (`otaProtocol:3`) |

Other UUIDs present in the image but not exposed in normal mode: `7dfc9000/9001-…`,
`15190001-…`, `4f860003-…`, `8e0c0001-…`.

Session captured (`CMD:wardriveall:`, about 20 s, 77 detections):
```
RSP:wardriveall:OK
STATUS:2:Scan started: wardriveall
DATA:AP:<ssid>,<bssid>,<channel>,<rssi>,[<auth>]    e.g. DATA:AP:CoffeeShop,02:00:00:60:01:5d,6,-38,[WPA2_PSK]
DATA:BT:<name>,<mac>,<rssi>,BLE                     e.g. DATA:BT:,1F:A1:46:11:5D:88,-96,BLE
```
- SSID and name may be empty (hidden or no name). Lowercase BSSIDs, uppercase BT MACs.
- Auth values seen: `OPEN OWE WPA2_PSK WPA2_ENTERPRISE WPA2_WPA3_PSK WPA2_WPA3_ENTERPRISE`
- Channels seen: 1, 6, 11, 116, 153, so 2.4 + 5 GHz are both covered by `wardriveall`
- No GPS fields: Sigil must geotag (already does)
- Stop: `CMD:stopscan:` → `RSP:stopscan:OK` (`scanstop` and `stop` are also accepted).
  The scan also stops by itself when the BLE client disconnects.
- Parsing note (2026-11-13): SSIDs can contain commas; a parser must not drop those rows.

Other firmware features (from strings): `DATA:FLOCK/FINDMY/AIRTAGPING/HEAP`, modes `wardrive`,
`btwardrive`, `flockwardrive`, `btflockwardrive`. It also carries active and offensive features
(deauth/jam, evil portal, BLE spam). Sigil uses only the passive scan modes.

### sigil-sense port (2026-11-15)

- The stock image has no display code; it has a MAX17048 battery gauge (I2C), an RMT
  (addressable) LED, and the CrumbFlash LittleFS chip. The user confirmed the Crumbs have
  no SD slot and no screen, and there is no GPS.
- Profile `biscuit-crumb`: native USB console, no GPS/display/SD, default cluster role
  node (screenless boards feed a core, which stamps its GPS position on their captures).
  The LED and battery gauge are not driven yet.
- Chip rev v1.0 is older than the other C5 boards (v1.2); the build's minimum rev is v1.0, so it runs.
- Flashing: erase 0x9000-0x10000 first (the stock otadata sits inside sigil-sense's NVS range).

### Open questions

- [x] Capture live GATT, advertised name, `DATA:AP` field order
- [x] What makes it advertise: only when no central is connected
- [ ] Does sigil-sense need to drive the CrumbFlash chip and display, or just ignore them?
- [ ] Board pinout (display, buttons, LED, second flash CS) for a sigil-sense board profile

Backup: `firmware/backups/biscuit-crumb-02000030e320-stock.bin`,
sha256 `0f8e6e8115464ccfaae3350374ef7a95357d56353fb5c03458c5026d3e617a21`.
Restore: `esptool --port /dev/ttyACM0 write-flash 0 <file>`.

## Waveshare ESP32-C5 3.5" touch board

Surveyed 2026-11-13. Exact Waveshare product name not confirmed; the firmware's PlatformIO
env is `ws-c5-35-engine` (so a 3.5" C5 touch LCD board), and its WiGLE header reports
`model=NM-CYD-C5`.

### USB / chip

| | |
|---|---|
| USB | `303a:1001` Espressif "USB JTAG/serial debug unit" (bcdDevice 1.02), cdc_acm → `/dev/ttyACM*`. Identical to the Biscuit Crumb, so VID/PID cannot tell the boards apart |
| USB serial string | base MAC `02:00:00:10:B2:2C` |
| Chip | ESP32-C5HR8 rev v1.2 (ROM `esp32c5-eco3-20250704`), 8 MB embedded PSRAM, 48 MHz crystal |
| Flash | external 32 MB (JEDEC mfr 0x20 / dev 0x4019) |
| eFuses | secure boot off, flash encryption off, all key blocks empty → freely flashable/restorable |
| Download mode | esptool auto-resets into the ROM bootloader; no buttons needed |
| Plug-in behaviour | opening the serial port resets the board (`rst:0x15 USB_UART_HPSYS`), even with DTR/RTS deasserted before open. After an esptool `--after no-reset` session the next connect re-enumerates USB, and a read started at that moment fails; retry once |

### On-board peripherals (from the boot log)

| Part | Detail |
|---|---|
| Display | SPI panel at 40 MHz (driver IC not identified), landscape |
| Touch | FT6336, I2C 0x38 |
| I/O expander | I2C 0x24 |
| PMU | AXP2101 (XPowersLib): battery %, mV, charge state |
| GPS | Quectel LC76G over I2C (0x50/0x54), SDA 27 / SCL 26. Not answering on this unit: every I2C write fails (`GPS` command shows 24/24 cycles failed), no NMEA at all |
| SD | SPI, CS 9. No card inserted during the survey |

### Serial console (115200)

Unlike the Biscuit, this one talks. Full boot log, then a line-based command shell:
`TEST, WIGLE, SDLS [dir], SDCAT <file>, DIAG, PERF, GPS, GPSFIX, ENROLL, NETRESET,
NETSET <id>, SDPUT, SDDEL <path>, SDRMDIR <folder>, REBOOT`.
Only `DIAG`, `PERF`, `GPS`, `SDLS` were run (read-only). `DIAG`/`PERF`/`SDLS` need the SD
card and returned `(no card)`. There is no serial command that streams detections, so
serial is diagnostics only, not a data channel.

It starts capturing on its own at boot: Wi-Fi on 2.4 GHz 13/13 + 5 GHz 8/8 channels,
passive BLE scan, 32768 dedup slots in PSRAM. Logs go to the SD card
(`/umbravox/sessions/WD-*` in WigleWifi-1.6 CSV, `/umbravox/captures/captureNNNN.pcap`, GPX track).
It also runs an ESP-NOW "mesh" for satellite nodes (network id 0 = open).

Boot spams ~3 `i2cWrite(): ESP_ERR_INVALID_STATE` errors every ~130 ms for the first ~6 s
(the GPS poll), and warns `heap: low, 39KB free`.

### Flash layout

| Partition | Offset | Size |
|---|---|---|
| nvs | 0x9000 | 20 K |
| otadata | 0xe000 | 8 K |
| app0 (ota_0) | 0x10000 | 6144 K (active) |
| app1 (ota_1) | 0x610000 | 6144 K (empty) |
| spiffs | 0xc10000 | 3968 K (empty) |
| coredump | 0xff0000 | 64 K |

The table only uses the first 16 MB; the upper 16 MB of the chip is blank. Image is
Arduino-ESP32 (arduino-lib-builder dd8478c) on IDF v5.5.2, app built Nov 7 2026.

### BLE

Advertising: address = base MAC + 2 (`02:00:00:10:B2:2E`), name `Umbravox-10B22E`,
service UUID `47686f73-7445-5350-4272-696467655376` (ASCII "GhostESPBridgeSv"), no
manufacturer data. Serial logs this as the "WarDriveGo" bridge, enabled at boot.

GATT not enumerated: the bridge requires pairing. An unpaired central gets a security
request and is dropped after 30 s (`link security encrypted=0 authenticated=0 bonded=0`).
Pairing writes a bond to the board's NVS, so it was not done in a read-only survey.
Like the Biscuit, it stops advertising while a central is connected (zero adverts seen in
20 s while something else, probably the phone, held the link).

UUIDs present in the image (not verified live):
- GhostESP bridge: service `47686f73-…`, characteristics `0147686F-…5852` ("…BridgXR"),
  `0247686F-…5854` ("…BridgXT"), `0347686F-…525443` ("…BriLRTC")
- Biscuit-compatible set: service `4fafc201-…`, `beb5483e-…-26a8/26a9/26aa`, with the
  same wire format: `RSP:%s:OK`, `STATUS:1:Ready`, `STATUS:2:Scan started: %s`,
  `DATA:AP:%s,%s,%u,%d,%s`, commands `scanap`, `wardrive`, `wardriveall`, `stopscan`.
  No `DATA:BT` string, so BLE detections may not be forwarded. If this service is reachable
  after pairing, the same `DATA:AP` / `DATA:BT` parsing as the Pro should work as is.

### Open questions

- [ ] Pair with the board (needs the user's go-ahead) and capture the live GATT + a scan session
- [ ] Is the Biscuit-compatible service exposed at the same time as the GhostESP bridge, or a separate mode?
- [ ] Why the LC76G GPS is silent on this unit (hardware fault, or module not fitted?)
- [ ] Exact Waveshare model, display driver IC, full pinout for a sigil-sense board profile
- [ ] Flasher: how to tell this board from a Biscuit Crumb when both are `303a:1001` (chip
      rev + flash size via esptool: C5 v1.0/8 MB vs v1.2/32 MB, or the MAC OUI)

### sigil-sense port (2026-11-15)

Pins from Waveshare's own examples (github.com/waveshareteam/ESP32-C5-Touch-LCD-3.5, `07_lvgl_demo`,
`01_exio`, `03_SD_Card`); the board is the ESP32-C5-Touch-LCD-3.5 (ESP32-C5-WROOM-1U-N32R8).

| Part | Pins / address |
|---|---|
| SPI bus (LCD + SD) | SCLK 6, MOSI 7, MISO 2 |
| LCD ST7796 320x480 | CS 8, DC 5; MADCTL 0x48 (BGR, mirror X), inversion on, 40 MHz; Waveshare's init sequence |
| SD | CS 9 |
| I2C bus | SDA 27, SCL 26 (400 kHz) |
| I/O expander (CH32V003 fw) | 0x24: reg 0x02 direction, 0x03 outputs, 0x05 backlight PWM; EXIO0 touch reset, EXIO1 LCD reset, EXIO5 power |
| Touch FT6336 | 0x38, INT GPIO 3 (polled, not used) |
| Also on board | AXP2101 PMU, QMI8658 IMU, PCF85063 RTC, LC76G GPS (I2C), BF3901 camera (not used) |

Profile `waveshare-c5-touch-35`: portrait, UI 160x240 drawn at 2x; the frame buffer is in PSRAM
(`sdkconfig.board.waveshare-c5-touch-35` turns PSRAM on for this board only). GPS not supported yet
(LC76G talks Quectel's I2C protocol, and it did not answer in the survey). Flashed 2026-11-15
after re-reading the first 16 MB (identical to the backup): boots clean, SD ready, dual-band.
The user confirmed the screen orientation is right (2026-11-15). GPS: none is wired to this unit yet (user, 2026-11-15), which explains the silent LC76G in the survey; GPS support is on hold until one is fitted.

Backup: `firmware/backups/waveshare-c5-02000010b22c-umbravox.bin` (full 32 MB),
sha256 `c1049fe9d50012d3a424747075dd1d79e704d8b74b03cf16e000bd44209c5fff`.
Restore: `esptool --port /dev/ttyACM0 write-flash 0 <file>`.

## AWOK Dual C5, white port

Surveyed 2026-11-13. The board carries two separate ESP32-C5 chips, one per USB port. This
section is the white port; the other port has its own section below.

### USB / chip

| | |
|---|---|
| USB | `10c4:ea60` Silicon Labs CP2102 USB-UART bridge (bcdDevice 1.00), cp210x → `/dev/ttyUSB*` |
| USB serial string | `0001`, not unique: it cannot identify the board. Use the MAC read over esptool or from Marauder's `info` |
| Chip | ESP32-C5HR8 rev v1.0 (ROM `esp32c5-eco2-20250121`), 8 MB embedded PSRAM, 48 MHz crystal |
| MAC | base / station `02:00:00:20:D2:4C`, AP `…:4D` |
| Flash | external 8 MB (JEDEC mfr 0x20 / dev 0x4017) |
| eFuses | secure boot off, flash encryption off → freely flashable/restorable |
| Download mode | esptool auto-resets via the CP2102's DTR/RTS; no buttons needed. 921600 baud works (8 MB read in 119 s) |
| Plug-in behaviour | opening the port resets the board (`rst:0x1 POWERON`), even with DTR/RTS deasserted first. Allow ~5 s for boot before sending commands |

### Serial console (115200)

Boot log, then the Marauder banner and a `> ` prompt. Commands are echoed back as `#<cmd>`.

- `info` → `Firmware: Marauder`, `Version: v1.17.0`, `Hardware: Marauder v8`, `ESP-IDF: v5.5.1-…`,
  `Station MAC:`, `AP MAC:`, `SD Card: Not Connected`, `Battery Monitor: not supported`
- `protocolinfo` (with no `--machine <id>`) prints nothing; there was no `@MARAUDER:{…}`
  line. `parse_marauder_info` still gets hardware and version from `info`.
- No SD card fitted (`Failed to mount SD Card`), so nothing is logged on the board itself.
- It has a working GPS. No fix right after boot, a fix within a few minutes; wardrive rows
  carry lat/lon/alt/accuracy and UTC time.

`wardrive` (captured live, 2.4 + 5 GHz, Wi-Fi and BLE interleaved):
```
<n> | <BSSID>,<ssid>,[<auth>],<YYYY-MM-DD hh:mm:ss UTC>,<channel>,<rssi>,<lat>,<lon>,<alt>,<acc>,WIFI
<name><mac>,,[BLE],<YYYY-MM-DD hh:mm:ss UTC>,0,<rssi>,<lat>,<lon>,<alt>,<acc>,BLE
```
- Wi-Fi rows have a `<n> | ` counter prefix and an uppercase BSSID; BLE rows have neither.
- BLE rows glue the name and the address together with no separator
  (`LHB-DE2A7B03d5:a2:d7:51:f4:10`), and an unnamed device prints its address twice
  (`40:76:61:79:6f:2340:76:61:79:6f:23`). The address is the last 17 characters of field 1.
- Commas in SSIDs are not escaped.
- Auth values seen: `[OPEN] [WPA2] [WPA2_PSK]`. Channels seen: 157 (5 GHz).
- With no GPS fix, `wardrive` printed no rows at all in a 12 s test (that run was mixed with
  `gpsdata` output, so treat this as likely, not proven).
- Noise lines appear in the stream, e.g. `AP config set error, Maurauder SSID might visible : err=0x3005`.

`scanall` (no GPS): `<rssi> Ch: <ch> <bssid> ESSID: <essid> <2 hex bytes>`; a hidden SSID
shows the BSSID as the ESSID. Also station lines: `<n>: ap: <bssid> -> sta: <mac>`.
`sniffbt`: `<rssi> Device: <name or mac>`.
`stopscan` → `0` then `Stopping WiFi tran/recv` (or `Stopping GPS data updates`).
`gpsdata` keeps printing a `==== GPS Data ====` block until `stopscan`.

Parsing pitfalls found 2026-11-13 on these rows:
channel was always 0; unnamed BLE devices got a doubled 35-character MAC; BLE names were
dropped; SSIDs containing commas were split.

### Flash layout

| Partition | Offset | Size |
|---|---|---|
| nvs | 0x9000 | 20 K |
| otadata | 0xe000 | 8 K |
| app0 (ota_0) | 0x10000 | 3264 K (active) |
| app1 (ota_1) | 0x340000 | 3264 K (empty) |
| spiffs | 0x670000 | 1536 K |
| coredump | 0x7f0000 | 64 K |

Arduino-ESP32 (arduino-lib-builder 45c1b25) on IDF v5.5.1, built Nov 12 2025.

### BLE

No advertisement from this chip's MAC range (`3C:DC:75:…`) in a 12 s scan while it was
wardriving. Serial is the control channel.

### Open questions

- [x] Survey the board's other USB port: second C5, same CP2102 identity (next section)
- [ ] Confirm `wardrive` output when there is no GPS fix
- [ ] Flasher: two CP2102s with the same `0001` serial can only be told apart by USB port path or chip MAC
- [ ] Board pinout (display, touch, GPS UART, SD, LED) for a sigil-sense profile

Backup: `firmware/backups/awok-dual-c5-02000020d24c-marauder.bin` (full 8 MB),
sha256 `58a4957b496c1f86bcc556bfe61f6757350a772b820b6121c0307029bdc1946b`.
Restore: `esptool --port /dev/ttyUSB0 --baud 921600 write-flash 0 <file>`.

## AWOK Dual C5, orange port ("ESP32-C5 Scanning Satellite" firmware)

Surveyed 2026-11-13. The second ESP32-C5 on the same board, reached through the orange (Flipper side) port.

### USB / chip

| | |
|---|---|
| USB | `10c4:ea60` CP2102, serial string `0001`: byte-for-byte the same USB identity as the white port. Only the chip MAC or the physical USB port path tells the two apart |
| Chip | ESP32-C5HR8 rev v1.0 (ROM `esp32c5-eco2-20250121`), 8 MB PSRAM, 48 MHz crystal |
| MAC | base `02:00:00:20:D1:AC` |
| Flash | external 8 MB (JEDEC mfr 0x20 / dev 0x4017) |
| eFuses | secure boot off, flash encryption off → freely flashable/restorable |
| Download mode | esptool auto-reset via DTR/RTS, no buttons; 921600 baud works |

### Serial console (115200)

ROM boot log, one Wi-Fi error line (`can not get wifi protocol under WiFi band mode
WIFI_BAND_MODE_AUTO`), then silence: nothing in 20 s, no reply to newline or `help`.
The image contains status strings (`[MAIN] Searching for Core...` etc.) but none were printed,
so they are probably compiled out or sent elsewhere. No serial control or data channel.

### Firmware

Not Marauder. The image identifies itself as "ESP32-C5 Scanning Satellite": a headless
scanner that is driven entirely over ESP-NOW by a "Core" device. From its strings:

- State machine: SEARCHING → PAIRED → WAITING_ROLE → role assigned; falls back to SEARCHING
  on Core heartbeat timeout.
- Messages: `ROLE_ASSIGN` (with a `flockHunt` flag), `CONFIG_UPDATE` (channel list + dwell),
  `STOP_SCAN`, `HEARTBEAT`, `FW_VERSION`, `CONFIG_REQUEST`, `OTA_COMMAND` (SSID + URL),
  `DEAUTH_ASSIGN`/`DEAUTH_STATS`. Optional ESP-NOW encryption (PMK/LMK derived from a key).
- Roles include a promiscuous Wi-Fi scanner and a BLE scanner. It also has a deauth role;
  Sigil would not use that.
- This is Biscuit Shop's Biscuit Node firmware, version v1.2.14 on this unit (the
  web flasher currently ships 1.2.6, so it has been updated since, probably over the air).
  Its "Core" is a Biscuit Pro/Ultra, not the Marauder chip on the white port.

Same toolchain as the Marauder chip: arduino-lib-builder 45c1b25, IDF v5.5.1, built
Nov 12 2025 10:18:17 (identical timestamp, which is the core library's, not the app's).

### Flash layout

| Partition | Offset | Size |
|---|---|---|
| nvs | 0x9000 | 20 K |
| otadata | 0xe000 | 8 K |
| app0 (ota_0) | 0x10000 | 1920 K (active) |
| app1 (ota_1) | 0x1f0000 | 1920 K (holds an image too) |
| spiffs | 0x3d0000 | 128 K |
| coredump | 0x3f0000 | 64 K |

A 4 MB layout on an 8 MB chip; the upper 4 MB is blank.

### What this means for Sigil

- As shipped, this chip gives Sigil nothing over USB. To use it, flash `sigil-sense` onto it
  (the README's "one port per C5" plan holds: both chips are independently flashable).
- With sigil-sense on this chip and stock Marauder on the other, one board could give two
  radios; Marauder's chip owns the GPS.

### Open questions

- [x] Who is the "Core": a Biscuit Pro/Ultra (see the Biscuit Shop vendor section)
- [ ] Which chip drives the display, touch, GPS and SD; what is wired to this second chip
- [ ] BLE: not scanned for this chip

Backup: `firmware/backups/awok-dual-c5-02000020d1ac-port2.bin` (full 8 MB),
sha256 `262e725e7d202e4171740693b3dcc4f0edaac73f5ec7c5c64ac81e5ca56a15bb`.
Restore: `esptool --port /dev/ttyUSB0 --baud 921600 write-flash 0 <file>`.

## AWOK Dual C5 Touch, second unit (WardriveESP v1.7.7 by RocketGod, for the WardriveGO app)

Plugged in 2026-11-14 by its white port. The user confirmed it is the same model as the
AWOK surveyed on 2026-11-13 but a different unit, running RocketGod's WardriveESP firmware.
Nothing was written to it. The firmware was examined from the backup (strings and data
tables only), plus a passive BLE scan and the boot log.

| | |
|---|---|
| USB | `10c4:ea60` CP2102, serial string `0001` (same identity as the first unit's bridges) |
| Chip | ESP32-C5HR8 rev v1.2 (ROM `esp32c5-eco3-20250704`; the first unit is rev v1.0), 8 MB PSRAM |
| MAC | `02:00:00:10:C3:A0`; BLE address is base + 2 (`…:09:A2`) |
| Flash | 8 MB chip, image header says 4 MB |
| Layout | nvs 20 K, otadata, phy_init, `ota_0` and `ota_1` 1920 K each from `0x20000` |
| Firmware | ESP-IDF project `wardrive_bridge`, one source file (`main/wardrive_bridge.c`), IDF v5.5.6, NimBLE. Slot 0 built 2026-11-03, slot 1 (active) built 2026-11-06, version string `1.7.7` |
| Download mode | esptool auto-reset works; 921600 baud read 8 MB in 109 s |
| Plug-in behaviour | took about 2 minutes to appear on USB after being plugged in |

Backup: `firmware/backups/awok-dual-c5-touch-02000010c3a0-wardriveesp.bin` (full 8 MB),
sha256 `74ef0b13d3fde55412afbdd58b8e1908acb36032cb3fcf8ac8e8e6385a72c126`.
Restore: `esptool --port /dev/ttyUSB0 write-flash 0 <file>`.

sigil-sense was flashed to this unit's white-port chip on 2026-11-14 at the user's
request (profile `awok-dual-c5-touch`; WardriveESP is no longer on that chip, restore with the
backup above). Verified over serial: clean boot, dual-band Wi-Fi (36 APs on channels 1-11, 44,
157 in 15 s), BLE, and GPS NMEA on RX pin 14 at 115200 baud (9600 gives nothing). Not yet
verified: the screen picture (ILI9341, CS 23, DC 24, backlight 8 assumed active-high, portrait),
touch (XPT2046, CS 9), and the SD card (mount timed out: no card fitted, or CS 10 is wrong on
this board). The display and touch pins come from the *first* unit's Marauder backup.
The orange-port chip has not been touched or backed up yet.

### How its Bluetooth bridge works

GATT service (table found in the image; same "GhostESP bridge" family as the Waveshare's
Umbravox firmware, with two more characteristics):

| UUID | ASCII of the UUID | Role (from the name and nearby strings) |
|---|---|---|
| `47686f73-7445-5350-4272-696467655376` | `GhostESPBridgeSv` | service |
| `0147686f-7374-4553-5042-726964675852` | `…BridgXR` | RX: phone writes commands |
| `0247686f-7374-4553-5042-726964675854` | `…BridgXT` | TX: board notifies the data stream |
| `0347686f-7374-4553-5042-72694c525443` | `…BriLRTC` | CTRL |
| `0447686f-7374-4553-5042-72694f544144` | `…BriOTAD` | OTA data (firmware update over BLE) |
| `0547686f-7374-4553-5042-726964675354` | `…BridgST` | status |

- The board is a radio front end; the phone is the brain. It streams text lines as
  notifications on TX (the boot log showed bursts of notifies on attribute handle 18 within
  8 s of a reset): `WD:AP ts= bssid= ssid_hex= rssi= ch= auth= hidden=`, `WD:BT ts= mac=
  type= rssi= name_hex= mfg= conn=`, `WD:GPS`, `WD:STATUS`, `WD:HEALTH`, `WD:CAPS`,
  `WD:BOOT`, `WD:MODE`, `WD:SD`, `WD:OTA`, plus `WD:HS` / `WD:PMKID` / `WD:CLIENT` in
  capture mode and `WD:CSI…` in CSI mode. SSIDs and names are hex-encoded.
- Commands (text, the same set the firmware's help prints): `info`, `status`, `link`,
  `drop`, `sd …`, `ch 1,6,11 | all`, `start`, `stop`, `bt on|off`, `cap on|off`, `csi …`,
  `led …`, `coproc …`, `reboot`. Modes are exclusive: Wi-Fi scan, Bluetooth scan, capture, CSI.
- Several boards, one app. `WD:CAPS` tells the app each board's bands and channels, and
  the firmware says "the app re-splits channels when a board links or drops". So the app
  links to several boards at once and divides the channel list between them.
- Status beacon while linked. A linked board cannot be connected to, but it keeps
  advertising (non-connectable, about once a second). Seen live from this board and from a
  second WardriveESP board at `02:00:00:10:C4:16` (probably this unit's other chip):
  service UUIDs `…BridgST` and 16-bit `0x5744` ("WD") with 6 bytes of service data, and
  manufacturer data `0xffff`: `57` ("W"), a state byte, a 3-byte counter, `17 07` (matches
  version 1.7.7), the last two address bytes, then the name of the device holding the
  link in clear text (a tablet's Bluetooth name here). The field meanings other than the
  name and address bytes are guesses.
- One host at a time. If a USB host opens a session (`wdusb` / `hello`, answered with
  `WD:USB pong`), the firmware turns Bluetooth off and lets the phone go ("USB host holds
  the board: letting the Bluetooth phone go"). `drop` disconnects the phone so another can link.
- Offline runs. With no host linked it logs to the SD card as `/sd/runs/run_<n>.csv`
  (WiGLE CSV 1.4 header, 11 columns) and the app later pulls the files over the link with
  `sd list` / `sd read <file> <offset> <len>` (base64 chunks with a CRC), then `sd del`.
- Co-processor link. On two-chip boards it talks to the second chip over UART0 with a
  `WDCP` protocol (`hello`, `batt`, `stat`, `mode btc|wifi|off`), using it as a second radio
  (Bluetooth Classic or 2.4 GHz Wi-Fi) and for the battery gauge. Board names in the image:
  `awok_dual_c5`, `koko_v8`, `marauder_mini_v3`, `biscuit_pro`, `biscuit_ultra`,
  `biscuit_dual`, `crumb`, `ghostboard`, `poltergeist`, `waveshare_c6_lcd147`.
- Displays it drives: SSD1306 128x32, ST7735 128x128, ST7789 172x320, ILI9341 240x320,
  identified at boot by reading the panel ID ("koko lcd probe", "mini lcd probe").
- Also in it: OTA with rollback (`WD:BOOT … rolled_back=`), a MAX17048 battery gauge
  over I2C, an LED ring with alert patterns, crash records (`WD:CRASH`), and a clock set
  from the host or GPS.

Not done: no GATT connection (the board was linked to the user's tablet the whole time,
and the Waveshare's version of this bridge requires pairing), no `wdusb` session (it would
have dropped the tablet). Typing `info` / `status` / `link` on the UART got no reply, so the
console is not on plain UART text input. Opening the serial port resets the board, which
interrupted the tablet link for a few seconds each time.

### What this means for Sigil

- The stream format is simple and documented above; a parser for `WD:AP` /
  `WD:BT` / `WD:GPS` lines would let a host use a WardriveESP board over USB without
  reflashing it (needs the `wdusb` handshake, not yet observed).
- Ideas worth borrowing for sigil-sense: the status beacon while linked, the app splitting
  channels across several boards, pulling SD runs over the link in checked chunks, and
  identifying the panel at boot instead of per-board builds.
- The beacon leaks the holder's device name to anyone nearby; if Sigil copies the idea it
  should not broadcast names.

## AWOK Dual C5 Touch: vendor documentation (looked up 2026-11-13)

AWOK has no hardware repo (no schematic or pinout published on GitHub). What exists:

- `github.com/AWOK559/C5_Py_Flasher`: the official flasher, and the only place the ports are documented.
- `github.com/AWOK559/ESP32Marauder`: a fork of upstream Marauder.
- Store pages (awokdynamics.com, lab401.com) were rate-limited and could not be read; the
  two "store listing" lines below come from search-result summaries only, so treat them as unverified.

### Port mapping (from the C5_Py_Flasher README)

| Port | Chip role | Firmware AWOK ships for it |
|---|---|---|
| White | "Screen" chip | Marauder `_v8.bin` (matches the survey: `Hardware: Marauder v8`) |
| Orange | "F0 side" (Flipper Zero side) chip | Marauder `_esp32c5_devkit.bin`, or Biscuit via `codehedge.github.io/diy_node_web_flasher`, target "AWOK Dual C5 Touch (ESP32-C5)" |

So the second port surveyed above is the orange port. The "ESP32-C5 Scanning Satellite"
firmware found on it is the Biscuit Node firmware (confirmed against the image in
`codehedge/diy_node_web_flasher`), so its "Core" is a Biscuit Pro/Ultra, not the Marauder chip next to it.

The Dual C5 Mini uses the same scheme: white = `_dual_mini_c5.bin`, orange = `_esp32c5_devkit.bin`.

### How AWOK's flasher works (reference for Sigil's)

- Waits for a new serial port to appear, asks for confirmation, flashes at 921600 baud
  with esptool, then hard-resets. Needs the CP210x driver.
- Flashes `bootloader.bin` + `partitions.bin` (+ optional `ota_data_initial.bin`) + the app.
- It does not identify which chip it is talking to: the user must pick the right colour port.
- The README asks for a USB-C to USB-A cable (C-to-C may not work on this board).

### Pin assignments (from upstream Marauder `configs.h`, not checked against the board)

| Function | White port chip (`MARAUDER_V8`) | Orange port chip (`MARAUDER_C5` devkit build) |
|---|---|---|
| Display | ILI9341, 240 px wide, touch | none |
| SD | CS 10, shares the display SPI bus | CS 10, MISO 2, MOSI 7, SCK 6 |
| GPS | UART1, TX 14 / RX 13 | UART1, TX 14 / RX 13 |
| I2C | SCL 4 / SDA 5 | not defined |
| RGB LED (NeoPixel) | 27 | 27 |
| Activity LED | 28 | none |
| Battery monitor | enabled in the build (the board reported "not supported") | none |

Both builds expect the GPS on the same UART pins, which fits the store listing's claim
that the GPS (Airoha AG3335) feeds both chips. The display SPI pins live in Marauder's
TFT_eSPI setup, not `configs.h`, and were not looked up.

Store listing (unverified): two ESP32-C5-WROOM modules; one drives the screen, the other is
usable over CLI or the GPIO pins.

## Marauder Mini v3 (stock ESP32 Marauder v1.19.0)

Surveyed 2026-11-13.

### USB / chip

| | |
|---|---|
| USB | `10c4:ea60` Silicon Labs CP2102N (product string differs from the AWOK's plain "CP2102"), cp210x → `/dev/ttyUSB*` |
| USB serial string | 32 hex characters, unique per board, so `/dev/serial/by-id` is a stable ID here (unlike the AWOK's `0001`) |
| Chip | ESP32-C5HR8 rev v1.0, 8 MB embedded PSRAM, 48 MHz crystal |
| MAC | base / station `02:00:00:20:D3:E0`, AP `…:E1` |
| Flash | external 8 MB (JEDEC mfr 0x20 / dev 0x4017) |
| eFuses | secure boot off, flash encryption off → freely flashable/restorable |
| Download mode | esptool auto-reset via DTR/RTS, no buttons; 921600 baud works |
| Plug-in behaviour | took about 3 minutes to show up on USB after the previous board was unplugged (probably just when it was plugged in or switched on; not investigated) |

Flash layout is identical to the AWOK white-port chip (app0/app1 3264 K, spiffs 1536 K,
coredump 64 K; app1 empty). Same core build: arduino-lib-builder 45c1b25, IDF v5.5.1.

### Serial console (115200)

Same Marauder shell as the AWOK, newer version. `info` → `Hardware: Marauder Mini v3`,
`Version: v1.19.0`, `App partition: app0`, `SD Card: Connected`, `SD Card Size: 29818MB`.
New commands compared with v1.17.0: `remoteid`, `csimotion`, `sniffbt -t ibeacon`.
`protocolinfo` again printed nothing. Working GPS with a fix. No BLE advertisement from
the board in a 12 s scan.

`settings` prints secrets in clear text: the saved Wi-Fi password, the WiGLE API name and
token (`wu`, `wt`) and the WDGWars key (`wdg_key`). Sigil must never log or display the output
of `settings`. The flash backup contains the same secrets (file is mode 600, git-ignored).

`wardrive` row format changed between v1.17.0 and v1.19.0 (both captured live):
```
v1.17:  <n> | <BSSID>,<ssid>,[<auth>],<datetime>,<channel>,<rssi>,<lat>,<lon>,<alt>,<acc>,WIFI
v1.19:  <n> | <BSSID>,<ssid>,[<auth>],<datetime>,<channel>,<freq MHz>,<rssi>,<lat>,<lon>,<alt>,<acc>,,0,WIFI
v1.19:  <name><mac>,,[BLE],<datetime>,0,0,<rssi>,<lat>,<lon>,<alt>,<acc>,,0,BLE
```
v1.19 adds Frequency and the two trailing columns (RCOIs empty, MfgrId 0), so serial rows now
match the WiGLE 1.6 column set, and it replaces commas in SSIDs with `_`. The serial echo of a
BLE row still glues name and address together; the row written to the SD file has the address only.
A parser must handle both layouts (an earlier one read the frequency as the channel).

Starting `wardrive` over serial also starts a log file on the SD card. The survey's 20 s test
created `/wardrive_2.log` on this board's card.

### Pinout and sigil-sense on this board (2026-11-14)

The display pins are not in upstream Marauder's public files (its `configs.h` values for this
board are leftovers from classic-ESP32 boards and are impossible on a C5). They were recovered
by disassembling the board's own Marauder backup (the `SPI.begin` and pin-setup calls):

| Function | Pin(s) | Status |
|---|---|---|
| SPI bus (display + SD) | SCLK 6, MOSI 7, MISO 2 | from the backup; SCLK/MOSI work with sigil-sense (no SPI errors) |
| Display | ST7735, 128x128, CS 23, DC 24, no reset pin (software reset), backlight 5 active-low | from the backup; picture not yet confirmed by eye |
| SD card | CS 10 | upstream config |
| GPS | UART1, ESP RX 14 / TX 13, 115200 baud | verified: valid NMEA and a 3D fix, 27-30 satellites (9600 gives garbage) |
| Buttons | L 0, C 1, U 8, R 9, D 4 (pull-ups) | upstream config, unused so far |
| Console | UART0 through the CP2102N (GPIO 11/12) | verified |

sigil-sense was flashed to this board on 2026-11-14 (Marauder is no longer on it; restore
with the backup below). Results over 20 s in dual-band mode: 84 unique APs on channels 1-11,
44, 153 and 157, 55 unique BLE devices, GPS fix on every record, about 4 KB/s of output and no
malformed lines. `id`, `band`, `stop`, `scan`, `gpsbaud` and `nmea` commands all work.

The first build that ran had three faults, all fixed: (1) radio callbacks wrote straight to the
115200-baud console, which saturated and starved everything else: Wi-Fi reported 2 frames then
nothing, and no command was answered; output now goes through a queue and each device is
reported at most once every 2 s; (2) BLE scanned continuously and left Wi-Fi no air time, now
50 ms in every 100 ms; (3) the GPS baud default was 9600.

Standalone build (later on 2026-11-14): the user confirmed the screen picture is correct
(placement, orientation, colours), so the display pins, the 2/3 pixel offsets and MADCTL `0xC8`
are verified. Added and verified over serial: SD card logging on the shared SPI bus (MISO 2,
CS 10; the card mounts, never formatted) writing WiGLE CSV to `/sigil/sigil_<nnnn>.csv`,
about 127 rows in 36 s. The five-way switch (L 0, C 1, U 8, R 9, D 4) was
confirmed by the user: all five directions work as mapped. A crash loop in one intermediate build (a task stack
overflow) left about 16 near-empty `sigil_00xx.csv` files in `/sigil` on this card.

Restore Marauder: `esptool --port /dev/ttyUSB0 write-flash 0 firmware/backups/marauder-mini-v3-02000020d3e0-marauder.bin`.

### SD card contents

Flat layout in the card root, one numbered file per scan session:
`wardrive_<n>.log` (two existing: 906 KB and 1.16 MB), `wardrive_poi_<n>.gpx`,
`<mode>_<n>.pcap` (`probe`, `ap_sta`, `beacon`, `eapol`, `deauth`, `packet_rate`),
`<mode>_<n>.log` (`remoteid`, `pingscan`, `Airtags`, `evil_portal`), `remoteid_<n>.gpx`,
and directories `SCRIPTS`, `recon`, `spiffs`. The index is the lowest unused number.
There is no serial command to read a file's contents, only `ls`.
No `.wigle` / `.wdg` sidecars exist, so no direct upload has completed from this card.

## How Marauder uploads to WiGLE and WDGWars

From upstream source (`master`: `WiFiScan.cpp`, `CommandLine.cpp`, `Buffer.cpp`, `WigleFormat.h`),
cross-checked against the v1.19.0 board where possible. Nothing was uploaded during the survey.

### The file

`wardrive_<n>.log` is a WiGLE CSV despite the `.log` name:
```
WigleWifi-1.6,appRelease=<ver>,model=ESP32 Marauder,release=<ver>,device=ESP32 Marauder,display=SPI TFT,board=ESP32 Marauder,brand=JustCallMeKoko
MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,CurrentLongitude,AltitudeMeters,AccuracyMeters,RCOIs,MfgrId,Type
88:9E:68:..,<ssid>,[WPA2_PSK],2026-11-14 07:25:44,157,5785,-71,<lat>,<lon>,19.76,2.25,,0,WIFI
e4:93:8b:..,,[BLE],2026-11-14 07:25:44,0,0,-64,<lat>,<lon>,19.76,2.25,,0,BLE
```
- Frequency: ch 1-13 → `2407 + 5·ch`, ch 14 → 2484, ch 32-177 → `5000 + 5·ch`, else 0.
- BLE rows: empty SSID (the device name is not saved), channel 0, frequency 0.
- Times are UTC from the GPS. Each MAC is written once per session (dedup).
- The file is only created when the GPS module is present; a POI file `wardrive_poi_<n>.gpx`
  is opened alongside it.

### Which files get sent

`upload -d <wdg|wigle|both>` (CLI), or the touch menu:
1. Joins the saved Wi-Fi as a station (fails with `Failed to connect to saved WiFi`).
2. Walks the SD root for names starting `wardrive_` or `wigle-`, skipping anything ending
   `.wigle`, `.wdg` or `.gpx`.
3. Uploads each one whole, streamed in 1 KB chunks.
4. On success writes a sidecar next to it, `<file>.wigle` or `<file>.wdg`, containing
   `uploaded=<gps datetime>` and `uploaded_uptime_ms=<millis>`. A sidecar means "already sent".
   The CLI path passes `retry=true`, which ignores sidecars and re-uploads everything.
5. Disconnects Wi-Fi and returns to idle.

### The requests

Both are HTTPS `multipart/form-data` POSTs with boundary `----ESP32BOUNDARY`, one part
`name="file"; filename="/wardrive_<n>.log"` (leading slash included),
`Content-Type: application/octet-stream`, `User-Agent: ESP32Uploader/1.0`, `Accept: application/json`.
TLS certificates are not verified (`setInsecure()`).

| | WiGLE | WDGWars |
|---|---|---|
| Endpoint | `POST https://api.wigle.net/api/v2/file/upload` | `POST https://wdgwars.pl/api/v2/upload-csv` |
| Auth | `Authorization: Basic base64(<API name>:<API token>)` | `X-API-Key: <key>` |
| Extra form field | `donate=on` | none |
| Success test | response contains `200 OK` | response contains `202 Accepted` or `"ok":true` |
| Failure | "WIGLE Failed" | a short reason is pulled from the response body |

Credentials live in Marauder settings as `wu` / `wt` (WiGLE) and `wdg_key` (WDGWars). They
are loaded by dropping `/wigle_api_name.txt`, `/wigle_api_token.txt`, `/wdg_key.txt` on the
SD card; the firmware imports each and deletes the file.

### What this means for Sigil

- sigil-sense now uploads from the board itself to WiGLE, WDGWars and Wardrift (2026-11-14; see
  `firmware/sigil-sense/README.md`). Network join, TLS and key checks verified on the Mini v3;
  no file sent yet.
  The two requests above are the whole protocol; Sigil can do them itself with proper TLS.
- A Sigil-written CSV with the same 14 columns should be accepted by both services.
  Sigil's header currently says `WigleWifi-1.4` while using the 1.6 column set (Marauder
  says `WigleWifi-1.6`). Not tested against either service.
- The sidecar idea (`.wigle` / `.wdg` marker per file, per service) is a simple way to track
  what has been sent.
- WDGWars' response format and limits were read from client code only; its API docs were not consulted.

## Biscuit Pro (stock Biscuit firmware v1.6.32)

Surveyed 2026-11-13, over BLE only.

### USB

Did not enumerate at all, on two attempts. The kernel logged no new USB device (no serial
port, no `lsusb` entry) while the board was running and advertising over BLE; the laptop's
USB-C port did register a partner and supplied power. According to Biscuit Shop's own flasher
(see "Biscuit Shop vendor documentation" below) the Pro should appear as CH340 USB-serial
ports for its two chips, so this is a cable or connection fault to chase, not a charge-only design.

Third attempt, different cable (23:38): it enumerated for 2 seconds and then dropped off
the bus, with nothing for the following minute:
- `1a86:8091` "USB HUB" (WCH CH334/CH335-family, high-speed, 4 ports) at the top level
- `1a86:7523` "USB Serial" (CH340, bcdDevice 2.64, no serial string) on hub port 2 → `ttyUSB0`

So the first cable was charge-only, and the Pro's USB is an on-board hub with CH340 bridges
behind it. Only one CH340 appeared before the disconnect; the second (for the other chip) is
expected on another hub port. The CH340 has no serial string, so the two bridges can only be
told apart by hub port number or by asking esptool for the chip type. Why it dropped after 2 s
is not known (loose plug, power dip, or the board switching off).
Fourth session (2026-11-14, 08:06 to 08:21): the fault is on the Pro, not the cable or the PC.
- Via a Belkin USB-C hub (Genesys `05e3:0626`/`05e3:0610`), then directly on the laptop's
  USB-C port: board powered and advertising over BLE, Type-C attach detected and VBUS supplied,
  but zero USB events in the kernel log (no hub, no CH340, no errors). Holding BOOT while
  plugging in made no difference (it should not: the hub and CH340s are separate chips).
- Control: the same cable on the same laptop port enumerated the Marauder Mini v3 at once
  (CP2102N, `ttyUSB0`, 08:19:42). Moved straight back to the Pro: silent again.
- So power reaches the board but the data pair does not get to its on-board hub. Suspects: the
  Pro's USB-C socket (damaged or one-sided D+/D-), or the CH334-family hub chip itself. Flipping
  the plug at the Pro end (08:22) changed nothing. An A-to-C cable into the
  laptop's USB-A port (08:29) was also silent, and that cable and port then enumerated the
  Biscuit Ultra at once (08:31), so they carry data. Not yet tried: a wiggle test.

Consequences: no chip ID, no eFuse check, no flash layout and no flash backup for this board,
and no known way yet for the flasher to reach it.

### Architecture (from the status JSON)

Two chips: an ESP32 WROOM (the BLE-facing main chip) plus an ESP32-C5 radio, each with
its own OTA slot. Status characteristic `…26aa`:
```
{"status":1,"battery":100,"c5Connected":true,"c5State":1,"otaProtocol":3,
 "wroomPartition":"ota_0","c5Partition":"ota_0","wroomHeap":[24844,180756],
 "c5Heap":[25912,161468],"temperatureC":23.60,"wroomCpuMhz":240,"c5CpuMhz":240}
```
Temperature rose from 23.6 °C to 29.6 °C over a 20 s scan.

### BLE (verified live)

Advertising: `02:00:00:40:F3:CE` (public), service UUID `4fafc201-…`, manufacturer data
`0xffff: 42 53 01` ("BS" + `01`; the Crumb sends `03`, so the third byte is the model:
01 = Pro, 03 = Crumb). Unlike the Crumb, the advertisement does carry the name
(user-set, "Baphs Bisc" here).

| UUID | Props | Role |
|---|---|---|
| `4fafc201-…` | service | Biscuit control (same as Crumb) |
| `beb5483e-…-26a8` | write, write-no-rsp | CMD |
| `beb5483e-…-26a9` | notify | RSP/DATA stream |
| `beb5483e-…-26aa` | read | status JSON (above) |
| `beb5483e-…-26ab` | read, write, notify | unknown |
| `beb5483e-…-26ac` | read | not touched (needs pairing on the Crumb) |
| `fb1e4001-…` (`…4002` write, `…4003` read/notify) | | probably BLE OTA, as on the Crumb |
| `fb1e6001-…` (`…6002` read, `…6004` write, `…6003` write/notify) | | new on the Pro, purpose unknown |
| `0000180a` Device Info | read | Model "Biscuit Pro", FW "v1.6.32", Mfr "Biscuit Shop", serial empty |

No pairing was needed for any of the above.

Session captured (`CMD:wardriveall:`, 20 s): 1583 lines = 416 `DATA:AP` + 1159 `DATA:BT`,
covering 75 unique APs and 56 unique BLE devices. Differences from the Crumb:

- Reply is `RSP:wardrive:OK`, not `RSP:wardriveall:OK`, and no `STATUS:2:` line follows.
  Don't wait for an exact echo of the command name.
- No de-duplication and a much higher rate: about 80 lines/s, with one BLE device reported
  166 times in 20 s (the Crumb sent 77 lines in the same time). Sigil must dedup and rate-limit.
- `TIME:REQUEST:` is sent repeatedly (6 times in ~25 s, starting before the scan). The board
  is asking the client for the time. The reply format is unknown and Sigil does not answer it.
- Auth values seen: `[OPEN] [WPA2_PSK] [WPA_WPA2_PSK] [WPA2_WPA3_PSK] [WPA2_ENTERPRISE]`.
  Channels seen: 1, 6, 11, 44, 157.
- `DATA:AP` / `DATA:BT` field layout is identical to the Crumb. All 1575 data lines parsed
  with the same parser, none rejected.
- `CMD:stopscan:` → `RSP:stopscan:OK`; status returned to 1.

### Open questions

- [ ] Why USB does not enumerate; how the Pro is flashed (BLE OTA only?)
- [ ] The `TIME:REQUEST:` reply format (probably needed for the board's own SD logs)
- [ ] What the `fb1e6001` service is
- [ ] No backup exists for this board: do not attempt any write to it

## Biscuit Ultra (stock Biscuit firmware v1.6.32)

Surveyed 2026-11-14 over USB (A-to-C cable into the laptop's USB-A port) and by BLE advertisement.
This is the working reference for the two-chip Biscuit design that the Pro could not give us.

### USB

Enumerates within a second of plugging in, no buttons needed, as an on-board hub with two
different serial devices behind it:

| Hub port | Device | VID:PID | Port | Chip |
|---|---|---|---|---|
| (top) | "USB HUB", high-speed, 4 ports, bcdDevice 17.20 | `1a86:8091` | | WCH hub (same ID as the Pro's) |
| 2 | "USB Serial" CH340, bcdDevice 2.64, no serial string | `1a86:7523` | `ttyUSB0` | ESP32 WROOM (BLE gateway) |
| 4 | Espressif "USB JTAG/serial debug unit", serial `02:00:00:30:E2:60` | `303a:1001` | `ttyACM0` | ESP32-C5 (scanner) |

- The C5 appears about 5 s after the CH340 (it enumerates once its own firmware/ROM is up).
- So on the Ultra only the WROOM is behind a CH340; the C5 uses its native USB. The vendor
  README's "CH340 driver" note covers the WROOM side. Whether the Pro has two CH340s or the
  same CH340 + native-USB split is still unknown (only one CH340 on hub port 2 was ever seen).
- The Ultra's C5 has the same `303a:1001` identity as a Crumb or the Waveshare board; it is
  told apart by sitting behind a `1a86:8091` hub next to a CH340.

### Chips

| | WROOM | C5 |
|---|---|---|
| Chip | ESP32-D0WD rev v1.1, 40 MHz crystal | ESP32-C5HR8 rev v1.0, 48 MHz crystal, 8 MB embedded PSRAM |
| MAC | `02:00:00:40:f1:d0` | `02:00:00:30:e2:60` |
| Flash | 8 MB (mfr `a1`, device `4017`), 3.3 V | 8 MB (mfr `20`, device `4017`) |
| Security | (ROM has no security-info command) | Secure Boot off, Flash Encryption off, key blocks empty |

Download mode is automatic on both chips. esptool's default reset got the WROOM into the
bootloader through the CH340's DTR/RTS lines and the C5 through USB-JTAG, with no BOOT/RESET
presses, unlike what the vendor README says for the Pro/Ultra. Opening either port also resets
its chip, even with DTR/RTS held low in pyserial.

### Flash layout (identical on both chips)

| Name | Type | Offset | Size |
|---|---|---|---|
| nvs | data/nvs | `0x009000` | 20 K |
| otadata | data/ota | `0x00e000` | 8 K |
| app0 | app/ota_0 | `0x010000` | 4032 K |
| app1 | app/ota_1 | `0x400000` | 4032 K |

Bootloader at `0x1000` (WROOM) and `0x2000` (C5). No SPIFFS/FAT and no core-dump partition
(both chips log "No core dump partition found" at boot). Both OTA slots hold an image on both
chips. Builds are Arduino (`arduino-lib-builder`): WROOM on ESP-IDF v4.4.5 (core built
2023-06-12), C5 on ESP-IDF v5.5.1-710 (core built 2025-11-12).

### Serial consoles (115200)

- WROOM: "BISCUIT V1 - WROOM BLE Gateway", v1.6.32. Has an external SPI flash for storage
  ("[Storage] External storage ready"), talks to the C5 over a UART bridge with a heartbeat,
  runs NimBLE-Arduino 2.5.0 (bond capacity 15, 1 bond stored, MTU 517), exposes the Biscuit
  service with 5 characteristics plus "OTA and HID Automation" services, and has its own
  Wi-Fi scan ("[WROOM WiFiScan]"). Device serial `BSK-9EX8RXNT`.
- It boots in `mode=node`: "starting NodeRole, BLE will tear down on Manager pair" and
  "[NodeRole] DUAL_MODE — broadcasting MSG_CORE_REQUEST". So this Ultra is configured as a
  node looking for a Core/Manager, the role the AWOK's orange-port firmware also plays.
- C5: "Board: Biscuit Ultra, LED: NeoPixel, SD_CS: 0, OTA: Biscuit_Ultra", v1.6.32,
  8 MB PSRAM. "Failed to mount SD Card ... PCAPs will not be saved" (no card fitted, or a
  card fault: not checked). Ends at "Ready for commands from WROOM".

### BLE (advertisement only, not connected)

`02:00:00:40:F1:D2` (public; WROOM base MAC + 2), name "Biscuit Ultra", service UUID
`4fafc201-1fb5-459e-8fcc-c5c9c331914b`, manufacturer data `0xffff: 42 53 02`. That fills in
the model byte: 01 = Pro, 02 = Ultra, 03 = Crumb.

### After the user's update to beta v1.6.101 (re-surveyed 2026-11-14, 08:57)

The user updated the Ultra (not over this PC). Both chips were dumped again and compared.

- Both chips now run v1.6.101, and each chip's `app1` slot is byte-identical to the
  vendor's Ultra beta app image (rest of the slot blank). The update was a normal OTA:
  only `app1` and `otadata` changed (seq 7,6 → 7,8, so boot moved from `app0` to `app1`).
  `app0` still holds v1.6.32 as the fallback; before the update `app1` held v1.6.25.
  Bootloader, partition table and NVS were not rewritten (one NVS page changed on the WROOM).
- The Ultra has its own firmware channel: `https://firmware.biscuitshop.us/Biscuit_Ultra/{Prod,Beta}/manifest.json`
  (the C5 banner says "OTA: Biscuit_Ultra"). `Biscuit_V1` is the Pro's. Same file names and
  versions, different binaries: the Pro's v1.6.101 images do not match what is on the
  Ultra. Prod is v1.6.2, Beta is v1.6.101 (2026-11-11, "Some Biscuits were crashing on BLE
  disconnect"). A flasher must pick the channel by board model, not just chip type.
- New in v1.6.101: a USB serial console on the WROOM (`ttyUSB0`, 115200). After boot it
  prints "Console ready - type 'help'", and `help` replies:
  ```
  wardriveall        Wi-Fi + Bluetooth wardrive (DATA:AP / DATA:BT lines, no GPS)
  stop               stop the running scan
  debug on|off       show or hide debug logs from both chips
  <command> [args]   any app command, e.g. 'scanap'
  memdump            heap report
  ```
  So a Biscuit Ultra (and presumably a Pro on the same version) can now be driven over a
  wired serial port with the same `DATA:AP` / `DATA:BT` lines as BLE: no pairing, no BLE
  throughput limit.
- `wardriveall` over serial, tested 2026-11-14 (four runs, `stop` after each):
  - Replies are the same as over BLE on the Pro: `RSP:wardrive:OK`, then `DATA:AP:` /
    `DATA:BT:` lines, and `stop` → `RSP:stopscan:OK`. Field layout is identical
    (`DATA:AP:<ssid>,<bssid>,<ch>,<rssi>,[<auth>]`, `DATA:BT:<name>,<mac>,<rssi>,BLE`); every
    data line parsed cleanly, none rejected.
  - Best run (both chips freshly reset, 30 s): 938 lines = 115 AP + 823 BT, 35 unique APs on
    channels 1, 6, 11, 44, 157 (dual-band, so the C5 is feeding it) and 26 unique BLE
    devices, at about 80 lines/s with no de-duplication. Same behaviour as the Pro over BLE.
  - Output is not reliable while the board is in node mode. In that run no data arrived
    for the first ~15 s; it started around when the log said "[NodeRole] manager lost", and
    the log then showed "[NodeRole] paired with manager ... releasing BLE for the rest of
    this boot". Two other runs (35 s and 45 s) returned `RSP:wardrive:OK` and zero data
    lines, and the first run returned only 25 lines (4 APs, all on channel 1, 15 BLE devices).
    Confirmed by switching the user's Pro off (the Pro is this Ultra's manager): two
    further runs then streamed from the first second and held a steady ~70-78 lines/s for the
    whole scan (30 s: 2174 lines, 84 unique APs, 35 BLE devices; 45 s: 3373 lines, 93 unique
    APs, 37 BLE devices; channels 1, 6, 11, 44, 157 plus a few strays). So a node that is
    paired to its manager does not feed the serial console; the mechanism (records sent to
    the manager over ESP-NOW) is inferred, not observed. Sigil should warn the user when a
    Biscuit answers `RSP:wardrive:OK` but sends no data, and suggest switching the manager off
    or taking the board out of node mode.
  - Core mode works with the Pro on (09:5x). The user switched the Ultra from node to core
    and reported the Pro switched back on. The boot log no longer has the `mode=node` /
    `[NodeRole]` lines (it goes straight from "[WROOM WiFiScan] Ready" to "Setup complete"),
    and a 30 s run streamed from the first second: 1921 lines, 42 unique APs, 37 BLE devices,
    ~64 lines/s, channels 1, 11, 44, 157. The Pro's state could not be checked from the PC:
    it has not been visible in a BLE scan since its update (the Ultra still advertises).
  - No de-duplication at all: one BLE device was reported 545 times in 45 s.
  - `debug on` adds bracketed log lines to the same stream (`[BLE] inbound CMD:...`,
    `[NodeRole] ...`), so a client must ignore anything not starting `DATA:`/`RSP:`/`STATUS:`.
- Other new strings (WROOM): `CMD:debug:on/off`, `CMD:memdump`, `DATA:NODEINFO:`, `OTA:DIAG:`,
  `# console dropped %lu lines`, `[MEM] ...` heap reporting, `[WARDRIVE] C5 rebooted mid-drive;
  restart pending`, BT-wardrive scan auto-restart, ESP-NOW "deferred: no heap" paths.
  C5: `[SOFTAP]` failure diagnostics and Wi-Fi STA timing; the `flocklure` strings are gone.
  C5 app build date moved from Nov 3 2026 to Nov 11 2026.
- Still reports "Failed to mount SD Card" on the C5.
- The console received a few garbage bytes right after boot and answered "ERROR:unknown"
  twice. Source not identified (ModemManager and brltty are not running on this PC; it may
  be line noise on the WROOM's RX at reset). A serial client should expect and ignore this,
  and send a newline to get a clean prompt before its first command.

Post-update dumps: `firmware/backups/biscuit-ultra-02000040f1d0-wroom-v1.6.101.bin`
(sha256 `bfc4a3bf…0e947`) and `biscuit-ultra-02000030e260-c5-v1.6.101.bin` (sha256 `0821a311…92a0a`).
Vendor images: `firmware/vendor/biscuit-ultra-beta/` (Ultra) and
`firmware/vendor/biscuit-v1-beta-v1.6.101/` (Pro), both git-ignored; app images verified
against the manifests' sha256.

### What this means for Sigil

- The flasher can do an Ultra hands-free: find a `1a86:8091` hub, take the `1a86:7523` child
  as the WROOM and the `303a:1001` child as the C5, confirm each with esptool's chip type.
- Use 460800 baud on the CH340 side: a full read at 921600 failed with "Serial data stream
  stopped"; 460800 read all 8 MB cleanly in 199 s. The C5 over native USB took 40 s.

### Open questions

- [ ] Live GATT (the 5 characteristics, OTA and HID services) and whether node mode changes it
- [ ] Is an SD card fitted? (C5 reports mount failure)
- [ ] What the external SPI flash on the WROOM holds

Backups (full 8 MB each):
- `firmware/backups/biscuit-ultra-02000040f1d0-wroom.bin`,
  sha256 `dc956a87f9f2c2f11ac07128ba266513d8dc85b9f45c9dad3726911097e3ad6a`.
  Restore: `esptool --port /dev/ttyUSB0 --baud 460800 write-flash 0 <file>`.
- `firmware/backups/biscuit-ultra-02000030e260-c5.bin`,
  sha256 `4e015c17af36fdaaa94ca78218b923cf5347d2d0fe56789d5f4a47f6bf866cf1`.
  Restore: `esptool --port /dev/ttyACM0 write-flash 0 <file>`.

## Biscuit Shop vendor documentation (GitHub `codehedge`, looked up 2026-11-13)

Hedge's account has no schematics for the Biscuits, but two repos document how they are flashed.

### `codehedge/biscuit_flasher`: Pro, Ultra and Crumb

Python scripts `biscuit_pro_flash.py`, `biscuit_ultra_flash.py`, `biscuit_crumb_flash.py`.

- Pro / Ultra have two chips and USB-serial bridges: "Flashes both the C5 (scanner) and
  WROOM (BLE gateway)". The README requires the CH340 driver (CH340 or CP210x), so a
  working Pro should enumerate as `/dev/ttyUSB*` (CH340 is `1a86:7523`; not seen here yet).
- Download mode is manual on the Pro: "Hold the boot buttons on the PCB while clicking the
  reset buttons. Then release boot. This will place both modules in download mode." There are
  BOOT and RESET buttons per module, on the PCB.
- Crumb: single C5, native USB, no driver (matches the survey).
- Detection: probes every serial port with `esptool --chip auto chip_id`, highest port number
  first, and assigns "ESP32-C5" → C5, "ESP32" → WROOM. No VID/PID or MAC matching.
- Flash: one merged image written at `0x0`, `--flash_mode dio --flash_size detect`,
  460800 baud, `default_reset` / `hard_reset`; C5 at `--flash_freq 80m`, WROOM at `40m`.
  Optional full `erase_flash` first.
- Firmware source: `https://firmware.biscuitshop.us/Biscuit_V1/Prod/manifest.json` (Pro) and
  `…/Biscuit_Crumb/Prod/manifest.json` (Crumb). The manifest gives, per chip, `filename`,
  `mergedFilename`, `version`, `size`, `sha256`, `updated`.
- The Pro manifest currently lists v1.6.2 for both chips, while this Pro reports
  v1.6.32 over BLE. Not explained (a newer OTA channel, or a version string quirk).

### `codehedge/diy_node_web_flasher`: DIY Biscuit and Biscuit Node (flasher.biscuitshop.us)

A WebSerial flasher. Its `resources/BISCUIT/CURRENT/manifest.json` lists these ESP32-C5 targets,
each as three files at offsets 0x2000 (bootloader), 0x8000 (partitions), 0x10000 (app):

| Target | Version |
|---|---|
| Biscuit DIY C5 Dev, XIAO, T-Dongle, Waveshare | 1.4.16 |
| AWOK Dual C5 Touch, AWOK Dual C5 Mini | 1.4.16 |
| Biscuit Node | 1.2.6 |

- The DIY images expose the same Biscuit BLE service (`4fafc201-…`) as the real Biscuits.
- The Biscuit Node image is what is on the AWOK's orange port. It contains the exact
  strings found there ("ESP32-C5 Scanning Satellite", "[MAIN] Searching for Core..."). So that
  chip is a Biscuit satellite, and its "Core" is a Biscuit Pro/Ultra (the Pro manifest notes
  mention "Node communication improvements"), not the Marauder chip beside it.
- There is a ready-made Biscuit DIY build for a Waveshare C5 board and for the AWOK Dual C5.

### What this means for Sigil

- Flashing a Biscuit Pro needs the user to press BOOT + RESET; "plug in and it flashes" will
  not work for that board without a prompt.
- Merged-image-at-0x0 plus a manifest with sha256 is a good model for Sigil's own firmware releases.
- The stock Pro image can be re-downloaded from the manifest, which partly makes up for having
  no flash backup, but the board's settings would not be restored.

## LilyGo T-Dongle (ESP32-C5), surveyed 2026-11-15

A USB-A-stick form-factor board the user is adding. Surveyed read-only over native USB
(`303a:1001` USB-Serial-JTAG); no writes.

Flash backup (2026-11-15): `firmware/backups/lilygo-t-dongle-c5-02000010a1b0-wardriveesp.bin`
(full 16 MB, sha256 `21c61ed2f0c01405f41e45c5bdf833a564968df6682467f929deac7631367d6b`).
Checked against a second full read: identical except the one 4 KB sector at `0xa000`, inside
the NVS partition (`0x9000`, 20K), which the stock firmware rewrites when it boots. Restore with
`esptool.py --chip esp32c5 -p /dev/ttyACM0 --before usb_reset write_flash 0 <file>`.

### USB / chip

| | |
|---|---|
| USB | `303a:1001` Espressif USB-Serial-JTAG (the C5's built-in native USB), `/dev/ttyACM*`. Resetting it re-enumerates the port (device number bumps), as with other native-USB C5 boards |
| Chip | ESP32-C5HR8 rev v1.2 (same silicon rev as the AWOK unit 2 and its orange chip), 8 MB embedded PSRAM, 48 MHz crystal |
| MAC | base `02:00:00:10:A1:B0` (esptool's BASE MAC; MAC_EXT ff:fe) |
| Flash | 16 MB external (JEDEC mfr 0xEF Winbond, device 0x4018), double the AWOK/Mini's 8 MB (mfr 0x20) |
| Radios | Wi-Fi 6 dual-band (2.4 + 5 GHz), BT 5 LE, IEEE 802.15.4: the same radios as the AWOK/Mini C5 boards |
| Download mode | esptool connects via `--before usb_reset` (the native USB-JTAG); `--chip esp32c5` required (it reports "This chip is ESP32-C5, not ESP32-S3" if told S3) |

### Stock firmware

WardriveESP 1.7.7 (RocketGod, project `wardrive_bridge`, git `484866e`) in the active slot
`ota_1`; the inactive `ota_0` holds 1.7.6. Same family as the AWOK. Partition table is
the WardriveESP layout: `nvs 20K / otadata 8K / phy_init 4K / ota_0 1920K @0x20000 /
ota_1 1920K @0x200000` (4 MB used of the 16 MB chip; no spiffs/fatfs/coredump partition).
Image strings confirm: `esp_vfs_fat_sdspi_mount` (SD over SPI), display drivers ST7735 /
ILI9341 / SSD1306, GPS NMEA over UART, co-processor on UART0, CSI "multi-board radar",
GhostESP-style BLE/USB bridge. The boot banner goes to UART0 (co-processor), not the USB-JTAG
console, so the live peripheral-probe results were not captured over USB.

### Physical peripherals (reported by the user, 2026-11-15)

- A small screen (LilyGo T-Dongles usually have a 0.96" ST7735 80x160; to be confirmed).
- A microSD slot (matches the firmware's SD-over-SPI support).
- A JST connector on the side with RX / TX / GND / 3V3: an external UART header. A GPS module
  would attach there (NMEA over UART), the way the Mini and AWOK wire their GPS.
- No separate button reported (BOOT/RESET only); no onboard GPS.

### What this means for Sigil

- It has the same C5 radios as the AWOK and Mini, so sigil-sense's dual-band Wi-Fi + BLE
  scanning runs on it unchanged; it only needs a `boards.conf` profile.
- With a GPS wired to the JST UART, it is a full standalone wardriver (screen + SD + position),
  like the Mini. Without GPS it makes a strong cluster node (position from a core). Its USB-stick
  shape, 16 MB flash and 802.15.4 also make it a good candidate for a manager-radio dongle
  (a USB bridge into the ESP-NOW cluster).
- Backed up (see above). The pin map below is recovered, so nothing blocks a port.

### WardriveESP does not support this board (boot log, 2026-11-15)

Captured over the USB-JTAG console: WardriveESP probes only the Mini/AWOK panels ("mini lcd" and
"koko lcd", both with TFT CS 23 / touch CS 9 / SD CS 10), finds neither, and falls back to
`board: generic`. On stock firmware the dongle's screen and SD card are not driven
(`WD:SD mounted=0`), and GPS listens on generic GPIO 4, which on this board is the RGB LED's clock line.
No board is stored in NVS. So the pins could not be recovered from the stock image. They come from
LilyGo instead.

### Pin map (source: LilyGo, github.com/Xinyuan-LilyGO/T-Dongle-C5 `include/pin_config.h`, `examples/Factory`, schematic `hardware/T-Dongle-C5 V1.1.pdf`)

| Function | GPIO | Notes |
|---|---|---|
| SPI SCLK / MOSI / MISO | 6 / 2 / 7 | one bus shared by the screen and the SD card |
| LCD CS / DC / RST / BL | 10 / 3 / 1 / 0 | ST7735 80x160 0.96" (GREENTAB160x80): BGR, inverted (INVON), offset col 26 / row 1; LilyGo uses rotation 3 (landscape 160x80). Backlight active-low (0 = on), like the Mini |
| SD CS | 23 | microSD over SPI on the shared bus (note: on the Mini/AWOK, 23 is the *TFT* CS) |
| JST connector P3 | RX 12 (U0RXD) / TX 11 (U0TXD), 3.3V, GND | the schematic labels P3 as U0RXD/U0TXD/3.3V/GND. Wire the GPS module's TX to GPIO 12. The ROM prints boot messages on UART0 (it reports "GPIO 12 and 11 are used as console UART"), so the sigil-sense console must be `usbjtag` so UART0 is free for NMEA; expect some ROM noise on the GPS line at reset |
| APA102 RGB LED | DI 5 / CI 4 | one LED |
| Button | 28 (BOOT) | the only user button; no five-way switch, no touch |

sigil-sense port (2026-11-15, built, not yet flashed): profile `lilygo-t-dongle-c5` in
`boards.conf`: native USB console, GPS on the JST (RX 12 / TX 11, 9600 default), new display
driver `st7735-80x160` (landscape 160x80, MADCTL 0xA8, offset 1/26, INVON), SD CS 23, and a
single button on GPIO 28: tap = next row on list screens (Menu, Upload, Logs), and after the
last row the next screen (elsewhere a tap is the next screen); arriving on a list starts at its
first row. Double tap (within 0.3 s) = previous screen; a single tap therefore registers
after 0.3 s. Hold 0.6 s = select (pause, toggle, send, open, change role); hold 1.5 s =
next screen from anywhere. (Changed 2026-11-15 at the user's request: taps used to wrap
round the menu, which trapped them there.) Compact 160x80 layouts preview in
`firmware/sigil-sense/tools/ui_preview_160x80.png`. Untested on hardware: panel orientation and
colours, the button timings, SD on the shared bus, and GPS on UART0.

## JCMK Marauder v8 (stock: WDGoWars "Locos" firmware v5.21.2)

Surveyed 2026-11-16, read-only.

| | |
|---|---|
| USB | `10c4:ea60` CP2102N, unique serial `cce747ee1035f11183d5d44dbe0872e1` → `/dev/ttyUSB*`, auto-reset works |
| Chip | ESP32-C5HR8 rev v1.0, 8 MB embedded PSRAM, 48 MHz crystal |
| Flash | 8 MB (external) |
| Base MAC | `02:00:00:30:e1:18` |
| Backup | `firmware/backups/marauder-v8-02000030e118-locos-v5.21.2.bin` (full 8 MB, verify_flash OK), sha256 `9dc0846b…937322` |

Boot log (115200 on UART0): `WDGoWars Marauder v8 C5 — cyberpunk firmware`, `WDGWCOREFW:0005 | firmware v5.21.2`.
- Display ILI9341 ("Panel OK"); touch XPT2046, CS 9.
- I2C SDA 5 / SCL 4: one device, 0x36 MAX17048 battery gauge.
- SD over SDSPI at `/sdcard`, logs to `/sdcard/wdgw/wd_<date>-<time>.log` (WiGLE CSV, `brand=WDGoWars`).
- GPS UART1 RX 14 / TX 13 at 115200 (it probes for the baud).
- It starts scanning by itself as soon as GPS has a fix (`AUTO-START`), so just powering it on writes a new log to the card.
- Upload config: `https://wdgwars.pl/api/upload-csv` (Wi-Fi SSID and key empty on this unit). Regulatory domain is set to PL.
- Locos itself has a bug: with Wi-Fi and BLE both running, internal RAM drops to ~16 KB and SD writes fail with `ESP_ERR_NO_MEM`. It recovers by remounting the card.

TFT pins don't show up in the Locos log or as strings in its image. I recovered them by disassembling Koko's official
v8 image (`ESP32Marauder/C5_Py_Flasher_for_v8/bins/esp32_marauder_v1_12_0_v8.bin`; the v8 build's TFT_eSPI setup is
private and not in the public repo, and the wiki page `Marauder-v8.md` lists no pins):

| Function | Pin(s) | Evidence in the v8 image |
|---|---|---|
| SPI SCLK / MISO / MOSI | 6 / 2 / 7 | `SPI.begin(6, 2, 7, -1)` (called three times) |
| TFT CS / DC | 23 / 24 | `pinMode(23)`, `pinMode(24)` in TFT init, followed by the ILI9341 init sequence (0xEF, 0xCF, 0xED…) |
| TFT reset | none | no third pin set up |
| Backlight | 8, active-high | `pinMode(8)`; Marauder's backlight-on writes HIGH to 8 |
| Touch CS | 9 | `pinMode(9)`, toggled around touch reads |
| SD CS | 10 | `pinMode(10)` |
| Activity LED / NeoPixel | 28 / 27 | from `configs.h`; sigil-sense doesn't use them |

These are the same pins the AWOK white chip uses (it runs the same `_v8.bin`). Flash layout per the wiki: `default_8MB`, app at `0x10000`.

sigil-sense flashed to this v8 on 2026-11-16 at the user's request (profile `marauder-v8`; NVS erased first; Locos is gone, restore with
`esptool --port /dev/ttyUSB0 write-flash 0 firmware/backups/marauder-v8-02000030e118-locos-v5.21.2.bin`).
Verified: clean boot, 8 MB PSRAM, dual-band Wi-Fi + BLE scanning, GPS on RX 14 at 115200 (3D fix, 14 sats), SD logging to `/sigil/`,
MAX17048 battery (69 %, 3.95 V, reported after the 60 s steady check), anti-spy detection. The screen and touch work: the user
used the menus to set band `dual` and role `node` (saved in NVS). Opening the serial port resets the board, and every reset starts a new SD file.

## JCMK C5 Wardriver (ESP32-C5-DevKitC-1 on Koko's host board), surveyed 2026-11-16

Read-only survey. Koko's documented pins are in `boards.conf` (`jcmk-c5-wardriver`), taken from
github.com/justcallmekoko/ESP32DualBandWardriver `src/configs.h`.

| | |
|---|---|
| USB | `10c4:ea60` CP2102, serial `0001`: the same USB identity as the AWOK, so `/dev/serial/by-id` can't tell them apart; confirm the MAC |
| Chip | ESP32-C5HR8 rev v1.0, 8 MB PSRAM, 8 MB flash (image header says 4 MB) |
| Base MAC | `02:00:00:40:f2:04` |
| Firmware found | WardriveESP 1.7.7 (`wardrive_bridge`, booting from ota_1), not Koko's firmware; it was linked to a phone (GATT notify stream) |
| Backup | `firmware/backups/jcmk-c5-wardriver-02000040f204-wardriveesp-1.7.7.bin` (8 MB, verify_flash OK), sha256 `5221d5b5…c52aa6` |

WardriveESP boot findings: I2C SDA 5 / SCL 4 has a MAX17048 (it read 6 %, 3977 mV). Its "koko lcd" probe
(an ILI9341 ID read on CS 23) finds nothing, because this board's screen is an ST7735. It reads SD CS 10 as pulled up,
then falls back to `board: Biscuit Crumb`, so on WardriveESP the screen and SD card are not driven. These findings match Koko's pin map.

sigil-sense flashed to this board on 2026-11-16 at the user's request (profile `jcmk-c5-wardriver`, MAC checked first; NVS and
the old otadata at 0x9000-0xFFFF erased; restore WardriveESP with
`esptool --port /dev/ttyUSB0 write-flash 0 firmware/backups/jcmk-c5-wardriver-02000040f204-wardriveesp-1.7.7.bin`).
Verified over serial: clean boot, 8 MB PSRAM, Wi-Fi on both bands (2.4 GHz plus 5 GHz channels 44 and 157 seen) and BLE, GPS RX 14 at
9600 (3D fix), MAX17048 battery (18 %, charging), SD logging to `/sigil/`.
SD fix found on this board: at first, SD writes failed with `allocate_dma_buf: not enough mem`. The unscaled 160x80 framebuffer
(25.6 KB) sat in internal DMA RAM and left about 24 KB free. On PSRAM boards it now lives in PSRAM and is sent through a 2.5 KB DMA band
buffer (`USE_BAND_BUF` in main/display.c). That leaves about 35 KB free, and the SD card logs without errors. This also changes the
Mini v3 and T-Dongle (if their chips have PSRAM); they have not been re-tested on hardware.
Still to check by eye: the screen picture (orientation, colours, offset 0/24) and the three buttons.

### LilyGo T-Deck Plus battery (measured 2026-11-16)

There is no gauge chip. The battery is read on GPIO 4 (ADC1) through a 1:2 divider (profile periph `battadc=4:2`). With the power
switch on and USB unplugged it read 3.55 V (a real cell, about 9 %). With USB in, it reads about 4.6 V, which is the charger's
supply rather than the cell, so the cell's charge can't be measured while plugged in. The firmware treats more than 4.35 V as "on USB,
charging" and shows the last charge it measured on battery (or the icon alone, with no number, until it has run on battery once).
The side switch is the main power switch: turning it off with USB in still powers the board down.

AWOK unit 2 white, 2026-11-16: no MAX17048 answers on I2C SDA 5 / SCL 4 (probed for 70 s with sigil-sense), so it has no fuel gauge there and no battery icon. Its profile has no gauge.

Waveshare ESP32-C5-Touch-LCD-3.5: sigil-sense first flashed 2026-11-16 at the user's request (profile `waveshare-c5-touch-35`, MAC
02:00:00:10:b2:2c checked; NVS + otadata 0x9000-0xFFFF erased; the stock Umbravox firmware is gone, restore it with
`esptool --port /dev/ttyACM0 write-flash 0 firmware/backups/waveshare-c5-02000010b22c-umbravox.bin`, the full 32 MB image).
Over serial: clean boot, dual band, role off, boots stopped, SD ready, about 45 KB internal RAM free. It has no GPS: its LC76G is on I2C, which sigil-sense
doesn't support yet, so it needs a phone fix or a core. Screen and touch not yet confirmed by the user.
