#!/usr/bin/env bash
# Publish the flasher + the latest firmware release to the PUBLIC site
#   https://baph0mau5.github.io/sigil-flasher/
# The site gets the flasher page, the built firmware images and the license files; the source
# lives in the sigil-sense repo.
# Rune Link (the dongle firmware, built with every Rune release) is added from the latest Rune
# release's rune-link-firmware.zip, so the web flasher and Rune's own flasher offer it too.
# Uses your own GitHub login (gh). Usage: flasher/publish.sh [fw-tag [rune-tag]]
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=Baph0Mau5/sigil-sense
PUB=Baph0Mau5/sigil-flasher
RUNE=Baph0Mau5/rune

tag=${1:-$(gh release list --repo "$SRC" --limit 20 --json tagName --jq '[.[] | select(.tagName | startswith("fw-"))][0].tagName')}
[ -n "$tag" ] && [ "$tag" != "null" ] || { echo "No fw-* release in $SRC yet."; exit 1; }
echo "Publishing firmware $tag to $PUB"

work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
gh release download "$tag" --repo "$SRC" --pattern 'sigil-firmware.zip' --dir "$work"
rtag=${2:-$(gh release view --repo "$RUNE" --json tagName --jq .tagName 2>/dev/null || true)}
if [ -n "$rtag" ] && gh release download "$rtag" --repo "$RUNE" --pattern 'rune-link-firmware.zip' --dir "$work" 2>/dev/null; then
  echo "Adding Rune Link from Rune $rtag"
else
  echo "No rune-link-firmware.zip in Rune ${rtag:-(no release)}: publishing without Rune Link." >&2
  rtag=
fi
gh repo clone "$PUB" "$work/site" -- --quiet
find "$work/site" -mindepth 1 -maxdepth 1 ! -name .git -exec rm -rf {} +

cp "$HERE"/index.html "$HERE"/flasher.js "$HERE"/style.css "$HERE"/md5.js "$work/site/"
cp -r "$HERE"/assets "$HERE"/vendor "$work/site/"
mkdir "$work/site/firmware"
python3 -c "import zipfile,sys; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])" "$work/sigil-firmware.zip" "$work/site/firmware"
[ -f "$work/rune-link-firmware.zip" ] && python3 "$HERE/add_runelink.py" "$work/rune-link-firmware.zip" "$work/site/firmware"
touch "$work/site/.nojekyll"
# The public repo's README and its pictures (flasher/public): @FW_TAG@ becomes the release tag.
cp -r "$HERE"/public/docs "$work/site/"
cp "$HERE"/../LICENSE "$HERE"/../THIRD-PARTY-NOTICES.md "$work/site/"
sed "s/@FW_TAG@/$tag/g" "$HERE"/public/README.md > "$work/site/README.md"

cd "$work/site"
git add -A
if git diff --cached --quiet; then echo "Nothing changed."; else
  git -c user.name="Baph0Mau5" -c user.email="316056130+Baph0Mau5@users.noreply.github.com" commit -q -m "Firmware $tag${rtag:+, Rune Link from Rune $rtag}"
  git push -q origin HEAD:main
  echo "Pushed."
fi
if ! gh api "repos/$PUB/pages" >/dev/null 2>&1; then
  gh api -X POST "repos/$PUB/pages" -f "source[branch]=main" -f "source[path]=/" >/dev/null && echo "GitHub Pages turned on."
fi
echo "Live in a minute or two at https://baph0mau5.github.io/sigil-flasher/"
