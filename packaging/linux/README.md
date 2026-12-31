# Redeye on Linux

Redeye runs on Wayland: on compositors that speak the wlroots protocols (Hyprland, Sway and
relatives), and on GNOME and KDE Plasma. X11 is not supported.

## GNOME and KDE Plasma

These do not offer the wlroots capture protocol, so Redeye asks the desktop for the picture through
`xdg-desktop-portal`. The desktop asks you once whether Redeye may take screenshots. For that,
`org.arenzana.redeye.desktop` has to be installed (every package and `install.sh` do it).

| | GNOME | KDE Plasma |
|---|---|---|
| Area and whole screen | yes | yes |
| Click a window | with the extension | yes |
| Shortcut | Set Shortcut in Settings (Super+Shift+S suggested) | Set Shortcut in Settings (Ctrl+Alt+S suggested; Spectacle has Meta+Shift+S) |
| Previews | bottom left with the extension, else where GNOME puts them | bottom left |
| Scrolling capture | with the extension and `libpipewire`; GNOME asks once which screen to share | yes, needs `libpipewire`; KDE asks once which screen to share |
| Agent requests | with the extension; without it refused while `agents_never` has any app on it, which it has by default: that app could not be kept out of the picture | yes; one window is taken from the screen, with whatever is in front of it |
| Tray item | needs an extension such as AppIndicator; without one, open Redeye again for Settings | yes |

GNOME tells no app which windows are open and lets none place its own, so Redeye brings a small GNOME
Shell extension that does both, for Redeye only. It is off until you turn on "Use Redeye's GNOME
extension" in Settings; after that, log out and back in if Settings says so. What it hands out, who gets
it and what it cannot promise: [docs/GNOME-EXTENSION.md](../../docs/GNOME-EXTENSION.md).

If you said no and changed your mind, the desktop's privacy settings have the switch. Tested on GNOME
46, 48, 49, 50 and 51 (without a real display; 50 also in a virtual machine) and Plasma 6.8.4 (in a
virtual machine).

## Build

```
curl -fsSL https://blood-lang.org/install.sh | sh     # Blood, into ~/.blood
./scripts/build-linux.sh                              # builds ./redeye
```

Needs a C compiler (clang) and the development files for `wayland-client`, `wayland-cursor`,
`xkbcommon`, `cairo`, `pango`, `libsystemd` (for D-Bus: the tray item, notifications and the
folder picker) and `libpipewire` (its headers only; the library is loaded when it is needed).
On Arch: `pacman -S wayland libxkbcommon cairo pango systemd-libs libpipewire clang`.
The include paths in `package.blood` are the Arch ones; other distributions may need the paths
from `pkg-config --cflags pangocairo` there.

## What works

| | |
|---|---|
| `redeye area` | Freeze the screen under the pointer; drag an area, click a window (on GNOME with the extension), Space for the whole screen, Esc or a right click to cancel |
| `redeye capture` | A display or a rectangle, in logical points |
| Clipboard | PNG, served by a small background process until something else is copied; falls back to `wl-copy` |
| `--save`, `--out` | Same as the other systems (`~/Pictures/Redeye`) |
| `redeye app` | The tray app: a tray item with a menu, Settings, the first-run walkthrough, and a corner preview after each shot (Save, Mark Up, Close, or drag it out as a file) |
| `redeye agent pick` | The request card next to the pointer while you pick, then the corner preview with only Share with Agent and Cancel |
| `redeye agent windows` | The windows on screen (on GNOME with the extension), without the apps on the never list |
| `redeye agent capture` | One window by id or app. On Hyprland the compositor hands over the window on its own (`hyprland-toplevel-export`). On Sway and KDE, and on Hyprland while the session is locked, Redeye takes the window's rectangle from the display instead, so whatever is in front of the window is in the picture |
| Never list | Windows of `agents_never` apps are blacked out of every agent capture and refused by name. An app goes by the name of its launcher entry, as people know it: `1Password` for the app id `1password`, `KeePassXC` for `org.keepassxc.KeePassXC`. An app with no launcher entry goes by its app id or window class. `redeye agent windows` shows the names |
| Locked screen | While the session is locked (Hyprland says so; elsewhere swaylock, hyprlock, gtklock or waylock running on the display), every `redeye agent` command answers `session_locked` with exit code 1 and gets nothing |

Which display the pointer is on and the list of windows come from Hyprland's or Sway's socket, or from
KWin, and on GNOME from Redeye's extension. Without it, the display there is the one GNOME puts a new
window on.

## The tray app

`redeye app` stays running and shows the Redeye mark in the tray. It needs a tray host that
speaks StatusNotifierItem: Omarchy's bar, waybar with its `tray` module, and most other bars.
With no tray host Redeye still runs; start `redeye app` again to open Settings.

- The menu: Capture Area or Window, Capture Whole Screen, Open Folder, Settings, Check for
  Updates, Quit Redeye.
- One Redeye per session. Starting it a second time opens Settings in the one already running.
- A key bound to `redeye area` or `redeye capture` (no other arguments) hands the capture to the
  running app, so your settings apply and the corner preview shows. With no app running, the
  same commands work on their own. `REDEYE_STANDALONE=1` forces that.
