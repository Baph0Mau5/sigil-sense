#!/usr/bin/env bash
# Build the T-Dongle bundle: Rune Link (BLE relay for Rune) and sigil-sense (Wi-Fi/Bluetooth
# node) in one flash image, switchable from Rune or with a command ("mode" / "mode link").
#   . ~/esp/esp-idf/export.sh
#   ./build.sh c5 | s3 | all
# Output: out/<c5|s3>/ (the parts, which ./flash.sh <c5|s3> <port> writes, keeping the dongle's
# settings and pairings) and out/tdongle-<c5|s3>-bundle.bin (one image at 0x0, for a fresh install: wipes them).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); cd "$HERE"
command -v idf.py >/dev/null || { echo "idf.py not found: run . ~/esp/esp-idf/export.sh"; exit 1; }
[ $# -eq 1 ] || { echo "usage: $0 c5|s3|all"; exit 2; }
[ "$1" = all ] && set -- c5 s3
mkdir -p out
for v in "$@"; do
  case "$v" in c5) chip=esp32c5 ;; s3) chip=esp32s3 ;; *) echo "unknown dongle $v (c5 | s3)"; exit 2 ;; esac
  board=lilygo-t-dongle-$v
  echo "== Rune Link for $board"
  (cd ../rune-link && RL_BUNDLE_DEFAULTS="$HERE/sdkconfig.bundle" ./build.sh "$board" >/dev/null)
  echo "== sigil-sense for $board"
  (cd ../sigil-sense && SIGIL_BUNDLE_DEFAULTS="$HERE/sdkconfig.bundle" ./build.sh "$board" >/dev/null)
  rl=../rune-link/build/$board-bundle; ss=../sigil-sense/build/$board-bundle
  # Bootloader and partition table from the Rune Link build (both builds use the same table). The
  # bootloader's offset depends on the chip (C5: 0x2000, S3: 0x0): take it from that build.
  boot=$(awk '/bootloader\.bin/{print $1}' "$rl/flash_args")
  [ -n "$boot" ] || { echo "no bootloader offset in $rl/flash_args"; exit 1; }
  esptool.py --chip "$chip" merge_bin -o "out/tdongle-$v-bundle.bin" --flash_mode dio --flash_freq 80m --flash_size 16MB \
    "$boot" "$rl/bootloader/bootloader.bin" 0x8000 "$rl/partition_table/partition-table.bin" \
    0x10000 "$rl/ota_data_initial.bin" 0x20000 "$rl/rune-link.bin" 0x220000 "$ss/sigil-sense.bin" >/dev/null
  # The parts on their own too: flash.sh writes these, skipping nvs (0x9000), so a dongle keeps its
  # settings and Bluetooth pairings. The merged image (0xFF between parts) wipes them: fresh installs.
  mkdir -p "out/$v"
  cp "$rl/bootloader/bootloader.bin" "$rl/partition_table/partition-table.bin" "$rl/ota_data_initial.bin" "$rl/rune-link.bin" "$ss/sigil-sense.bin" "out/$v/"
  printf '%s\n' "--flash_mode dio --flash_freq 80m --flash_size 16MB" "$boot bootloader.bin" "0x8000 partition-table.bin" \
    "0x10000 ota_data_initial.bin" "0x20000 rune-link.bin" "0x220000 sigil-sense.bin" > "out/$v/flash_args"
  ls -l "out/tdongle-$v-bundle.bin"
done
