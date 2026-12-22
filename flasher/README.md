# Sigil flasher
Browser flasher for sigil-sense (Web Serial + esptool-js). Run `./run.sh` (latest release) or
`./run.sh --local` (this computer's builds). Open `http://localhost:8742/?demo` to see the
choose/confirm screens without a board.

- `add_runelink.py`: adds Rune Link (the dongle firmware for Rune, `rune-link-firmware.zip` from every
  Rune release) to a packaged firmware folder. `publish.sh` takes it from the latest Rune release;
  `RUNE_LINK_ZIP=<zip> ./run.sh` adds it locally. The flasher then offers Sigil or Rune Link for those chips.
- `make_release.py`: packages `firmware/sigil-sense/build/<board>` + `manifest.json` (used by CI and `--local`).
- `flasher.js`: listen to the running firmware (Sigil `info`, or stock-firmware clues), read the chip
  (esptool-js), rank boards for that chip, require confirmation, optional full-flash backup, flash with
  MD5 verify, restart and check the board reports the chosen name. Stock boards get their settings
  area (0x9000-0xF000) cleared; boards already on Sigil keep it.
- `assets/background.jpg`: the background art.
- `vendor/esptool-js-0.7.1.js`: esptool-js 0.7.1 bundle (Apache-2.0, see `vendor/esptool-js-LICENSE`;
  npm integrity sha512-vw1isT5R…Q7VeSA== verified).
- CI: `.github/workflows/firmware.yml` builds every board in espressif/idf:v5.5.6 and publishes a
  `fw-*` release with `sigil-firmware.zip`.
