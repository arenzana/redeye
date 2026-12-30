#!/bin/sh
# Builds dist/Redeye-<version>-macos-arm64.dmg: the app plus a link to Applications.
# Signing follows scripts/bundle-macos.sh (REDEYE_SIGN_ID, REDEYE_BUNDLE_ID); the disk image is
# signed with the same identity. With notarization settings (below) Apple notarizes it and the
# ticket is stapled, which other Macs need to open it without a warning.
set -eu
cd "$(dirname "$0")/.."
./scripts/bundle-macos.sh
VERSION=$(sed -n 's/.*version: "\(.*\)".*/\1/p' package.blood | head -1)
DMG="dist/Redeye-$VERSION-macos-arm64.dmg"
STAGE=$(mktemp -d)
cp -R dist/Redeye.app "$STAGE/Redeye.app"
ln -s /Applications "$STAGE/Applications"
rm -f "$DMG"
hdiutil create -quiet -volname "Redeye $VERSION" -srcfolder "$STAGE" -fs HFS+ -format UDZO "$DMG"
rm -rf "$STAGE"

ID="${REDEYE_SIGN_ID:--}"
if [ "$ID" != "-" ]; then
    codesign --force --timestamp --sign "$ID" "$DMG"
fi
# Notarization: either a saved notarytool profile, or an App Store Connect API key
# (REDEYE_NOTARY_KEY = path to the .p8, REDEYE_NOTARY_KEY_ID, REDEYE_NOTARY_ISSUER).
if [ -n "${REDEYE_NOTARY_PROFILE:-}" ]; then
    xcrun notarytool submit "$DMG" --keychain-profile "$REDEYE_NOTARY_PROFILE" --wait
    xcrun stapler staple "$DMG"
elif [ -n "${REDEYE_NOTARY_KEY:-}" ]; then
    xcrun notarytool submit "$DMG" --key "$REDEYE_NOTARY_KEY" --key-id "$REDEYE_NOTARY_KEY_ID" \
        --issuer "$REDEYE_NOTARY_ISSUER" --wait
    xcrun stapler staple "$DMG"
fi
echo "built $DMG"
