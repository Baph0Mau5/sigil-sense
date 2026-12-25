# sigil-sense: companion firmware

Passive RF sensor firmware for ESP32, ESP32-S3 and ESP32-C5 boards (JustCallMeKoko
Marauders, AWOK Dual C5 Touch and Mini, Biscuit Crumb, LilyGo T-Deck Plus and T-Dongle,
generic devkits). It sniffs Wi-Fi beacons, probe responses and BLE advertisements, reads an
onboard GPS, and streams detections over USB serial and Bluetooth as one line per record.

The radio runs in promiscuous/observer mode and never transmits a frame: no deauth, beacon
spam, probes or evil portal. The stock Marauder and Biscuit attack features aren't built in.

## Why custom firmware

Stock Marauder, Biscuit and similar firmware each print a different format, and some of
them are undocumented. With `sigil-sense` every board speaks the same protocol, shares its
GPS, and scans 5 GHz on the ESP32-C5.

## Protocol (115200 baud, 8N1)

Each line out is `@SIGIL <json>`:

```
@SIGIL {"t":"hello","fw":"sigil-sense/1.0","chip":"esp32c5","band":"dual","gps":true}
@SIGIL {"t":"wifi","mac":"AA:BB:CC:DD:EE:FF","ssid":"Net","ch":6,"rssi":-57,"enc":"WPA2","lat":37.1,"lon":-122.2,"alt":9.0,"gps":3}
@SIGIL {"t":"ble","mac":"11:22:33:44:55:66","name":"Tag","rssi":-80,"atype":"random"}
@SIGIL {"t":"gps","fix":3,"sats":9,"lat":37.1,"lon":-122.2,"alt":9.0,"spd":1.2}
@SIGIL {"t":"stat","wifi":1234,"ble":56,"up":300,"ch":0,"run":true}
@SIGIL {"t":"drive","run":false}
```

Commands in (one JSON object or bare word per line):
`{"cmd":"scan","wifi":true,"ble":false}` (start the wardrive), `stop` (stop it),
`{"cmd":"band","v":"2g4|5g|dual"}`, `{"cmd":"hop","ms":250}`, `{"cmd":"gpsbaud","v":9600}`,
`{"cmd":"nmea","on":true}`, `id`.

### Start and stop

Boards with a screen power on stopped. Nothing is scanned or logged until you start the
wardrive from Menu > WARDRIVE, the Live screen's centre button, or `scan`. Screenless boards
(nodes) start by themselves. Each start opens a new log file. The `run` field in the `stat`
line, and a `drive` line on every change, tell the host whether the board is running.

## Build & flash

Needs ESP-IDF v5.5 (built and tested with v5.5.6; v6 is untested).

```sh
. ~/esp/esp-idf/export.sh                 # put idf.py on PATH
./build.sh marauder-mini-v3               # see boards.conf for board names
./flash.sh marauder-mini-v3 /dev/ttyUSB0
```

