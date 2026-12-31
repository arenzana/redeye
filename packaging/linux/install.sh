#!/bin/sh
# Installs Redeye for this user, without root: the program in ~/.local/bin, its launcher entry
# and icons under ~/.local/share. Run it from the unpacked folder:
#
#   ./install.sh            install (or reinstall over an older copy)
#   PREFIX=/some/dir ./install.sh   another place than ~/.local
#
# A copy installed this way updates itself (Check for Updates… in the tray menu).
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
PREFIX=${PREFIX:-$HOME/.local}
BIN=$PREFIX/bin
APPS=$PREFIX/share/applications
ICONS=$PREFIX/share/icons/hicolor

mkdir -p "$BIN" "$APPS" "$ICONS/scalable/apps" "$ICONS/256x256/apps"
# Written beside the old file and renamed over it, so a running Redeye is not disturbed.
cp "$HERE/redeye" "$BIN/.redeye.new"
chmod 755 "$BIN/.redeye.new"
mv -f "$BIN/.redeye.new" "$BIN/redeye"
cp "$HERE/redeye.svg" "$ICONS/scalable/apps/redeye.svg"
cp "$HERE/redeye.png" "$ICONS/256x256/apps/redeye.png"
# The launcher entry names the program by its full path: ~/.local/bin is not on every PATH.
# In quotes when the path has a space, which launchers would take for the end of the name.
case "$BIN" in *" "*) EXEC="\"$BIN/redeye\"" ;; *) EXEC=$BIN/redeye ;; esac
EXEC=$(printf '%s' "$EXEC" | sed 's/[\\&|]/\\&/g')
sed "s|^Exec=redeye|Exec=$EXEC|" "$HERE/org.arenzana.redeye.desktop" > "$APPS/org.arenzana.redeye.desktop"
command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database -q "$APPS" 2>/dev/null || true

echo "Installed $("$BIN/redeye" version 2>/dev/null || echo redeye) in $BIN"
case ":$PATH:" in
    *":$BIN:"*) ;;
    *) echo "Note: $BIN is not on your PATH. Use the full path $BIN/redeye in key bindings." ;;
esac
echo "Start it from your launcher, or run: $BIN/redeye app"
echo "For a capture key, bind this command in your compositor: $BIN/redeye area"
