# Roadmap

| Feature | macOS | Windows | Linux |
|---|---|---|---|
| Capture: area, window, whole screen; magnifier can be turned off | yes | yes | yes, on Hyprland, sway, GNOME and KDE Plasma (Wayland); on GNOME a click cannot pick a window |
| Copy, save with a dated name, preview in the corner, drag out as a file | yes | yes | yes |
| Menu bar or tray item, Settings, walkthrough, start at login | yes | yes | yes |
| Shortcut set in Redeye | yes | yes | yes on GNOME and KDE, in the desktop's own dialog; a line in the config on Hyprland and sway |
| Mark-up editor, screenshot history | yes | yes | yes |
| Scrolling capture, scrolled by hand | yes; a full live scroll not yet tested | yes; that a real capture leaves the panel out not yet tested | yes, except on GNOME; no live preview with one display and no room beside the area |
| Agents: request card, share step, never list, JSON commands | yes | yes | yes; on GNOME only with an empty never list |
| Settings in one TOML file, five languages | yes | yes | yes |
| Updates itself | yes | yes | yes from the tarball; packages leave it to the package manager |
| Signed | yes, notarized | no | not applicable |

Not built on any system yet: pin, capture text, arrow-key nudge and repeat last area, color under the
pointer, single keys on the preview and several previews at once, scrolling capture that scrolls by
itself, search inside kept shots, a save folder picker that offers synced folders.

Order: the shared core and the macOS shell first, because Blood is proven there. Windows next,
Linux after, each brought to the same step before the next step starts on any system. A step is
done on a system when it has been used there, not when it compiles.

Deferred: share links (docs/CLOUD.md).
Not planned: screen recording, a hosted cloud service, accounts.

## Known limits today

- GNOME tells no app which windows are open. So a click cannot pick a window, `redeye agent windows`
  is empty, and agent requests are refused while the never list has any app on it (it has by default).
- On KDE Plasma, an agent capture of one window takes its rectangle from the screen, with whatever is
  in front of it.
- On sway, a rotated display comes out unrotated.
- Scrolling capture can drop lines where the text repeats almost exactly.
- On the Mac: macOS 15.2 or later, Apple Silicon only.
- A rectangle that spans two displays is not stitched; the overlay covers only the display under
  the pointer.
- Colors are converted to sRGB; HDR content is not tone-mapped.
