#!/bin/sh
# Renders assets/icon.svg into packaging/macos/Redeye.icns. Needs rsvg-convert (brew install librsvg).
set -eu
cd "$(dirname "$0")/.."
SET=$(mktemp -d)/Redeye.iconset
mkdir -p "$SET"
for s in 16 32 128 256 512; do
    rsvg-convert -w "$s" -h "$s" assets/icon.svg -o "$SET/icon_${s}x${s}.png"
    d=$((s * 2))
    rsvg-convert -w "$d" -h "$d" assets/icon.svg -o "$SET/icon_${s}x${s}@2x.png"
done
iconutil -c icns "$SET" -o packaging/macos/Redeye.icns
echo "wrote packaging/macos/Redeye.icns"
