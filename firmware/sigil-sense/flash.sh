#!/usr/bin/env bash
# Flash a built board.  Usage: ./flash.sh <board> <serial-port>
# Uses esptool via idf.py. For AWOK/Marauder DUAL boards, run once per USB port (one per chip).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); cd "$HERE"
board=${1:-}; port=${2:-}
[ -n "$board" ] && [ -n "$port" ] || { echo "Usage: ./flash.sh <board> <serial-port>"; exit 1; }
[ -d "build/$board" ] || { echo "Not built yet. Run ./build.sh $board first."; exit 1; }
command -v idf.py >/dev/null || { echo "Source ESP-IDF first: . \$IDF_PATH/export.sh"; exit 1; }
idf.py -B "build/$board" -p "$port" flash
echo "Flashed. Open the serial port at 115200 baud to see @SIGIL lines, or just plug it into the wardriver."
