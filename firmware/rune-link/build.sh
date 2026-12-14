#!/bin/bash
# Build Rune Link for one board, or all of them.
#   . ~/esp/esp-idf/export.sh
#   ./build.sh lilygo-t-dongle-c5     (or: lilygo-t-dongle-s3, xiao-esp32c5, xiao-esp32s3, all)
# Output: build/<board>/rune-link.bin (+ bootloader, partition table, flash_args).
set -euo pipefail
cd "$(dirname "$0")"
command -v idf.py >/dev/null || { echo "idf.py not found: run . ~/esp/esp-idf/export.sh"; exit 1; }

board_target() {
  case "$1" in
    lilygo-t-dongle-c5) echo "esp32c5 RUNE_LINK_BOARD_TDONGLE_C5" ;;
    lilygo-t-dongle-s3) echo "esp32s3 RUNE_LINK_BOARD_TDONGLE_S3" ;;
    xiao-esp32c5)       echo "esp32c5 RUNE_LINK_BOARD_XIAO_C5" ;;
    xiao-esp32s3)       echo "esp32s3 RUNE_LINK_BOARD_XIAO_S3" ;;
    *) return 1 ;;
  esac
}
BOARDS="lilygo-t-dongle-c5 lilygo-t-dongle-s3 xiao-esp32c5 xiao-esp32s3"
[ $# -eq 1 ] || { echo "usage: $0 <board>|all   boards: $BOARDS"; exit 2; }
[ "$1" = all ] && set -- $BOARDS

for b in "$@"; do
  read -r target opt < <(board_target "$b") || { echo "unknown board $b (known: $BOARDS)"; exit 2; }
  dir=build/$b
  # T-Dongle bundle (../tdongle-bundle/build.sh): built for the bundle's partition table, with the
  # switch to sigil-sense. Its own build directory.
  bcfg=""; bdef=(-D RL_BUNDLE=)
  if [ -n "${RL_BUNDLE_DEFAULTS:-}" ]; then dir=build/$b-bundle; bcfg=";$RL_BUNDLE_DEFAULTS"; bdef=(-D RL_BUNDLE=1); fi
  mkdir -p "$dir"
  printf 'CONFIG_%s=y\n' "$opt" > "$dir/sdkconfig.board"
  echo "== $b ($target)"
  idf.py -B "$dir" -D IDF_TARGET="$target" -D SDKCONFIG="$dir/sdkconfig" \
    -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.$target;$dir/sdkconfig.board$bcfg" "${bdef[@]}" build
done
