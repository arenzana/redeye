#!/bin/sh
# Renders packaging/macos/dmg/background.html to background.tiff (1x and 2x in one file) with a
# headless Chrome or Brave. Run after changing the HTML; the TIFF is checked in.
set -eu
cd "$(dirname "$0")/../packaging/macos/dmg"
CH="/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"
[ -x "$CH" ] || CH="/Applications/Brave Browser.app/Contents/MacOS/Brave Browser"
T=$(mktemp -d)
for k in 1 2; do
    "$CH" --headless=new --disable-gpu --hide-scrollbars --window-size=660,420 \
        --force-device-scale-factor=$k --user-data-dir="$T/p$k" \
        --screenshot="$T/bg$k.png" "file://$PWD/background.html" >/dev/null 2>&1 &
    pid=$!
    # The browser does not always exit by itself: wait for the picture, then stop it.
    n=0
    while [ ! -s "$T/bg$k.png" ] && [ $n -lt 60 ]; do sleep 0.5; n=$((n + 1)); done
    sleep 1
    kill $pid 2>/dev/null || true
    wait $pid 2>/dev/null || true
    [ -s "$T/bg$k.png" ] || { echo "the browser did not render the background" >&2; exit 1; }
done
sips -s dpiWidth 144 -s dpiHeight 144 "$T/bg2.png" >/dev/null
tiffutil -cathidpicheck "$T/bg1.png" "$T/bg2.png" -out background.tiff >/dev/null 2>&1

rm -rf "$T"
echo "wrote packaging/macos/dmg/background.tiff"
