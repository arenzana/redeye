#!/bin/sh
# Removes what install.sh put in place. Your settings (~/.config/redeye) and screenshots stay.
#
#   ./uninstall.sh          or   PREFIX=/some/dir ./uninstall.sh
set -eu
PREFIX=${PREFIX:-$HOME/.local}
if command -v busctl >/dev/null 2>&1; then
    # Ask a running Redeye to quit (action 9).
    busctl --user call org.arenzana.Redeye /org/arenzana/Redeye org.arenzana.Redeye Do u 9 >/dev/null 2>&1 || true
fi
rm -f "$PREFIX/bin/redeye" \
      "$PREFIX/share/applications/org.arenzana.redeye.desktop" \
      "$PREFIX/share/icons/hicolor/scalable/apps/redeye.svg" \
      "$PREFIX/share/icons/hicolor/256x256/apps/redeye.png" \
      "${XDG_CONFIG_HOME:-$HOME/.config}/autostart/redeye.desktop"
command -v update-desktop-database >/dev/null 2>&1 && update-desktop-database -q "$PREFIX/share/applications" 2>/dev/null || true
echo "Removed Redeye from $PREFIX. Settings are still in ${XDG_CONFIG_HOME:-$HOME/.config}/redeye."
