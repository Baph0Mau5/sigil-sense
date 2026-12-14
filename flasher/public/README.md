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

# SIGIL // FLASHER

**Put sigil-sense on your ESP32 board in about a minute. From a browser. No toolchain, no drama.**

### **→ [Open the flasher](https://baph0mau5.github.io/sigil-flasher/)**

<sub>Chrome, Edge, Brave or Opera on a computer · firmware `@FW_TAG@`</sub>

</div>

<br>

![The Sigil flasher](docs/images/flasher.webp)

Look, you could install ESP-IDF, chase down the right Python version, read three forum threads
from 2019 and pick the wrong serial port twice. Or you could press a button on a web page. I know
which one I'd pick. Actually, I picked it for you. You're welcome.

**sigil-sense** is passive wardriving firmware for ESP32, ESP32-S3 and ESP32-C5 boards. It
listens to Wi-Fi (2.4 and 5 GHz on the C5) and Bluetooth, logs WiGLE CSV to the SD card once the
GPS has a real lock, and uploads to WiGLE, WDGWars and WarDrift straight from the board. It notices
trackers, surveillance gear and skimmers nearby, and it clusters with other Sigil boards over
ESP-NOW. And it only listens: there are no attack features in it at all.

## How it works

<p align="center"><img src="docs/images/flasher-choose.webp" alt="The flasher detects the chip and suggests the matching board" width="80%"></p>

1. **Plug in** the board with a *data* USB cable. The charge-only cable from the gas station will
   not work, no matter how hard you believe in it.
2. **Connect board.** The flasher reads the chip, its MAC and flash size, listens to what it's
   running now, and puts its best guesses for the board first.
3. **Check the guess** and tick "Yes, this is my …". Nothing gets written until you do.
4. **Back it up.** Leave the backup ticked and your current firmware is saved to your computer
   first, in 1–4 minutes. That file is your only way back to stock, so keep it somewhere you'll
   find it again. (Not "Downloads". You'll never find it in Downloads.)
5. **Flash it**, wait for **Done**, and go for a drive.

## What you get

<p align="center"><img src="docs/images/screens-a.webp" alt="sigil-sense on a board's screen: Live, Status, Menu and Cluster" width="92%"></p>

On boards with a screen, sigil-sense runs the whole drive by itself: live counts, GPS and SD card
status, the menu, uploads, a list of your log files with each one's upload state, and the cluster.

<p align="center"><img src="docs/images/screens-b.webp" alt="Detect list, one detection, hunting a tracker, and the LoRa spectrum" width="92%"></p>

When something worth knowing about turns up (a Flock camera, a tracker that's been following you
around, a Flipper in the next booth), a small eye appears in the header. Open it and you can
**HUNT** the device with a live signal gauge.

## Boards on the flasher

JCMK Marauder Mini v3, v8, v6 / v6.1 and v4 OG · JCMK C5 Wardriver · JCMK BFFB v2 · AWOK Dual C5
Touch (both ports) · AWOK Dual C5 Mini (untested) · Biscuit Crumb · LilyGo T-Deck Plus ·
LilyGo T-Dongle C5 · Waveshare ESP32-C5 Touch LCD 3.5" · Seeed XIAO ESP32-C5 · generic ESP32-C5
devkits · generic ESP32 (WROOM)

**Dual-chip boards** (AWOK Dual C5, dual Marauders) have two chips on two USB ports. Flash both,
and set one to 2.4 GHz and the other to 5 GHz so the pair covers both bands.

## Good to know

- **SD cards must be FAT32.** exFAT won't mount.
- **Boards with a screen boot stopped.** Start the drive from Menu > WARDRIVE.
- **Nothing is logged until the GPS has a full lock.** An empty log usually means the board never
  saw the sky.
- **Upload keys go on the SD card**, in `/sigil/upload.txt`, never in the firmware. Keep the card
  private.
- **Linux:** if the browser can't open the port, add yourself to the serial group (`dialout` on
  Debian and Ubuntu, `uucp` on Arch) and log out and back in.

## About this repo

It holds only the flasher page and the built firmware images. Both are copied here from
[sigil-sense](https://github.com/Baph0Mau5/sigil-sense) with each release, so send pull requests
there; anything opened here gets overwritten. Flashing uses
[esptool-js](https://github.com/espressif/esptool-js) (Apache-2.0).

## License

[MIT](LICENSE), same as sigil-sense. The names and the sigil art aren't part of that: see
[TRADEMARKS.md](https://github.com/Baph0Mau5/sigil-sense/blob/main/TRADEMARKS.md). Everyone else's
licenses are in [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

<br>

<div align="center">

<sub>Receive-only firmware. Brought to you by the Cvlt of Baph0Mau5. Code MIT, art and names ours.</sub>

</div>
