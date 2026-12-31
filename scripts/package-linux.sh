#!/bin/sh
# Packages the Linux build for this machine's architecture into dist/linux:
#
#   redeye-<version>-linux-<arch>.tar.gz   the per-user install; the only form that updates
#                                          itself, and the file a running Redeye downloads
#   redeye_<version>-1_<arch>.deb          Debian, Ubuntu
#   redeye-<version>-1.<arch>.rpm          Fedora, openSUSE
#
#   scripts/package-linux.sh            build ./redeye if missing, then all three
#   scripts/package-linux.sh tarball    only the tarball
#   scripts/package-linux.sh aur        all three, then write this version and the tarball's
#                                       checksum into packaging/linux/aur/redeye-bin
#                                       (PKGBUILD and .SRCINFO; x86_64, needs makepkg)
#
# The .deb and .rpm need nfpm (one Go binary, https://nfpm.goreleaser.com): on PATH, in
# ~/.local/bin or ~/go/bin, or named by NFPM. The 256 px icon needs rsvg-convert (librsvg).
# Ends by printing the update.toml lines for the tarball; pass the address the file will have
# as REDEYE_TARBALL_URL to override the GitHub Releases one.
set -eu
cd "$(dirname "$0")/.."
WHAT=${1:-all}
[ -x ./redeye ] || ./scripts/build-linux.sh
python3 scripts/gnome-extension.py --check
# Not through a pipe: a command that fails in one goes unnoticed.
SAID=$(./redeye version)
VERSION=${SAID#redeye }
echo "$VERSION" | grep -Eqx '[0-9]+\.[0-9]+\.[0-9]+' || { echo "package-linux.sh: ./redeye says no version: $SAID" >&2; exit 1; }
MACHINE=$(uname -m)
case "$MACHINE" in
    x86_64) DEB_ARCH=amd64 ;;
    aarch64|arm64) MACHINE=aarch64; DEB_ARCH=arm64 ;;
    *) echo "package-linux.sh: unsupported architecture $MACHINE" >&2; exit 1 ;;
esac
if [ "$WHAT" = "aur" ]; then
    [ "$MACHINE" = x86_64 ] || { echo "package-linux.sh: the AUR recipe is for x86_64 only" >&2; exit 1; }
    command -v makepkg >/dev/null 2>&1 || { echo "package-linux.sh: aur needs makepkg, for .SRCINFO" >&2; exit 1; }
fi
OUT=dist/linux
NAME=redeye-$VERSION-linux-$MACHINE
STAGE=$OUT/$NAME
rm -rf "$STAGE"
mkdir -p "$STAGE"
cp redeye LICENSE "$STAGE/"
strip --strip-unneeded "$STAGE/redeye" 2>/dev/null || true
cp packaging/linux/org.arenzana.redeye.desktop packaging/linux/install.sh packaging/linux/uninstall.sh "$STAGE/"
cp packaging/linux/TARBALL-README.md "$STAGE/README.md"
cp assets/icon.svg "$STAGE/redeye.svg"
rsvg-convert -w 256 -h 256 assets/icon.svg -o "$STAGE/redeye.png"
# The GNOME extension as a package installs it, beside /usr/bin/redeye. install.sh leaves it alone: a
# copy in the home folder writes its own when the person turns it on.
mkdir "$STAGE/gnome-extension"
cp packaging/gnome/extension.js "$STAGE/gnome-extension/"
sed "s/@VERSION@/$VERSION/" packaging/gnome/metadata.json > "$STAGE/gnome-extension/metadata.json"
echo /usr/bin/redeye > "$STAGE/gnome-extension/program"
chmod 644 "$STAGE/gnome-extension/"*
chmod 755 "$STAGE/redeye" "$STAGE/install.sh" "$STAGE/uninstall.sh"

TARBALL=$OUT/$NAME.tar.gz
rm -f "$TARBALL"
# Same bytes for the same input: fixed order, owner and times.
tar --sort=name --owner=0 --group=0 --numeric-owner --mtime="@${SOURCE_DATE_EPOCH:-$(date +%s)}" \
    -C "$OUT" -czf "$TARBALL" "$NAME"
echo "built $TARBALL"

if [ "$WHAT" != "tarball" ]; then
    NFPM=${NFPM:-}
    for c in nfpm "$HOME/.local/bin/nfpm" "$HOME/go/bin/nfpm"; do
        [ -n "$NFPM" ] && break
        command -v "$c" >/dev/null 2>&1 && NFPM=$c
    done
    if [ -z "$NFPM" ]; then
        echo "package-linux.sh: nfpm not found; only the tarball was built (go install github.com/goreleaser/nfpm/v2/cmd/nfpm@latest)" >&2
    else
        rm -rf "$OUT"/redeye_*.deb "$OUT"/redeye-*.rpm "$OUT/stage"
        cp -R "$STAGE" "$OUT/stage"   # the fixed place nfpm.yaml reads from
        VERSION=$VERSION ARCH=$DEB_ARCH "$NFPM" package -f packaging/linux/nfpm.yaml -p deb -t "$OUT/"
        VERSION=$VERSION ARCH=$DEB_ARCH "$NFPM" package -f packaging/linux/nfpm.yaml -p rpm -t "$OUT/"
        rm -rf "$OUT/stage"
    fi
fi
rm -rf "$STAGE"

SUM=$(sha256sum "$TARBALL")
SUM=${SUM%% *}
echo "$SUM" | grep -Eqx '[0-9a-f]{64}' || { echo "package-linux.sh: no checksum for $TARBALL" >&2; exit 1; }
if [ "$WHAT" = "aur" ]; then
    AUR=packaging/linux/aur/redeye-bin
    sed -i "s/^pkgver=.*/pkgver=$VERSION/; s/^pkgrel=.*/pkgrel=1/; s/^sha256sums_$MACHINE=.*/sha256sums_$MACHINE=('$SUM')/" "$AUR/PKGBUILD"
    (cd "$AUR" && makepkg --printsrcinfo > .SRCINFO.new && mv .SRCINFO.new .SRCINFO) || { rm -f "$AUR/.SRCINFO.new"; exit 1; }
    echo "updated $AUR for $VERSION"
fi
PLAT=linux_$MACHINE
echo
echo "update.toml lines for this build:"
echo "version = \"$VERSION\""
echo "${PLAT}_url = \"${REDEYE_TARBALL_URL:-https://github.com/arenzana/redeye/releases/download/v$VERSION/$NAME.tar.gz}\""
echo "${PLAT}_sha256 = \"$SUM\""
