# Redeye on Linux

Version 1 targets Wayland compositors that speak the wlroots protocols (Hyprland, Sway and
relatives): `wlr-screencopy` for capture, `wlr-layer-shell` for the overlay and
`wlr-data-control` for the clipboard. GNOME and KDE do not offer these to ordinary apps and are
not supported yet. X11 is not supported.

## Build

```
curl -fsSL https://blood-lang.org/install.sh | sh     # Blood, into ~/.blood
./scripts/build-linux.sh                              # builds ./redeye
```

Needs a C compiler (clang) and the development files for `wayland-client`, `wayland-cursor`,
`xkbcommon`, `cairo`, `pango` and `libsystemd` (for D-Bus: the tray item, notifications and the
folder picker). On Arch: `pacman -S wayland libxkbcommon cairo pango systemd-libs clang`.
The include paths in `package.blood` are the Arch ones; other distributions may need the paths
from `pkg-config --cflags pangocairo` there.

## What works

| | |
|---|---|
| `redeye area` | Freeze the screen under the pointer; drag an area, click a window (Hyprland only), Space for the whole screen, Esc or a right click to cancel |
| `redeye capture` | A display or a rectangle, in logical points |
| Clipboard | PNG, served by a small background process until something else is copied; falls back to `wl-copy` |
| `--save`, `--out` | Same as the other systems (`~/Pictures/Redeye`) |
| `redeye app` | The tray app: a tray item with a menu, Settings, the first-run walkthrough, and a corner preview after each shot (Save, Mark Up, Close, or drag it out as a file) |
| `redeye agent pick` | The request card next to the pointer while you pick, then the corner preview with only Share with Agent and Cancel |
| `redeye agent windows` | The windows on screen (Hyprland and Sway), without the apps on the never list |
| `redeye agent capture` | One window by id or app. On Hyprland the compositor hands over the window on its own (`hyprland-toplevel-export`). On Sway, and on Hyprland while the session is locked, Redeye takes the window's rectangle from the display instead, so whatever is in front of the window is in the picture |
| Never list | Windows of `agents_never` apps are blacked out of every agent capture and refused by name. App names are the window class or app id (`hyprctl clients`, `swaymsg -t get_tree`), such as `1Password` or `org.keepassxc.KeePassXC` |

Which display the pointer is on and the list of windows come from Hyprland's IPC socket. On other
compositors Redeye uses the first display and a click does not pick a window.

## The tray app

`redeye app` stays running and shows the Redeye mark in the tray. It needs a tray host that
speaks StatusNotifierItem: Omarchy's bar, waybar with its `tray` module, and most other bars.
With no tray host Redeye still runs; start `redeye app` again to open Settings.

- The menu: Capture Area or Window, Capture Whole Screen, Open Folder, Settings, Quit Redeye.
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
- Mark Up opens the shot in `satty` or `swappy` when one is installed, otherwise in the default
  image viewer.
- Messages ("640 x 400 px, copied") are low-urgency desktop notifications.
- Settings and the walkthrough are fixed-size windows with the app id `org.arenzana.redeye`;
  tiling compositors float them. Esc closes, Tab moves, Space or Enter presses.

## A key for it

Global shortcuts belong to the compositor on Wayland, so bind one to `redeye area` there. Use the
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

## Language

Redeye speaks English, Spanish (Spain), French, German and Chinese (Simplified). It follows
`language` in `config.toml` when set, else `LC_ALL`, `LC_MESSAGES` or `LANG`, else English.
`REDEYE_LANG=es|fr|de|zh|en` overrides both, which is handy for a quick look.

Everything Redeye draws is translated: the tray menu and tooltip, Settings, the welcome guide,
the corner preview, the agent request card and its confirm step, the picker hints and the
notifications. Windows size themselves from the text, so longer languages are not clipped.

Chinese needs a CJK font that fontconfig can find (for example `noto-fonts-cjk` on Arch);
pango falls back to it by itself. Without one the text shows as empty boxes.

The text lives in one table, `scripts/strings.py`, which writes `platform/common/strings.c`.
