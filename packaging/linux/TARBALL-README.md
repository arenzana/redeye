# Redeye for Linux

Screenshots, without accounts. This folder is the per-user install: no root, and the copy it
installs updates itself.

    ./install.sh        puts redeye in ~/.local/bin, with a launcher entry and icon
    ./uninstall.sh      removes them again (settings and screenshots stay)

Then start Redeye from your launcher, or run `~/.local/bin/redeye app`. For a capture key, bind
`~/.local/bin/redeye area` in your compositor; Settings shows the exact line. On GNOME and KDE, use
Set Shortcut in Settings instead.

On GNOME, "Use Redeye's GNOME extension" in Settings adds scrolling capture, picking a window with a
click, and agent requests while there is a never list. It is off until you turn it on, and needs you to
log out and back in once.

Needs a Wayland session (Hyprland, Sway, GNOME or KDE Plasma) and these
system libraries, which a desktop already has: wayland, libxkbcommon, cairo, pango, glib,
libsystemd, and glibc 2.38 or newer. Updating itself also uses the system's libcurl and tar.

Updates come from https://github.com/arenzana/redeye/releases. Redeye checks a few times a day,
verifies the download's SHA-256 against the release's manifest, makes sure the new program runs
and is the announced version, then swaps it in and restarts. Turn that off with
`auto_update = false` in `~/.config/redeye/config.toml` or in Settings.

More: https://arenzana.github.io/redeye/ and https://github.com/arenzana/redeye
License: MIT (see LICENSE).
