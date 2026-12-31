#!/bin/sh
# Makes the file a running Redeye downloads to update itself: dist/Redeye.app, notarized,
# stapled and zipped, plus the two manifest lines that describe it.
#
#   REDEYE_NOTARY_KEY=AuthKey.p8 REDEYE_NOTARY_KEY_ID=... REDEYE_NOTARY_ISSUER=... \
#       scripts/update-zip-macos.sh [https://address/the/zip/will/have]
#
# Run scripts/bundle-macos.sh with REDEYE_SIGN_ID first: an update is only accepted when it is
# signed by the same team as the copy that installs it, and notarized.
set -eu
cd "$(dirname "$0")/.."
[ -z "${REDEYE_TEST_BUILD:-}" ] || { echo "$0: not with a test build" >&2; exit 1; }
APP=dist/Redeye.app
VERSION=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$APP/Contents/Info.plist")
ARCH=$(uname -m)
ZIP="dist/Redeye-$VERSION-macos-$ARCH.zip"
rm -f "$ZIP"
ditto -c -k --keepParent "$APP" "$ZIP"
if [ -n "${REDEYE_NOTARY_PROFILE:-}" ]; then
    xcrun notarytool submit "$ZIP" --keychain-profile "$REDEYE_NOTARY_PROFILE" --wait
else
    xcrun notarytool submit "$ZIP" --key "$REDEYE_NOTARY_KEY" --key-id "$REDEYE_NOTARY_KEY_ID" \
        --issuer "$REDEYE_NOTARY_ISSUER" --wait
fi
# The ticket goes on the app itself, then the zip is made again with the stapled app inside.
xcrun stapler staple "$APP"
rm -f "$ZIP"
ditto -c -k --keepParent "$APP" "$ZIP"
SUM=$(shasum -a 256 "$ZIP")   # not through a pipe: a failure would go unnoticed
SUM=${SUM%% *}
echo "$SUM" | grep -Eqx '[0-9a-f]{64}' || { echo "update-zip-macos.sh: no checksum for $ZIP" >&2; exit 1; }
PLAT="mac_$ARCH"
echo "built $ZIP"
echo "version = \"$VERSION\""
echo "${PLAT}_url = \"${1:-https://github.com/arenzana/redeye/releases/download/v$VERSION/$(basename "$ZIP")}\""
echo "${PLAT}_sha256 = \"$SUM\""
