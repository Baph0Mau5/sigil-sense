```text
                                                      @_
                                                     _@@
                                                    J@@`@_
                                                   @ @@@@@
                                                _ @@@@@@@@_@
                                                @@ @@@@@@@@@@
                               _@@@@@@@@@@_     @@@@@@ @@@@#     _j@@@@7@@@@_
                             @@[          ]@@    @@@T   7@@@   j@[           7@_
                           @@`               @@  7@@@@_@@@@[ _@[               7@
                          @@    *#@@@@@@@@@@_ @@   7@@@@@`   @` _@@@@@@@@@@*-   @@
                          @@   j@@@@@@@@@@@@@@@@     /@     J@@@@@@@@@@@@@@@@_   }
                          @@ @@@@@@@@@@{@@@@@@@@@@@777777@@@@@@@@@@@@`@_@`@"@@@_ @
                          J@@@]_@@@@@@@@@@CJ@@#`             7@@@7@@@@@@@@@@@@@@@@
                           @@}@@@`      7@@@[     __     __     @@@@[      7@@@@@
                           @@U@@         J@` @@@@@@[     7@@@@@@ @@         @@@@@
                           /@@{@@__     _@`   @@@@_       _@@@@   @@_     _@@@C@@
                             @@7@@]7777[@@   @@[ @@@     @@@`/@@  @@]7777[_@@_@[
                              @@@@@     J@_@_                   _@@@      @@@@
                           j@@@@@@       7@@@@@@@____   ___@@@@@@@@       @@@@@@@
                           @@@@@#         7@@@@@@_@]@[@]@]@@@@@@@@         7@@@@@
                                          _@@@@@@@@@@@@@@@@@@@@@@_
                                        @@@@x _@@@@@@@@@@@@@@@  @@@@u
                                       @@@@x  @@_   `[[[`  _@@@ >@@@@_
                                      7@@@     @C @@@  _@@C @`    _@@@"
                                     J@@@@C_       @_@@@@@      , @@@@@
                                     #[@@@@[     _@@@  J@@@     /l_@@/7L
                                      @@@@@_    7777@@7@7777"   _7@@@@
                                      7`@@@@_@       @@C      J@X@@@ 7
                                        7@@@@@j@      #     @_j@@@@@
                                          @`@@@@/@@       @ @@@@C@@
                                            J@U@@@@@    @@@@@@@@
                                             ` @@@}@@  J@}@@@`
                                                 @@@@@ L@@@@
                                                  "@@@@@@ [
                                                     @@@
                                                     J@
```

<div align="center">

# SIGIL-SENSE

**Passive wardriving firmware for the ESP32 boards you already own.**

ESP32 · ESP32-S3 · ESP32-C5 &nbsp;—&nbsp; Wi-Fi 2.4 / 5 GHz · Bluetooth · GPS · LoRa

[Flash a board](#flash-a-board) · [What it does](#what-it-does) · [Boards](#boards) · [Building](#building-it-yourself) · [Layout](#whats-in-here)

</div>

<br>

<p align="center"><img src="docs/images/screens-a.webp" alt="sigil-sense on a 240x320 screen: Live, Status, Menu and Cluster" width="92%"></p>

Every board in your bag came with its own firmware, and every one of those firmwares prints
something different. One logs CSV, one logs vibes, one only talks to its own phone app, and one
hasn't had a commit since the Obama administration. Getting them to cooperate is a part-time job.

**sigil-sense replaces all of that with one firmware.** Every board speaks the same protocol,
logs the same WiGLE CSV, shares its GPS, and shows up in [Rune](https://github.com/Baph0Mau5/rune)
without any fuss. On the ESP32-C5 it scans 5 GHz too.

And it only listens. No deauth, no beacon spam, no evil portal, no "oops, I knocked the café off
the internet." The attack features from stock Marauder and Biscuit firmware simply aren't in here.
You can't misuse what isn't there.

## Flash a board

The easy way is the web flasher. It runs in Chrome, Edge, Brave or Opera on a computer:

### **→ [baph0mau5.github.io/sigil-flasher](https://baph0mau5.github.io/sigil-flasher/)**

<p align="center"><img src="docs/images/flasher-choose.webp" alt="The web flasher detecting an ESP32-C5 and suggesting the matching board" width="80%"></p>

1. Plug the board in with a **data** USB cable. (Yes, the charge-only cable in your car counts as
   a different cable. Everyone learns this the hard way. Today it's your turn.)
2. Press **Connect board**. The flasher reads the chip and guesses which board it is.
3. **Check the guess.** Then tick "Yes, this is my …". Nothing is written until you do.
4. Leave **Back up** ticked. It saves your current firmware to your computer first, and that
   backup is your only way back to stock. Future you is begging present you here.
5. Press **Flash it** and wait for **Done**.

[docs/GETTING-STARTED.md](docs/GETTING-STARTED.md) covers the local flasher, flashing by hand, and
how to report problems in a way that gets them fixed.

## What it does

**Wardrives, quietly.** Wi-Fi at 2.4 and 5 GHz plus Bluetooth LE, receive-only. Rows go to the SD
card as WiGLE CSV, but only once the GPS has a proper lock, so the first jumpy fixes after a cold
start never end up in your log. Repeats are filtered per drive, and other Sigil boards are never
logged, so you don't upload your own gear to WiGLE like a rookie.

**Uploads from the board itself.** Put your keys on the SD card and the Upload screen sends your
logs to WiGLE, WDGWars and WarDrift over Wi-Fi: one service or all of them, with retries for the
files that failed. Your keys live on your card, never in the firmware.

**Clusters.** Boards team up over ESP-NOW: one **core** logs for up to 16 **nodes**, and each node
can keep its own copy too, in case the link drops. Hand a node to a friend, hide one in the
glovebox, strap one to the dog. (Please don't strap one to the dog.)

**Works with nothing plugged in.** Boards with a screen, SD card and buttons run the whole drive
on their own: Live, Status, Menu, Upload, Logs, Cluster, Detect and LoRa screens. Serial and
Bluetooth control work on every board, screen or not.

<p align="center"><img src="docs/images/screens-b.webp" alt="Detect list, a Flock Safety detection, hunting a tracker, and the LoRa spectrum" width="92%"></p>

**Notices who's watching.** Every Wi-Fi management frame and Bluetooth advert is checked against
known surveillance gear (Flock Safety, ALPR, body cams, ShotSpotter, smart glasses, drones),
trackers (AirTags separated from their owner, Tile, SmartTag and friends) and attack tools
(Flipper Zero, Pineapple, deauthers, skimmers, deauth floods, evil twins). There are no pop-ups:
a small eye shows up in the header, pink for high confidence. Open it, pick the device, and
**HUNT** it with a live CLOSER / FURTHER gauge. A tracker only counts as *following* you after
it's been seen at three places at least 500 m apart, over ten minutes or more. It's not paranoia
if the firmware has receipts.

**LoRa on the T-Deck Plus.** The SX1262 surveys Meshtastic, MeshCore and LoRaWAN, decodes what's
on the public channels, sweeps 902–928 MHz, and lets you chat on the public mesh channels from the
keyboard. It's receive-only except when you send a message.

<p align="center"><img src="docs/images/screens-c.webp" alt="Upload, Logs and the LoRa hub" width="70%"></p>

**Gets along with Rune.** Pair boards with Rune over Bluetooth or USB and every board's captures
land on one map. Rune also flashes boards and updates them over the air.

<p align="center"><img src="docs/images/rune-map.webp" alt="Rune's map with three Sigil boards streaming" width="88%"></p>

## Boards

| Board | Chip | Notes |
|---|---|---|
| JCMK Marauder Mini v3, v8 | ESP32-C5 | screen, SD, GPS |
| JCMK Marauder v6 / v6.1, v4 OG | ESP32 | 2.4 GHz only |
| JCMK C5 Wardriver | ESP32-C5 | |
| JCMK BFFB v2 (Flipper Zero board) | ESP32-C5 | also talks to the Flipper's Sigil app |
| AWOK Dual C5 Touch | 2 × ESP32-C5 | flash both ports; one 2.4 GHz, one 5 GHz |
| AWOK Dual C5 Mini | 2 × ESP32-C5 | **untested**: see below |
| Biscuit Crumb | ESP32-C5 | node |
| LilyGo T-Deck Plus | ESP32-S3 | keyboard, trackball, LoRa |
| LilyGo T-Dongle C5 | ESP32-C5 | screen, SD |
| Waveshare ESP32-C5 Touch LCD 3.5" | ESP32-C5 | touch |
| Seeed XIAO ESP32-C5 | ESP32-C5 | node |
| Generic ESP32-C5 devkit, ESP32 WROOM | | |
| RockBase NM-CYD-C5 | ESP32-C5 | screen; build it yourself, not on the web flasher yet |
| LilyGo T-Dongle S3 | ESP32-S3 | screen, SD; build it yourself, not on the web flasher yet |
| Seeed Wio Tracker L2 | ESP32-S3 | screen, SD; build it yourself, not on the web flasher yet |

The full list, with pins, lives in [`firmware/sigil-sense/boards.conf`](firmware/sigil-sense/boards.conf),
and the board surveys (stock firmware, vendor protocols, who wired what where) are in
[`HARDWARE.md`](HARDWARE.md).

**Got an untested board?** Flash it, keep the backup, and open an issue saying what works. Attach
the backup too: the pins in it show how the screen and SD card are wired. You'll be doing science.

### Dual-chip boards

The AWOK Dual C5 boards and the dual Marauders have two ESP32-C5s, each on its own USB port. Flash
both, then set one to 2.4 GHz and the other to 5 GHz so the pair covers both bands. The web
flasher lists each port separately. By hand:

```sh
./flash.sh awok-dual-c5-touch /dev/ttyACM0   # chip A
./flash.sh awok-dual-c5-touch /dev/ttyACM1   # chip B
echo '{"cmd":"band","v":"2g4"}' > /dev/ttyACM0   # once; saved on the board
echo '{"cmd":"band","v":"5g"}'  > /dev/ttyACM1
```

## Using it

- **SD card:** FAT32. exFAT won't mount, no matter how nicely you ask. Logs go to
  `/sigil/sigil_NNNN.csv`.
- **Starting:** boards with a screen boot *stopped*. Start the drive from Menu > WARDRIVE, the
  Live screen's centre button, Rune, or by sending `scan`. Screenless nodes start by themselves.
- **Uploading:** put your keys and Wi-Fi in `/sigil/upload.txt` on the card. The format and the
  serial upload commands are in [the firmware README](firmware/sigil-sense/README.md#uploading-to-wigle-wdgwars-and-wardrift).
  Keep that card private, and never commit an `upload.txt`.
- **Serial:** 115200 baud. Every line out is `@SIGIL {json}`; try `info`, `stat`, `sd` and `gps`.
  The whole protocol is in [the firmware README](firmware/sigil-sense/README.md#protocol-115200-baud-8n1).

## Building it yourself

You need ESP-IDF v5.5 (built and tested with v5.5.6; v6 is untested).

```sh
. ~/esp/esp-idf/export.sh                 # put idf.py on PATH
cd firmware/sigil-sense
./build.sh marauder-mini-v3               # any board name from boards.conf
./flash.sh marauder-mini-v3 /dev/ttyUSB0
```

**Back the board up first**, because flashing replaces what's on it:
`esptool.py --chip esp32c5 --port /dev/ttyUSB0 read_flash 0 ALL my-board-backup.bin`.

The screens are plain drawing code with no hardware in it, so you can render any of them on your
PC. That's where every screenshot above came from:

```sh
cc -Imain tools/ui_preview.c main/ui_render.c -o /tmp/uiprev && /tmp/uiprev /tmp/ui.ppm 0
```

Pushing a `fw-*` tag (or pressing "Run workflow" on the Actions tab) runs
`.github/workflows/firmware.yml`, which builds every board and publishes a firmware release. `flasher/publish.sh` then copies that release to the public flasher.

## What's in here

| Path | What |
|---|---|
| `firmware/sigil-sense/` | The firmware (ESP-IDF 5.5). Board list in `boards.conf`, the full reference in its `README.md`. |
| `firmware/rune-link/`, `firmware/tdongle-bundle/` | Rune Link and the T-Dongle bundle. |
| `flipper/sigil/` | The Sigil app for the Flipper Zero: Sub-GHz finds and the BFFB link. |
| `flasher/` | The browser flasher (Web Serial + esptool-js), its release scripts and the public repo's README. |
| `hardware/`, `HARDWARE.md` | Hardware design notes and board surveys. |
| `docs/` | Getting started, and the pictures in this README. |
| `LICENSE`, `TRADEMARKS.md`, `THIRD-PARTY-NOTICES.md` | MIT for the code, the brand rules, and everyone else's licenses. |

## License

sigil-sense is [MIT](LICENSE): flash it, fork it, port it to the board we haven't heard of yet, just
keep the copyright notice. One exception, because the Flipper wrote the rules first: the Flipper app
in `flipper/sigil/` builds on the GPL-3.0 Flipper firmware, so it's [GPL-3.0](flipper/sigil/LICENSE).

The names and the sigil art are ours, not MIT. [TRADEMARKS.md](TRADEMARKS.md) says what that means
(short version: fork freely, just don't call your build the official one). Everyone else's work we
lean on is in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

<br>

<div align="center">

<sub>Receive-only. sigil-sense never transmits attack frames.<br>
Brought to you by the Cvlt of Baph0Mau5. Code MIT, art and names ours.</sub>

</div>