- "Start Redeye at login" writes `~/.config/autostart/redeye.desktop` (an XDG autostart entry,
  which uwsm, systemd-managed sessions and most desktops run). On a bare Hyprland or Sway
  without XDG autostart, start it from the compositor config instead:
  `exec-once = env REDEYE_LOGIN=1 /usr/bin/redeye app` (Hyprland classic),
  `o.launch_on_start("env REDEYE_LOGIN=1 /usr/bin/redeye app")` (Omarchy, `autostart.lua`),
  `exec env REDEYE_LOGIN=1 /usr/bin/redeye app` (Sway). `REDEYE_LOGIN=1` keeps Settings from
  opening at login when the tray item is hidden.
- "Choose…" asks the desktop portal for a folder (`xdg-desktop-portal`), and falls back to
  `zenity` or `kdialog`.
- Mark Up opens Redeye's own editor.
- Messages ("640 x 400 px, copied") are low-urgency desktop notifications.
- Settings and the walkthrough are fixed-size windows with the app id `org.arenzana.redeye`;
  tiling compositors float them. Esc closes, Tab moves, Space or Enter presses.

## A key for it

On GNOME and KDE, Set Shortcut in Settings opens the desktop's own dialog. Elsewhere on Wayland
global shortcuts belong to the compositor, so bind one to `redeye area` there. Use the
full path to the binary. Settings shows the exact line for your compositor, with a Copy button.

Omarchy (`~/.config/hypr/bindings.lua`):

```lua
o.bind("SUPER + SHIFT + 2", "Redeye capture", "/usr/bin/redeye area")
```

Hyprland with the classic config format:

```
bind = SUPER SHIFT, 2, exec, /usr/bin/redeye area
```

Sway:

```
bindsym $mod+Shift+2 exec /usr/bin/redeye area
```

`REDEYE_DEBUG=1` prints the input and surface events the overlay receives, which helps when a key
or a click seems to be ignored.

## Packages

`scripts/package-linux.sh` builds three files into `dist/linux` for this machine's architecture
and prints the `update.toml` lines for the tarball. The AUR recipe repackages the tarball.

| Form | File | Size (1.0.0, x86_64) | Installs | Updates |
|---|---|---|---|---|
| Tarball | `redeye-1.0.0-linux-x86_64.tar.gz` | 910 KB | per user with `./install.sh`: `~/.local/bin/redeye`, launcher entry, icon; `./uninstall.sh` removes them | by itself |
| AUR | `aur/redeye-bin/PKGBUILD` | 436 KB built | `/usr/bin/redeye` and the same extras | the AUR helper |
| `.deb` | `redeye_1.0.0-1_amd64.deb` | 852 KB | the same under `/usr` | install a newer `.deb` |
| `.rpm` | `redeye-1.0.0-1.x86_64.rpm` | 959 KB | the same under `/usr` | install a newer `.rpm` |

```
scripts/package-linux.sh            # tarball, .deb and .rpm
scripts/package-linux.sh tarball    # only the tarball (needs no nfpm)
scripts/package-linux.sh aur        # all, then pkgver and checksum into aur/redeye-bin
```

The `.deb` and `.rpm` need [nfpm](https://nfpm.goreleaser.com) on `PATH`, in `~/.local/bin` or
`~/go/bin`, or named by `NFPM=`; the 256 px icon needs `rsvg-convert`. The AUR checksum belongs
to one tarball: run the `aur` form on the very file that is uploaded to the release.

What each asks for (from what the binary links, `readelf -d`):

| | Needs | Optional |
|---|---|---|
| Arch | `glibc wayland libxkbcommon cairo pango glib2 systemd-libs` | `xdg-desktop-portal libpipewire zenity wl-clipboard noto-fonts-cjk tesseract` |
| Debian, Ubuntu | `libc6 (>= 2.38) libwayland-client0 libwayland-cursor0 libxkbcommon0 libcairo2 libpango-1.0-0 libpangocairo-1.0-0 libglib2.0-0 libsystemd0` | recommends `xdg-desktop-portal`; suggests `libpipewire-0.3-0`, `zenity`, `wl-clipboard`, `tesseract-ocr`, `fonts-noto-cjk` |
| Fedora, openSUSE | the libraries themselves (`libwayland-client.so.0()(64bit)` and so on, plus `GLIBC_2.38`), because the two name their packages differently | recommends `xdg-desktop-portal`; suggests `libpipewire`, `zenity`, `wl-clipboard`, `tesseract` |
| Tarball | the same libraries, already on a Wayland desktop; `libcurl` and `tar` for updating itself | |

Built on current Arch the binary needs glibc 2.38: Debian 13, Ubuntu 24.04, Fedora 40 and newer.
Debian 12 is too old for that build.

Only the tarball copy updates itself (see [docs/UPDATES.md](../../docs/UPDATES.md)). A copy
under `/usr` answers Check for Updates with "This copy does not update itself" and has no
"Update automatically" checkbox.

## Language

Redeye speaks English, Spanish (Spain), French, German and Chinese (Simplified). It follows
`LC_ALL`, `LC_MESSAGES` or `LANG`, else English. There is no setting to pick one.
`REDEYE_LANG=es|fr|de|zh|en` overrides both, which is handy for a quick look.

Everything Redeye draws is translated: the tray menu and tooltip, Settings, the welcome guide,
the corner preview, the agent request card and its confirm step, the picker hints and the
notifications. Windows size themselves from the text, so longer languages are not clipped.

Chinese needs a CJK font that fontconfig can find (for example `noto-fonts-cjk` on Arch);
pango falls back to it by itself. Without one the text shows as empty boxes.

The text lives in one table, `scripts/strings.py`, which writes `platform/common/strings.c`.
