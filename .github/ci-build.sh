#!/usr/bin/env bash
# Runs inside espressif/idf (see .github/workflows/firmware.yml): host tests, then every board.
set -euo pipefail
git config --global --add safe.directory "$PWD"
. "$IDF_PATH/export.sh" >/dev/null

echo "::group::Host tests"
command -v cc >/dev/null || { apt-get update -qq && apt-get install -y -qq gcc libc6-dev; }
( cd firmware/sigil-sense/test
  M=$IDF_PATH/components/mbedtls/mbedtls; J=$IDF_PATH/components/json/cJSON
  cc -I../main -I$M/include -I$J test_firmware.c ../main/sigil_proto.c ../main/nmea.c ../main/secparse.c \
     ../main/wigle.c ../main/upload_fmt.c ../main/cluster_proto.c ../main/led_pattern.c ../main/lora_proto.c \
     ../main/lora_crypto.c ../main/detect_sig.c ../main/logdedup.c ../main/upload_db.c ../main/hop_plan.c ../main/lc76g.c $J/cJSON.c \
     $M/library/aes.c $M/library/aesni.c $M/library/aesce.c $M/library/sha256.c $M/library/platform_util.c \
     -lm -o /tmp/test_firmware
  /tmp/test_firmware )
echo "::endgroup::"

cd firmware/sigil-sense
for b in $(grep -vE '^\s*#|^\s*$' boards.conf | cut -d'|' -f1); do
  echo "::group::$b"
  ./build.sh "$b"
  # Keep only what the flasher needs (a full build folder is ~1 GB).
  d=build/$b
  find "$d" -mindepth 1 -maxdepth 1 ! -name flash_args ! -name bootloader ! -name partition_table ! -name sigil-sense.bin ! -name ota_data_initial.bin -exec rm -rf {} +
  find "$d/bootloader" -mindepth 1 ! -name bootloader.bin -exec rm -rf {} + 2>/dev/null || true
  find "$d/partition_table" -mindepth 1 ! -name partition-table.bin -exec rm -rf {} + 2>/dev/null || true
  df -h . | tail -1
  echo "::endgroup::"
done
chmod -R a+rX build
