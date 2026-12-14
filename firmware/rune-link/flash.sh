#!/bin/bash
# Flash Rune Link to a board over its native USB port.
#   ./flash.sh <board> /dev/ttyACM0
# Following the Sigil flashing rules: ask the board what it is, back up its flash first.
set -euo pipefail
cd "$(dirname "$0")"
b=${1:?board}; port=${2:?port}
case "$b" in *c5) chip=esp32c5 ;; *s3) chip=esp32s3 ;; *) echo "unknown board"; exit 2 ;; esac
[ -f "build/$b/flash_args" ] || { echo "build it first: ./build.sh $b"; exit 1; }
mac=$(esptool.py --chip "$chip" -p "$port" --before usb_reset read_mac 2>/dev/null | awk '/^MAC:/{gsub(":","",$2); print $2; exit}')
[ -n "$mac" ] || { echo "no $chip answered on $port"; exit 1; }
backups=$(cd ../.. && pwd)/../sigil/firmware/backups
mkdir -p "$backups"
bak="$backups/$b-$mac-before-rune-link-$(date +%F).bin"
if [ ! -f "$bak" ]; then
  echo "== backing up the whole flash to $bak"
  esptool.py --chip "$chip" -p "$port" --before usb_reset read_flash 0 ALL "$bak"
fi
echo "== flashing Rune Link ($b)"
(cd "build/$b" && esptool.py --chip "$chip" -p "$port" --before usb_reset --after hard_reset write_flash @flash_args)
