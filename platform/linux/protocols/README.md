# Wayland protocols

The `.xml` files are protocol definitions; the `.h` and `-protocol.c` files beside them are
`wayland-scanner` output, checked in so a build needs no code generation. Regenerate with
`scripts/build-linux.sh --protocols`.

| File | Source | License |
|---|---|---|
| `wlr-layer-shell-unstable-v1.xml` | https://gitlab.freedesktop.org/wlroots/wlr-protocols (`unstable/`) | MIT-style (HPND), see the file's copyright block |
| `wlr-screencopy-unstable-v1.xml` | same | MIT, see the file |
| `wlr-data-control-unstable-v1.xml` | same | MIT-style (HPND), see the file |
| `hyprland-toplevel-export-v1.xml` | https://github.com/hyprwm/hyprland-protocols (`protocols/`) | BSD 3-Clause, see the file |
| `wlr-foreign-toplevel-management-unstable-v1.xml` | wlr-protocols (`unstable/`); here only because the Hyprland export protocol refers to its handle type | MIT-style (HPND), see the file |
| `xdg-shell.xml` | wayland-protocols (`stable/xdg-shell`) | MIT, see the file |
| `xdg-output-unstable-v1.xml` | wayland-protocols (`unstable/xdg-output`) | MIT, see the file |
| `xdg-decoration-unstable-v1.xml` | wayland-protocols (`unstable/xdg-decoration`) | MIT, see the file |
| `viewporter.xml` | wayland-protocols (`stable/viewporter`) | MIT, see the file |

The wlr files were fetched on 30 Dec 2026; the others are copied from the build machine's
wayland-protocols package. `xdg-shell` is here only because layer-shell refers to `xdg_popup`.
