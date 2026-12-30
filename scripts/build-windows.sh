#!/bin/sh
# Cross-builds dist/windows/redeye.exe (Windows 11 x64) on a Mac.
#
# Needs, once:
#   brew install llvm lld
#   cargo install xwin --locked
#   xwin --accept-license --arch x86_64 --cache-dir ~/Library/Caches/redeye-xwin/cache \
#        splat --output ~/Library/Caches/redeye-xwin/sdk
# (xwin downloads Microsoft's Windows SDK and C runtime; --accept-license accepts their terms.)
#
# REDEYE_XWIN, REDEYE_LLVM and REDEYE_LLD override the three locations.
set -eu
cd "$(dirname "$0")/.."
X="${REDEYE_XWIN:-$HOME/Library/Caches/redeye-xwin/sdk}"
[ -d "$X/sdk/include/um" ] || { echo "build-windows.sh: no Windows SDK at $X (see the top of this script)" >&2; exit 1; }
mkdir -p dist/windows
BLOOD_CC="$PWD/packaging/windows/clang" blood build --target windows-x64 -o dist/windows/redeye.exe
echo "built dist/windows/redeye.exe"
