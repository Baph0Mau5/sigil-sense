# Getting started

Welcome, test subject. Thanks for volunteering your hardware to science.

## What's where

- `firmware/sigil-sense/`: the firmware, for ESP32, ESP32-S3 and ESP32-C5 boards.
- `flasher/`: the browser flasher.
- `HARDWARE.md` and `hardware/`: the hardware notes.

## Flash a board: the easy way

Open **https://baph0mau5.github.io/sigil-flasher/** in Chrome, Edge, Brave or Opera on a
computer. (Firefox and Safari can't talk to USB serial. Not my rule.)

1. Plug the board in with a **data** cable and press **Connect board**. The flasher works out
   which board it is.
2. **Check its guess.** Then tick "Yes, this is my …". It flashes nothing until you do.
3. Leave **Back up** ticked. That saves your current firmware to your computer first, and the
   backup is the *only* way back to stock. Skip it and you're on your own, pal.

### A build that isn't public yet

Run `flasher/run.sh`. It opens the same flasher on your own computer with the newest release from
this repo. You need Python 3 and `gh auth login`.

### Untested boards

Boards marked **Untested** (for now, the AWOK Dual C5 Mini) have never run on real hardware. If
you own one: flash it, keep the backup, and open an issue saying what works. Attach the backup
file too, because the pins in it show how the board's screen and SD card are wired. Congratulations,
you're the QA department now.

## Flash a board: by hand

For people who like typing.

1. Install ESP-IDF v5.5 and load it: `. ~/esp/esp-idf/export.sh`
2. Find your board's name in `firmware/sigil-sense/boards.conf`.
3. **Back the board up first.** Flashing replaces whatever is on it:
   ```sh
   esptool.py --chip esp32c5 --port /dev/ttyUSB0 read_flash 0 ALL my-board-backup.bin
   ```
   Use `esp32s3` or `esp32` for those chips. Boards with native USB show up as `/dev/ttyACM0`
   instead.
4. Build and flash:
   ```sh
   cd firmware/sigil-sense
   ./build.sh <board>
   ./flash.sh <board> /dev/ttyUSB0
   ```
5. Open the port at 115200 baud. You'll see `@SIGIL {...}` lines scroll by. Type `info`, `stat`,
   `sd` or `gps` and it answers.

On Linux, add yourself to the serial group (`uucp` on Arch, `dialout` on Debian and Ubuntu), then
log out and back in. Yes, all the way out. No, a new terminal doesn't count.

## Logging and uploads

- **Use a FAT32 microSD card.** exFAT won't mount.
- Logs go to `/sigil/sigil_NNNN.csv` in WiGLE CSV format.
- **Nothing is logged until the GPS has a full lock.** If your log is empty, go outside. Touch
  grass. Let the GPS see the sky.
- Boards with a screen boot *stopped*. Start them from Menu > WARDRIVE or send `scan`.

To upload to WiGLE, WDGWars or WarDrift, put your own keys and Wi-Fi details in
`/sigil/upload.txt` on the card. The format is in
[the firmware README](../firmware/sigil-sense/README.md#uploading-to-wigle-wdgwars-and-wardrift).
Keys never go in the firmware, and **never commit an `upload.txt`**. I'm looking at you.

## Reporting problems

Open a GitHub issue with:

- the board's name and its `info` line,
- what you did and what happened instead,
- the serial output around it.

**Mask any keys or Wi-Fi passwords before you paste.** "It doesn't work", with nothing else, is
not a bug report. It's a cry for help, and we can't help with those.
