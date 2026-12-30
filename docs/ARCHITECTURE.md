# Architecture

## Two layers

**Core (Blood, `src/`).** Everything that can be decided without the operating system: geometry,
selection and snapping rules, file naming, argument parsing, image encoding, later stitching for
scrolling capture, the mark-up document. It is tested with `blood test` and is the
same code on all three systems.

**Host (`platform/<system>/`).** One C or Objective-C file per system that turns a short list of
functions into system calls. The list is `extern service Host` in `src/host.blood`. The host layer
holds no decisions; if a rule appears there, it belongs in the core.

| Need | macOS | Windows | Linux |
|---|---|---|---|
| Capture | ScreenCaptureKit | Windows.Graphics.Capture | ext-image-copy-capture, wlr-screencopy; portal on GNOME and KDE |
| Windows under the cursor | CGWindowListCopyWindowInfo | EnumWindows + DWM frame bounds | Hyprland and Sway IPC; portal elsewhere |
| Overlay | borderless window per display | borderless window per monitor | layer-shell surface per output |
| Clipboard | NSPasteboard (PNG) | PNG + CF_DIBV5 | data-control protocol, held by a small background process |
| Global shortcut | RegisterEventHotKey | RegisterHotKey | compositor binding or GlobalShortcuts portal |
| Text in a shot | Vision | Windows.Media.Ocr | Tesseract |

Built today: the macOS column, rows one and four, without the overlay.

## Rules that come from the systems

- **Capture first, then show the overlay.** The overlay paints a still image, so it appears at once
  and never shows up in its own shot.
- **Pixels, not points.** A selection is stored in the pixels of the display it is on. Points and
  scale are converted at the edge.
- **macOS:** the screen recording grant belongs to the bundle identifier and signature, so both
  stay the same between a person's builds. The older capture calls do not compile for
  macOS 15 and later.
- **Windows:** capture in 16-bit float on HDR displays and tone-map to SDR, or shots wash out.
- **Linux:** there is no standard way to learn window positions. Redeye asks the compositor where
  it can and falls back to the portal's own picker where it cannot.

## One program

`redeye` is both the command-line tool and the app. Launchers, Switchblade and shortcuts all run
the same commands (`redeye area`, `redeye capture`, `redeye markup --clipboard`), so anything you
can click you can script.

## Blood

Blood is pre-alpha with no compatibility promise before 1.0. Redeye pins the version it was last
built with in the README and moves forward deliberately. Windows support in Blood is experimental;
Linux has no screen reader or input method support yet.
