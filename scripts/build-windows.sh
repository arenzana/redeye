#!/bin/sh
# Cross-builds dist/windows/redeye.exe and dist/windows/RedeyeApp.exe (Windows 11 x64) on a Mac.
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
# Two programs from the same source:
#   redeye.exe     the command line (a console program), for terminals, scripts and agents
#   RedeyeApp.exe  the same, linked for the Windows subsystem: the one to open from Explorer, pin
#                  to Start or run at sign-in, because it shows no console window
BLOOD_CC="$PWD/packaging/windows/clang" blood build --target windows-x64 -o dist/windows/redeye.exe
REDEYE_WIN_GUI=1 BLOOD_CC="$PWD/packaging/windows/clang" blood build --target windows-x64 -o dist/windows/RedeyeApp.exe
echo "built dist/windows/redeye.exe and dist/windows/RedeyeApp.exe"
