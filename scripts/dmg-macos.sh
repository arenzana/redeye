#!/bin/sh
# Builds dist/Redeye-<version>-macos-arm64.dmg: the app plus a link to Applications, in a
# designed window (packaging/macos/dmg; rebuild the picture with scripts/dmg-background.sh).
# Signing follows scripts/bundle-macos.sh (REDEYE_SIGN_ID, REDEYE_BUNDLE_ID); the disk image is
# signed with the same identity. With notarization settings (below) Apple notarizes it and the
# ticket is stapled, which other Macs need to open it without a warning.
set -eu
cd "$(dirname "$0")/.."
[ -z "${REDEYE_TEST_BUILD:-}" ] || { echo "$0: not with a test build" >&2; exit 1; }
./scripts/bundle-macos.sh
VERSION=$(sed -n 's/.*version: "\(.*\)".*/\1/p' package.blood | head -1)
DMG="dist/Redeye-$VERSION-macos-arm64.dmg"
rm -f "$DMG"

# The installer window: a background picture, two icons on it, no toolbar. dmgbuild writes the
# window layout straight into the image, so no Finder window opens while building. It lives in
# its own Python environment under the user's caches. Without Python, the image is plain.
VENV="${REDEYE_DMGBUILD_VENV:-$HOME/Library/Caches/redeye-dmgbuild}"
if [ ! -x "$VENV/bin/dmgbuild" ] && command -v python3 >/dev/null 2>&1; then
    python3 -m venv "$VENV" && "$VENV/bin/pip" install --quiet dmgbuild || true
fi
if [ -x "$VENV/bin/dmgbuild" ]; then
    "$VENV/bin/dmgbuild" -s packaging/macos/dmg/settings.py \
        -D app="$PWD/dist/Redeye.app" -D background="$PWD/packaging/macos/dmg/background.tiff" \
        -D volume_name="Redeye" "Redeye" "$DMG" >/dev/null
else
    echo "dmgbuild is not available: building a plain disk image" >&2
    STAGE=$(mktemp -d)
    cp -R dist/Redeye.app "$STAGE/Redeye.app"
    ln -s /Applications "$STAGE/Applications"
    hdiutil create -quiet -volname "Redeye" -srcfolder "$STAGE" -fs HFS+ -format UDZO "$DMG"
    rm -rf "$STAGE"
fi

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
