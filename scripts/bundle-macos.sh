#!/bin/sh
# Builds dist/Redeye.app, signed by you. macOS ties the screen recording grant to the bundle
# identifier and the signature, so keep both the same between your builds:
#   REDEYE_SIGN_ID    one of your identities (security find-identity -v -p codesigning)
#   REDEYE_BUNDLE_ID  an identifier of your own (default: org.arenzana.redeye)
# Without REDEYE_SIGN_ID the bundle is ad-hoc signed and loses its grant on every rebuild.
set -eu
cd "$(dirname "$0")/.."
PATH="$HOME/.blood/bin:$PATH"
VERSION=$(sed -n 's/.*version: "\(.*\)".*/\1/p' package.blood | head -1)
APP=dist/Redeye.app

blood build
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS"
cp redeye "$APP/Contents/MacOS/redeye"
mkdir -p "$APP/Contents/Resources"
cp packaging/macos/Redeye.icns "$APP/Contents/Resources/Redeye.icns"
sed -e "s/@VERSION@/$VERSION/g" -e "s/@BUNDLE_ID@/${REDEYE_BUNDLE_ID:-org.arenzana.redeye}/g" packaging/macos/Info.plist > "$APP/Contents/Info.plist"

ID="${REDEYE_SIGN_ID:--}"
if [ "$ID" = "-" ]; then
    codesign --force --sign - "$APP"
else
    codesign --force --options runtime --timestamp --sign "$ID" "$APP"
fi
codesign --verify --strict "$APP"
echo "built $APP ($VERSION), signed with: $ID"
