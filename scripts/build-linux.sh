#!/bin/sh
# Builds ./redeye on Linux (Wayland). Needs Blood (https://blood-lang.org), a C compiler, and the
# development files for wayland-client, wayland-cursor, xkbcommon, cairo, pango, libsystemd and
# libpipewire (its headers only: the library is loaded at run time, for scrolling capture on KDE).
# Nothing to add for self-update: libcurl is loaded at run time, only by a copy that updates itself.
#
#   scripts/build-linux.sh              build
#   scripts/build-linux.sh --protocols  regenerate the checked-in Wayland protocol code first
#                                       (needs wayland-scanner and wayland-protocols)
set -eu
cd "$(dirname "$0")/.."
PATH="$HOME/.blood/bin:$PATH"; export PATH
P=platform/linux/protocols

if [ "${1:-}" = "--protocols" ]; then
    WP=$(pkg-config --variable=pkgdatadir wayland-protocols)
    cp "$WP/stable/xdg-shell/xdg-shell.xml" "$WP/stable/viewporter/viewporter.xml" \
       "$WP/unstable/xdg-output/xdg-output-unstable-v1.xml" \
       "$WP/unstable/xdg-decoration/xdg-decoration-unstable-v1.xml" \
       "$WP/staging/ext-image-copy-capture/ext-image-copy-capture-v1.xml" \
       "$WP/staging/ext-image-capture-source/ext-image-capture-source-v1.xml" \
       "$WP/staging/ext-foreign-toplevel-list/ext-foreign-toplevel-list-v1.xml" \
       "$WP/staging/ext-data-control/ext-data-control-v1.xml" \
       "$WP/staging/xdg-activation/xdg-activation-v1.xml" "$P/"
    for xml in "$P"/*.xml; do
        base=$(basename "$xml" .xml)
        wayland-scanner client-header "$xml" "$P/$base.h"
        wayland-scanner private-code "$xml" "$P/$base-protocol.c"
    done
fi

for pkg in wayland-client wayland-cursor xkbcommon cairo pangocairo libsystemd libpipewire-0.3; do
    pkg-config --exists "$pkg" || { echo "build-linux.sh: missing development files for $pkg" >&2; exit 1; }
done

# Blood caches compiled C by source file; a changed header or generated protocol file would be
# missed, so drop the cached C objects when anything under platform/linux is newer than the stamp.
STAMP=.blood/store/objs/.c-stamp-linux
if [ -d .blood/store/objs ]; then
    if [ ! -f "$STAMP" ] || [ -n "$(find platform/linux -type f -newer "$STAMP" -print -quit)" ]; then
        rm -f .blood/store/objs/c*.o
    fi
fi

blood build
mkdir -p .blood/store/objs && touch "$STAMP"
echo "built ./redeye"
