#!/usr/bin/env bash
# Render the keymap cheatsheet to a JPEG.
# Usage: scripts/cheatsheet/render.sh [output.jpg]   (default: ./mona2-keymap-cheatsheet.jpg)
# Needs: python3, chromium or google-chrome, ImageMagick (magick). Fonts load from Google Fonts, so it needs network.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
repo="$(cd "$here/../.." && pwd)"
out="$(realpath -m "${1:-mona2-keymap-cheatsheet.jpg}")"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

browser="$(command -v chromium || command -v google-chrome-stable || command -v google-chrome)" || { echo "need chromium or google-chrome" >&2; exit 1; }
python3 "$here/gen.py" "$repo/config/mona2.keymap" "$tmp/cheatsheet.html"
"$browser" --headless=new --disable-gpu --hide-scrollbars --force-device-scale-factor=1 \
  --window-size=2800,2000 --virtual-time-budget=4000 \
  --screenshot="$tmp/shot.png" "file://$tmp/cheatsheet.html" 2>/dev/null
# trim the empty page background, then put back an even margin
magick "$tmp/shot.png" -trim +repage -bordercolor '#f3f4f1' -border 56 -quality 92 "$out"
echo "wrote $out"
