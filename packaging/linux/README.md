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
`xkbcommon`, `cairo` and `pango`. On Arch: `pacman -S wayland libxkbcommon cairo pango clang`.
The include paths in `package.blood` are the Arch ones; other distributions may need the paths
from `pkg-config --cflags pangocairo` there.

## What works

| | |
|---|---|
| `redeye area` | Freeze the screen under the pointer; drag an area, click a window (Hyprland only), Space for the whole screen, Esc or a right click to cancel |
| `redeye capture` | A display or a rectangle, in logical points |
| Clipboard | PNG, served by a small background process until something else is copied; falls back to `wl-copy` |
| `--save`, `--out` | Same as the other systems (`~/Pictures/Redeye`) |
| `redeye app` | Not yet: there is no tray item or settings window on Linux. It exits with code 1 |

Which display the pointer is on and the list of windows come from Hyprland's IPC socket. On other
compositors Redeye uses the first display and a click does not pick a window.

## A key for it

Global shortcuts belong to the compositor on Wayland, so bind one to `redeye area` there. Use the
full path to the binary.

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
