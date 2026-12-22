#!/usr/bin/env bash
# Start the Sigil flasher.
#   flasher/run.sh           download the latest firmware release, then open the flasher
#   flasher/run.sh --local   use the firmware built on this computer (firmware/sigil-sense/build)
#   RUNE_LINK_ZIP=<zip> ...  also offer Rune Link (rune-link-firmware.zip from a Rune release)
# Needs: python3; for releases, the GitHub CLI (gh) logged in to an account with access to the repo.
# Opens http://localhost:8742 (Web Serial needs Chrome, Edge, Brave or Opera).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); cd "$HERE"
REPO=${SIGIL_REPO:-Baph0Mau5/sigil-sense}
PORT=${SIGIL_FLASHER_PORT:-8742}

if [ "${1:-}" = "--local" ]; then
  python3 make_release.py --out firmware
else
  command -v gh >/dev/null || { echo "Install the GitHub CLI (https://cli.github.com) and run: gh auth login"; exit 1; }
  gh auth status >/dev/null 2>&1 || { echo "Log in first: gh auth login"; exit 1; }
  tag=$(gh release list --repo "$REPO" --limit 20 --json tagName,isPrerelease --jq '[.[] | select(.tagName | startswith("fw-"))][0].tagName')
  [ -n "$tag" ] && [ "$tag" != "null" ] || { echo "No firmware release found in $REPO yet."; exit 1; }
  if [ "$(cat firmware/.release 2>/dev/null)" != "$tag" ]; then
    echo "Downloading firmware $tag ..."
    tmp=$(mktemp -d)
    gh release download "$tag" --repo "$REPO" --pattern 'sigil-firmware.zip' --dir "$tmp"
    rm -rf firmware && mkdir firmware
    python3 -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])" "$tmp/sigil-firmware.zip" firmware
    echo "$tag" > firmware/.release
    rm -rf "$tmp"
  else
    echo "Firmware $tag already downloaded."
  fi
fi

# Rune Link too: RUNE_LINK_ZIP=<rune-link-firmware.zip> (from a Rune release, or Rune's
# scripts/build-runelink.sh) adds it to the firmware here.
if [ -n "${RUNE_LINK_ZIP:-}" ]; then python3 add_runelink.py "$RUNE_LINK_ZIP" firmware; fi

url="http://localhost:$PORT/"
echo "Sigil flasher: $url   (Ctrl+C to stop)"
( sleep 1; if command -v xdg-open >/dev/null; then xdg-open "$url"; elif command -v open >/dev/null; then open "$url"; fi ) >/dev/null 2>&1 &
exec python3 -m http.server "$PORT" --bind 127.0.0.1
