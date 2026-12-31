#!/bin/sh
# Builds dist/Redeye.app, signed by you. macOS ties the screen recording grant to the bundle
# identifier and the signature, so keep both the same between your builds:
#   REDEYE_SIGN_ID    one of your identities (security find-identity -v -p codesigning)
#   REDEYE_BUNDLE_ID  an identifier of your own (default: org.arenzana.redeye.mac)
#   REDEYE_TEST_BUILD 1 makes a build that listens to the test variables, with ".test" after its
#                     identifier. Never publish one.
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
ID="${REDEYE_SIGN_ID:--}"
BUNDLE_ID="${REDEYE_BUNDLE_ID:-org.arenzana.redeye.mac}"
TEST=
if [ "${REDEYE_TEST_BUILD:-}" = 1 ]; then BUNDLE_ID="$BUNDLE_ID.test"; TEST="    <key>RedeyeTestBuild</key><true/>"; fi
sign() { if [ "$ID" = "-" ]; then codesign --force --sign - "$@"; else codesign --force --options runtime --timestamp --sign "$ID" "$@"; fi; }

# The command, for outside the app (platform/mac/command_mac.m). Zipped: a program inside the bundle
# would have the app's screen recording permission.
CMD=$(mktemp -d)
trap 'rm -rf "$CMD"' EXIT
cp redeye "$CMD/redeye"
sign --identifier "$BUNDLE_ID.command" "$CMD/redeye"
ditto -c -k "$CMD" "$APP/Contents/Resources/command.zip"
cp packaging/macos/Redeye.icns "$APP/Contents/Resources/Redeye.icns"
sed -e "s/@VERSION@/$VERSION/g" -e "s/@BUNDLE_ID@/$BUNDLE_ID/g" -e "s|@TEST@|$TEST|" packaging/macos/Info.plist > "$APP/Contents/Info.plist"

sign "$APP"
codesign --verify --strict "$APP"
echo "built $APP ($VERSION), signed with: $ID"
