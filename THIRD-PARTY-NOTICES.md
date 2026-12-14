# Third-party notices

sigil-sense's own code is MIT licensed ([LICENSE](https://github.com/Baph0Mau5/sigil-sense/blob/main/LICENSE)),
except the Flipper app, which is GPL-3.0 (below). It is built with, and in places ships, other
people's work under their own licenses.

| What | Where | License |
|---|---|---|
| [ESP-IDF](https://github.com/espressif/esp-idf), including NimBLE and esp_lcd | every firmware image | Apache-2.0 |
| [esptool-js](https://github.com/espressif/esptool-js) 0.7.1 (includes pako) | the browser flasher, `flasher/vendor/` | Apache-2.0 ([esptool-js-LICENSE](https://github.com/Baph0Mau5/sigil-sense/blob/main/flasher/vendor/esptool-js-LICENSE)); pako is MIT AND Zlib |
| 8x8 screen font, converted from the `drdos8x8` console font in the Linux [kbd](https://kbd-project.org/) package | `firmware/sigil-sense/main/font8x8.h` | bitmap font data, as distributed with kbd |

## The Flipper app is GPL-3.0

`flipper/sigil/` is a Flipper Zero app. It builds against the Flipper Zero firmware SDK, which is
GPL-3.0, so the app is GPL-3.0 too: see [flipper/sigil/LICENSE](https://github.com/Baph0Mau5/sigil-sense/blob/main/flipper/sigil/LICENSE).
Its complete source is that folder. The rest of sigil-sense stays MIT.

## Names

ESP32, LilyGo, Heltec, Waveshare, Seeed, Flipper Zero, Marauder, AWOK and the other board and
device names are trademarks of their owners. The sigil-sense names and art are covered in
[TRADEMARKS.md](https://github.com/Baph0Mau5/sigil-sense/blob/main/TRADEMARKS.md).
