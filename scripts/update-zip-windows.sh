#!/bin/sh
# Makes the Windows download, which is also the file a running Redeye fetches to update itself:
# a zip with redeye.exe, RedeyeApp.exe and the installer script at the top, plus the manifest
# lines that describe it. (The updater takes the two programs and ignores the rest.)
#
#   scripts/build-windows.sh && scripts/update-zip-windows.sh [https://address/the/zip/will/have]
#
# Windows builds are not code signed yet, so the SHA-256 printed here, published in update.toml
# on the release, is what an installed copy checks before replacing itself.
set -eu
cd "$(dirname "$0")/.."
VERSION=$(sed -n 's/.*version: "\(.*\)".*/\1/p' package.blood | head -1)
echo "$VERSION" | grep -Eqx '[0-9]+\.[0-9]+\.[0-9]+' || { echo "update-zip-windows.sh: no version in package.blood" >&2; exit 1; }
ZIP="dist/Redeye-$VERSION-windows-x64.zip"
[ -f dist/windows/redeye.exe ] && [ -f dist/windows/RedeyeApp.exe ] || { echo "update-zip-windows.sh: run scripts/build-windows.sh first" >&2; exit 1; }
rm -f "$ZIP"
set -- "${1:-https://github.com/arenzana/redeye/releases/download/v$VERSION/$(basename "$ZIP")}"
files="dist/windows/redeye.exe dist/windows/RedeyeApp.exe"
files="$files packaging/windows/install.ps1 packaging/windows/install.cmd"
# shellcheck disable=SC2086
zip -j -q -X "$ZIP" $files
SUM=$(shasum -a 256 "$ZIP")   # not through a pipe: a failure would go unnoticed
SUM=${SUM%% *}
echo "$SUM" | grep -Eqx '[0-9a-f]{64}' || { echo "update-zip-windows.sh: no checksum for $ZIP" >&2; exit 1; }
echo "built $ZIP"
echo "version = \"$VERSION\""
echo "windows_x86_64_url = \"$1\""
echo "windows_x86_64_sha256 = \"$SUM\""
