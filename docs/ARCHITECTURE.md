# Architecture

## Two layers

**Core (Blood, `src/`).** Everything that can be decided without the operating system: geometry,
selection and snapping rules, file naming, argument parsing, image encoding, joining frames for
scrolling capture, the mark-up editor and the history bar with everything drawn in them. It is tested with `blood test` and is the
same code on all three systems.

**Host (`platform/<system>/`).** One C or Objective-C file per system that turns a short list of
functions into system calls. The list is `extern service Host` in `src/host.blood`. The host layer
holds no decisions; if a rule appears there, it belongs in the core.

| Need | macOS | Windows | Linux |
|---|---|---|---|
| Capture | ScreenCaptureKit | Windows.Graphics.Capture | wlr-screencopy, ext-image-copy-capture; the Screenshot portal on GNOME and KDE, ScreenCast for scrolling there |
| Windows under the cursor | CGWindowListCopyWindowInfo | EnumWindows + DWM frame bounds | Hyprland and Sway IPC, a KWin script on KDE, [Redeye's extension](GNOME-EXTENSION.md) on GNOME |
| Overlay | borderless window per display | borderless window per monitor | layer-shell surface per output; a fullscreen window on GNOME |
| Clipboard | NSPasteboard (PNG) | PNG + CF_DIBV5 | data-control protocol, held by a small background process; a one-pixel focused window on GNOME |
| Global shortcut | RegisterEventHotKey | RegisterHotKey | compositor binding or GlobalShortcuts portal |
| Text in a shot | Vision | Windows.Media.Ocr | Tesseract |

### The canvas

The editor and the history bar are painted in Blood (`src/surface.blood`, `src/markup.blood`,
`src/history.blood`). The host supplies an empty native window, input, text as a mask, the clipboard
and dragging a file out: the `canvas_*` functions. So both behave the same on every system, and a
change to a tool is made once. Scrolling capture's panel (`src/scroll.blood`) is painted the same way
through the `scroll_*` functions; the host decides where it goes. The editor, the history bar and scrolling capture each run as their own
process, started by the app or a launcher, so the shortcut keeps working while they are open.

For tests and pictures, `REDEYE_CANVAS_SCRIPT` replays input from a file without opening a window and
`REDEYE_CANVAS_SNAPSHOT` writes what would be on screen (`platform/common/canvas_script.h`).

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
  it can. GNOME does not say, except through Redeye's extension ([GNOME-EXTENSION.md](GNOME-EXTENSION.md)).
  Without that a click picks no window there, and agents are refused while the never list has any app
  on it, since that app could not be kept out of the picture.

## One program

`redeye` is both the command-line tool and the app. Launchers, Switchblade and shortcuts all run
the same commands (`redeye area`, `redeye capture`, `redeye markup --clipboard`), so anything you
can click you can script.

## Blood

Blood is pre-alpha with no compatibility promise before 1.0. Redeye pins the version it was last
built with in the README and moves forward deliberately. Windows support in Blood is experimental;
Linux has no screen reader or input method support yet.
