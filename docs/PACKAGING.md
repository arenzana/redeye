# Packaging

Packaging decides whether Redeye works at all: on macOS the permission to record the screen is tied
to how the app is signed, on Windows an unsigned installer is blocked, and on Linux a sandboxed
package cannot reach the capture protocols. So the rules here are fixed early.

Nothing below is automated yet except the macOS bundle script. This is the plan the code is
written against.

## Fixed facts

| | Value | Why it must not change |
|---|---|---|
| Name | Redeye, binary `redeye` | Package names and launcher packs point at it |
| macOS bundle identifier and signer | yours, kept the same between your builds | macOS keys the screen recording grant to both |
| Install paths | see the table below | Switchblade packs need absolute paths |
| Version | `version` in `package.blood` | One source for every package |

| System | Install path | Command on PATH |
|---|---|---|
| macOS | `/Applications/Redeye.app` | `redeye`, linked by the Homebrew cask |
| Windows | `%LocalAppData%\Programs\Redeye\redeye.exe` | added by the installer |
| Linux | `/usr/bin/redeye` | same file |

## macOS

The downloads are signed with a Developer ID and notarized. A build of your own you sign yourself.

- **Shape:** `Redeye.app` holds the app, and the `redeye` command zipped in its resources. The app puts
  the command at `~/.local/bin/redeye` and keeps it up to date; a `redeye` there that it did not install
  is left alone. [Why they are apart](AI.md#limits-to-be-honest-about).
  `LSUIElement` keeps it out of the Dock. macOS 15.2 or later, Apple Silicon.
- **Build:** `./scripts/bundle-macos.sh` makes `dist/Redeye.app`. Set `REDEYE_SIGN_ID` to one of
  your signing identities (`security find-identity -v -p codesigning` lists them) and
  `REDEYE_BUNDLE_ID` to an identifier of your own. `REDEYE_TEST_BUILD=1` makes one for tests, which
  listens to the `REDEYE_*` test variables; it must never be published.
- **Why sign at all:** macOS ties the screen recording grant to the bundle identifier and the
  signature. Without `REDEYE_SIGN_ID` the bundle is ad-hoc signed, gets a new identity on every
  build, and macOS asks for screen recording again each time. A free Apple Development certificate
  is enough for your own machine.
- **Without a bundle:** run `./redeye` from a terminal and the terminal's grant applies.
- **Trap:** recent macOS does not list plain executables in the Screen Recording settings pane.
  For anything launched outside a terminal, use the bundle.
- **Disk image:** `./scripts/dmg-macos.sh` makes `dist/Redeye-<version>-macos-arm64.dmg` (the app
  and a link to Applications), signed with the same identity.
- **The author's builds** are signed with a Developer ID certificate and notarized by Apple, so
  they open on any Mac without a warning. `scripts/dmg-macos.sh` notarizes and staples when given
  a notarytool profile (`REDEYE_NOTARY_PROFILE`) or an App Store Connect API key
  (`REDEYE_NOTARY_KEY`, `REDEYE_NOTARY_KEY_ID`, `REDEYE_NOTARY_ISSUER`). It takes a few minutes.
- **Later:** a Homebrew cask. The names `redeye` are free in Homebrew's formula and cask lists
  (checked 30 Dec 2026).

## Windows

**Open (30 Dec 2026): how Windows builds get signed.** Azure Artifact Signing was the plan and is
not available to the author as things stand. Until that is settled, Windows builds are unsigned.

- **Shape:** one `redeye.exe` with an application manifest declaring per-monitor DPI awareness
  (version 2), or selections land in the wrong place on mixed-DPI setups.
- **Installer:** `install.cmd` / `install.ps1` in the release zip. Per user, to
  `%LocalAppData%\Programs\Redeye`: both programs, PATH, a Start menu shortcut and an Installed
  apps entry with uninstall. No administrator prompt, at install or at any update. A single setup
  program and a `redeye://` link are not built.
- **Signing options:**

| Option | Cost and effort | Result |
|---|---|---|
| Unsigned | None | SmartScreen warns on download ("More info", "Run anyway"). Fine for building it yourself, poor for others. |
| OV certificate from a certificate authority | Yearly fee, identity check, key on a hardware token or cloud HSM | Signed; SmartScreen reputation builds with downloads. |
| A signing service for open-source projects (for example SignPath Foundation) | Free if the project is accepted | Signed under the service's certificate. Not checked whether Redeye would qualify. |
| Azure Artifact Signing | Needs an Azure subscription | Not available now. |

- **Delivery:** GitHub Releases, then a winget manifest once releases are regular and signed.
- **Trap:** Windows 11 gives Print Screen to Snipping Tool. Taking it over means changing
  `PrintScreenKeyForSnippingEnabled`; the installer must ask, not assume.
- **Risk:** Blood on Windows is experimental. The Windows build is the first thing to prove.

## Linux

- **Shape:** one `redeye` binary, dynamically linked to the system's Wayland, cairo, pango, glib
  and systemd libraries (needs glibc 2.38 or newer when built on current Arch), plus a launcher
  entry (`org.arenzana.redeye.desktop`) and an icon.
- **Four forms**, all made by `scripts/package-linux.sh` into `dist/linux` (details and
  dependency lists in [packaging/linux/README.md](../packaging/linux/README.md)):

  | Form | File | Installs to | Updates by |
  |---|---|---|---|
  | Tarball | `redeye-<version>-linux-<arch>.tar.gz` with `install.sh` | `~/.local`, no root | itself |
  | AUR | `packaging/linux/aur/redeye-bin` (repackages the tarball) | `/usr` | `yay -Syu` or the like |
  | Debian, Ubuntu | `redeye_<version>-1_<arch>.deb` | `/usr` | a new `.deb` (no apt repository yet) |
  | Fedora, openSUSE | `redeye-<version>-1.<arch>.rpm` | `/usr` | a new `.rpm` (no repository yet) |

  The `.deb` and `.rpm` come from one description, `packaging/linux/nfpm.yaml`
  ([nfpm](https://nfpm.goreleaser.com), a single Go binary). Neither `redeye` nor `redeye-bin`
  exists in the AUR (checked 30 Dec 2026); nothing has been pushed there.
- **No Flatpak or Snap.** The sandbox blocks the capture protocols and the compositor's socket,
  leaving only the portal picker, which is not the product.
- **Depends on:** `wayland`, `libxkbcommon`, `cairo`, `pango`, `glib2`, `systemd-libs`, `glibc`
  (Arch names). Optional: `xdg-desktop-portal` with the desktop's backend (needed on
  GNOME and KDE, elsewhere for the folder picker), `libpipewire` (scrolling capture on KDE and GNOME), `zenity`,
  `wl-clipboard`, a CJK font, and `tesseract` with a language pack for text capture
  once that is built.
- **Shortcut:** on Hyprland and Sway the package documents one line of compositor config
  (`redeye area`); elsewhere the GlobalShortcuts portal.

## Updates

Redeye updates itself where it installed itself, and defers to the package manager where one
installed it. The full design is in [UPDATES.md](UPDATES.md).

## Releases

1. Bump `version` in `package.blood`, tag `vX.Y.Z`.
2. CI builds on a macOS, a Windows and a Linux runner, runs `blood test` on each.
3. Sign where a signing identity exists (see macOS and Windows above), write `SHA256SUMS.txt`.
4. Sign the update manifest and publish it with every file in one GitHub Release, then update the
   cask, the AUR package and winget.

Pin the Blood version in CI. Blood has no compatibility promise before 1.0, so an unpinned build
will break on someone else's schedule.

## The name elsewhere

Checked 30 Dec 2026. "Redeye" is free where Redeye ships and taken where it does not:

- Free: Homebrew formula and cask, AUR (`redeye`, `redeye-bin`).
- Taken, not needed: npm, PyPI and crates.io packages named `redeye`; the GitHub account `redeye`
  (the repository lives under the author's account); `redeye.app` and `redeye.dev`.
- Looked free in a registry lookup, not confirmed with a registrar: `redeye.sh`, `redeye.tools`.
- Existing software with the name: [cisagov/RedEye](https://github.com/cisagov/RedEye), a security
  analysis tool, and smaller unrelated projects. None is a screenshot app. Trademarks not searched.

## The macOS installer window

`scripts/dmg-macos.sh` lays the disk image out with [dmgbuild](https://dmgbuild.readthedocs.io) (installed into `~/Library/Caches/redeye-dmgbuild` on first use; no Finder window opens while building): a background picture, the app and the Applications link on two tiles, no toolbar. The picture is `packaging/macos/dmg/background.html`, rendered to `background.tiff` by `scripts/dmg-background.sh`. Finder draws the icon labels itself, black in light mode and white in dark mode, so the tiles are a mid gray both can be read on.

## Windows: two programs

`scripts/build-windows.sh` builds `redeye.exe` (console: terminals, scripts, agents) and `RedeyeApp.exe` (windowed: Start, Explorer, sign-in; no console window) from the same source.
