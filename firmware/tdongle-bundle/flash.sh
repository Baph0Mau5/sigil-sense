#!/usr/bin/env bash
# Flash the T-Dongle bundle:  ./flash.sh c5|s3 <serial-port>
# Following the Sigil flashing rules: ask the chip what it is, and back up the whole flash first
# unless a backup of this dongle already exists (a dongle that already runs Rune Link has one).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); cd "$HERE"
v=${1:?c5|s3}; port=${2:?port}
case "$v" in c5) chip=esp32c5 ;; s3) chip=esp32s3 ;; *) echo "unknown dongle"; exit 2 ;; esac
[ -f "out/$v/flash_args" ] || { echo "build it first: ./build.sh $v"; exit 1; }
mac=$(esptool.py --chip "$chip" -p "$port" --before usb_reset read_mac 2>/dev/null | awk '/^MAC:/{gsub(":","",$2); print $2; exit}')
[ -n "$mac" ] || { echo "no $chip answered on $port"; exit 1; }
backups=$(cd ../.. && pwd)/../sigil/firmware/backups
mkdir -p "$backups"
if ! ls "$backups"/lilygo-t-dongle-"$v"-*"$mac"* >/dev/null 2>&1 && ! ls "$backups"/lilygo-t-dongle-"$v"-*"${mac:0:6}"*"${mac:6}"* >/dev/null 2>&1; then
  bak="$backups/lilygo-t-dongle-$v-$mac-before-bundle-$(date +%F).bin"
  echo "== backing up the whole flash to $bak"
  esptool.py --chip "$chip" -p "$port" --before usb_reset read_flash 0 ALL "$bak"
fi
# The parts only (not nvs at 0x9000): settings and Bluetooth pairings stay. A freshly flashed
# bundle boots Rune Link (blank otadata = the first app).
echo "== flashing the bundle (out/$v)"
(cd "out/$v" && esptool.py --chip "$chip" -p "$port" --before usb_reset --after hard_reset write_flash @flash_args)