`boards.conf` maps each board to its IDF target, its console (`uart` for boards with a
CP2102/CH340 bridge, `usbjtag` for the chip's native USB) and its GPS pins. Each board
builds into its own `build/<board>/` with its own sdkconfig. The band (`2g4`, `5g`, `dual`)
is not a build option: set it per chip at runtime and it is saved on the board.

### Dual-chip boards (AWOK Dual C5 Touch/Mini, dual Marauders)

These boards have two ESP32-C5s, each on its own USB port. Flash both and set one to 2.4 GHz
and the other to 5 GHz, so the pair covers both bands:

```sh
./flash.sh awok-dual-c5-touch /dev/ttyACM0   # chip A
./flash.sh awok-dual-c5-touch /dev/ttyACM1   # chip B
# then, once:  echo '{"cmd":"band","v":"2g4"}' > /dev/ttyACM0
#              echo '{"cmd":"band","v":"5g"}'  > /dev/ttyACM1   (saved to NVS)
```

## Tests

The parsing, protocol, NMEA, repeat-filter and upload-receipt logic is unit-tested on the
host, with no board needed:

```sh
M=$IDF_PATH/components/mbedtls/mbedtls; J=$IDF_PATH/components/json/cJSON   # ESP-IDF's mbedtls and cJSON sources
cd test && cc -I../main -I$M/include -I$J test_firmware.c ../main/sigil_proto.c ../main/nmea.c ../main/secparse.c \
  ../main/wigle.c ../main/upload_fmt.c ../main/cluster_proto.c ../main/led_pattern.c ../main/lora_proto.c \
  ../main/lora_crypto.c ../main/detect_sig.c ../main/logdedup.c ../main/upload_db.c ../main/hop_plan.c ../main/lc76g.c $J/cJSON.c \
  $M/library/aes.c $M/library/aesni.c $M/library/aesce.c $M/library/sha256.c $M/library/platform_util.c -lm -o t && ./t
```

## Standalone operation (boards with a screen)

A board with a display, SD card and buttons in `boards.conf` works with no host attached,
for example the Marauder Mini v3 (ST7735 128x128, five-way switch).

Left and right on the switch change screens:

| Screen | Shows | Switch |
|---|---|---|
| Live | Wi-Fi APs and BLE devices seen, frame counts, per-second activity, channel, band, uptime | centre = pause / resume |
| Status | GPS fix, satellites, position, UTC; SD card state, file number, rows written | |
| Menu | Wi-Fi on/off, BLE on/off, band, SD log on/off, new file | up/down = move, centre = change |
| Upload | Network, files waiting, a list (WiGLE, WDGWars, Wardrift, All, Retry) with each service's state, progress. Retry shows how many (NONE, or 2 FAILED) files have a failed upload and resends only those, each only to the service that failed it | up/down = choose where to send, centre = send |
| Logs | Every log file on the card, newest first: number (with a small pink `*` if it was written while the board was a cluster node, see below), size (REC = being written), one mark per service (W, D, R): solid = sent, pink ! = upload failed, hollow = waiting, dash = nothing to send. The bottom bar counts files and errors | up/down = move, centre = open |
| Log (opened) | Time of the first row, size, row count, then each service: sent (with when) or the error (HTTP status, bad key, too big, no connection). The header reads `LOG 0021*` for a node log. Bottom bar: BACK / DELETE, then NO / YES to confirm | left/right = choose, centre = do it |

### SD card log

Detections go to `/sigil/sigil_<nnnn>.csv` in WiGLE CSV 1.6 format. Each start opens a new
file, created when its first row is written. Nothing is written until the GPS has a real lock:
a position with a known accuracy (the module's GGA sentence has arrived) and a date, held for
5 seconds without a break. That keeps the rough first fixes after a cold start out of the log.
A phone's position, sent with the `fix` command, follows the same rule.

Repeats are filtered per drive. A Wi-Fi network gets at most two rows, the second only when it
is heard 20 m or more from the first; a BLE device gets one row; the board's own addresses and
other Sigil boards are never logged. A drive starts at boot, at every start, and after 30
minutes without a usable sighting.

A file is closed at 9 MiB and the next row starts a new numbered file with its own header.
Wardrift refuses files over 10 MiB, the smallest limit of the three services, so every file
fits every service. File dates on the card come from the GPS clock, in UTC.

### Node logs

A node in a cluster sends its captures to the core, which writes them to its own card. A node
with a card of its own also keeps a copy there, so nothing is lost if the link drops. That copy
duplicates rows already in the core's log, so the Logs screen marks it with an asterisk after
its number (`0021*`), and uploading it as well as the core's log sends the same rows twice.
The CSV itself is unchanged. The mark is an empty file, `sigil_0021.csv.node`, created beside
the log with its first row written as a node and deleted with the log.

The card is never formatted, and other firmware's files are left alone. Logging continues when
a host is connected, and only this board's own captures go to its card. The host can ask for
the state with the bare command `sd`, and a
`{"t":"sd","state":"logging","on":true,"file":17,"rows":127}` record follows each `stat`.

### Uploading to WiGLE, WDGWars and Wardrift

The Upload screen lists the network, the three services and how many log files are waiting.
Up and down pick one service or All, and centre starts the run. Scanning pauses while it runs,
because the one radio has to join a network and Bluetooth is shut down to free memory for the
secure connection. Each file is sent whole to every service that has a key, and files with no
rows are skipped. When a service answers "slow down" (HTTP 429, which WDGWars does after about
ten files), the board waits as long as it was told and sends the same file again, up to four
times. Servers are verified against the CA bundle.

Every result goes into one file, `sigil/uploads.json`, one log per line:
`"sigil_0017.csv":{"wigle":{"uploaded":"2026-11-23 05:03:50"},"wdg":{"failed":"too_big","http":413,"msg":"...","when":"..."}}`.
A file is never sent again to a service that accepted it. To resend, delete that service's
entry, or the log's whole line. A failure records the result, HTTP status, the service's
message and the time; the file is tried again on every run until it gets through, and the
success replaces the failure. Older firmware left marker files beside each log
(`sigil_0017.csv.wigle`, `.wdg`, `.wardrift`, `.err`); they are moved into `uploads.json` at
boot.

Settings live in one plain-text file on the card, `/sigil/upload.txt`, not in the firmware or
the board's flash. They travel with the card, so keep the card private.

```
wifi_ssid=Home Network          # tried first
wifi_pass=...
wifi_ssid2=Phone Hotspot        # then wifi_ssid2..4 / wifi_pass2..4, in order
wifi_pass2=...
wigle_name=...                  # WiGLE "API Name"
wigle_token=...                 # WiGLE "API Token"
wdg_key=...                     # WDGWars API key
wardrift_key=wdk_...            # Wardrift API key
```

Edit it on a PC, or send `set <key> <value>` over serial (the board rewrites the file and
never echoes the value; an empty value clears the setting). Serial commands:

| Command | Does |
|---|---|
| `upload` | send to every service that has a key |
| `upload wigle` / `wdg` / `wardrift` | send to one service |
| `upload retry` / `upload retry wigle` (etc.) | resend only files whose last upload failed, each only to the service that failed it (all services, or the one named) |
| `upload test` | join Wi-Fi and check the WiGLE and WDGWars keys; sends nothing |
| `upload status` | report settings present, files waiting, free memory |
| `logs` | one `{"t":"log","file":17,"bytes":4821,"wigle":"sent","wdg":"error","wardrift":"waiting"}` per file (oldest first; states `sent`, `error`, `waiting`, `nokey`, `empty`), then `{"t":"logs","files":47,"sent":31,"errors":1,"waiting":3}` |
| `log <n>` | one file in detail: rows, whether it ends mid-row (`partial`), first and last row time, and per service the state, and for an error the `http`, `result` and `msg` |

Progress comes back as `{"t":"upload",...}` records: one per network tried
(`"net":2,"joined":true`), one per file (`"svc":"wdg","file":17,"result":"ok","http":202`),
and a summary of the state. Requests: WiGLE `POST api.wigle.net/api/v2/file/upload` (Basic auth,
multipart `file`); WDGWars `POST wdgwars.pl/api/v2/upload-csv` (`X-API-Key`, multipart
`file`); Wardrift `POST wardrift.net/v1/ingest/signals` (`X-API-Key`, raw CSV body, 10 MiB
limit). None of the three services publishes readable API documentation; the requests copy what
other open firmware sends (Marauder, Piglet).

The drawing code (`main/ui_render.c`) has no hardware dependencies, so screens can be
previewed on a PC (`tools/ui_preview.png` shows the live screen):

```sh
cc -Imain tools/ui_preview.c main/ui_render.c -o /tmp/uiprev && /tmp/uiprev /tmp/ui.ppm 1   # 0 live, 1 status, 2 menu, 3 upload, 4 logs, 5 one log
python3 tools/ppm2png.py /tmp/ui.ppm        # writes /tmp/ui.png, enlarged 4x
```

The font (`main/font8x8.h`) is generated by `tools/mkfont.py` from a console font.

## Anti-surveillance detection (all boards)

Every Wi-Fi management frame (beacons, probe requests/responses, deauths) and every BLE
advert is matched against known surveillance gear, trackers and attack tools
(`main/detect_sig.c` holds Sigil's own signature tables; `main/detect.c` the run-time).

- Surveillance: Flock Safety (MAC prefix, SSIDs, battery company ID, GATT UUID, names),
  ALPR (Motorola Solutions), body cams (Axon incl. `BWCDEVICE` / `AB3-` SSIDs, WatchGuard,
  Digital Ally), ShotSpotter/Raven, smart glasses (Meta / Ray-Ban, Luxottica, Snap, Vuzix),
  drones (DJI, Skydio, Parrot prefixes and Remote ID over BLE and Wi-Fi, with serial number
  and position). Cameras and Ring doorbells are logged only.
- Trackers: Apple Find My in *separated from owner* mode (AirPods and near-owner Find My
  are ignored), Tile, Samsung SmartTag, Google Find Hub, Chipolo, DULT trackers. A tracker is
  logged quietly unless it is following you: seen at 3 or more places at least 500 m apart,
  over 10 minutes or more, spanning at least 1 km (needs GPS).
- Attacks: BT serial skimmer modules, Flipper Zero, Hak5 Pineapple, ESP deauthers,
  Pwnagotchi, deauth floods (12 in 3 s from one sender, 6 broadcast, or 24 broadcast from
  anyone) and evil twins (one SSID from two BSSIDs, one open and one encrypted).
- Watch list: up to 12 patterns of your own (`AA:BB:CC` MAC prefix, or a name/SSID prefix
  or glob with `*`/`?`), saved on the board: `watch`, `watch add <pattern>`, `watch del <n>`.
- Alerts: there are no pop-ups. A serious detection (surveillance gear, attack tools, a watch
  hit, a tracker following you) shows a small eye in the header, with a pink iris for high
  confidence. Tap the eye on touch boards, press E on the T-Deck keyboard, or go to the DETECT
  screen; looking at it clears the eye. The list puts the most important first. Open one for
  its details, and press again to HUNT it with a live signal gauge (CLOSER / FURTHER).
- Logging: rows go to `sigil/detect/detect_NNNN.csv` (a new device, its return after 30 min,
  the start of following) and out as `@SIGIL {"t":"detect",...}` lines. `detect` lists them
  all, and `detect clear` empties the list. Other Sigil boards are never flagged.

## LoRa (LilyGo T-Deck Plus)

The T-Deck's SX1262 adds LoRa wardriving and public-channel mesh chat (`main/lora*.c`,
`main/sx1262.c`). The radio is receive-only except when you send a chat message.

- Survey (the default): the radio cycles Meshtastic LongFast / MediumFast / MediumSlow /
  ShortFast / LongMod (each preset's default US slot), MeshCore NARROW (910.525) and SOCAL
  (927.875), LoRaWAN US915 sub-band 2 uplinks (8 channels x SF7-10), and an RSSI sweep of
  902-928 MHz.
- Decoding: Meshtastic packets on the default channels (key `AQ==`): text,
  node info (names, hardware, role), position, battery. Packets on other channels and PKI
  DMs show as ENCRYPTED / PKI DM with the sender ID from the clear header. MeshCore: adverts
  (name, type, position; the signature is not checked), Public channel text, and the
  header of everything else. LoRaWAN: join requests (DevEUI) and uplinks (DevAddr, frame
  counter, port); payloads stay encrypted.
- LoRa screen (the last screen; trackball left/right reaches it): MESHTASTIC and
  MESHCORE open the chats, NODES and PACKETS are browsable lists with a detail view, SPECTRUM
  shows the sweep live, and RADIO cycles SURVEY / each preset held. In a chat the keyboard
  types, Enter (or a trackball click) sends, Backspace on an empty line or trackball left
  goes back. An open chat holds the radio on that network (the held preset if it is on that
  network, otherwise LongFast or NARROW) and the hub shows a pink HELD tag. Leaving the chat
  or the screen resumes the survey.
- Identity: Meshtastic node `!<last 4 MAC bytes>`, long name `Sigil-<ID>`, short name
  `<ID>`, hardware T-Deck; a NodeInfo goes out before the first message and every 30 min while
  a Meshtastic chat is open. MeshCore messages are sent as `Sigil-<ID>: text` on Public (no
  advert yet, since that needs Ed25519 signing).
- SD card: every packet is a row in `sigil/lora/lora_NNNN.csv` (one file per session,
  outside the WiGLE folder so uploads skip it): utc, our position, network, preset,
  frequency, SF, bandwidth, RSSI, SNR, sender, type, summary, node name and position, hops,
  length and the first 64 bytes in hex. Rows are written with or without a GPS fix.
- Serial: `lora` (status, including preamble/header counts), `lora nodes`, `lora spec`
  (sweep levels), `lora lock <PRESET>|survey`, `lora send mt|mc <text>`. Each packet is also
  an `@SIGIL {"t":"lora",...}` line.

## Output rate

Each device is reported when first seen and then at most once every 2 s
(`SIGIL_REPORT_MS`), so the stream fits in 115200 baud even in a busy room. `stat` counts
every frame received, not just the reported ones.

## Status

- Host unit tests pass (protocol, command parsing, NMEA, Wi-Fi security decode, repeat filter,
  upload receipts, LED patterns, LoRa codecs).
- Every board in `boards.conf` builds with ESP-IDF v5.5.6 (CI builds them all).
- Running on the Marauder Mini v3 and v8, the JCMK C5 Wardriver, the AWOK Dual C5 Touch (both
  chips), the LilyGo T-Deck Plus and the Biscuit Crumb. The Mini v3 was first (2026-11-14):
  Wi-Fi on 2.4 and 5 GHz, BLE, GPS (115200 baud, RX 14), all commands, the screen and SD card
  logging are verified there, and its five-way switch and menu were confirmed by hand. See
  `HARDWARE.md`.
- The AWOK Dual C5 Mini profiles are untested on hardware.
- Waveshare C5 Touch 3.5 (2026-12-17): touch, the battery gauge and an LC76G GPS on I2C work
  together while scanning Wi-Fi on both bands and BLE. In a three-minute run, about 6,800 GPS,
  6,100 touch and 190 battery transfers had no failures, and the GPS got a 3D fix. Plugging the
  GPS in or out while running is covered by the host tests only.
- Upload (2026-11-14, Mini v3): falling through from an absent network to the next one,
  the verified HTTPS connection and the WiGLE and WDGWars key checks work (`upload test`).
  WDGWars accepted files from the board (HTTP 202) and its rate limit was seen and handled.
- Memory is tight on the C5: about 50 KB free while scanning. `sdkconfig.defaults` moves
  Wi-Fi/FreeRTOS code out of RAM and Bluetooth is shut down during an upload to make room.
- Real uploads ran during the 2026-11-14 drive: `logs` on the board shows 31 files with rows
  accepted by all three services.
- GPS (2026-11-15): a lost fix, or 5 s without a fresh one, stops logging. Before that change,
  the last good position and time stayed valid, so every row logged after the fix dropped
  carried the same stale place and time.
- Retry (`upload retry`, the Retry row) was checked on the Mini v3 with no failed files: it
  answers NOTHING TO RETRY and sends nothing. A real failed file has not been retried yet.
- The Logs screen data (`logs`, `log <n>`) was checked over serial on the Mini v3; the screen
  itself has only been previewed (`tools/ui_preview.c`, screens 4 and 5).
