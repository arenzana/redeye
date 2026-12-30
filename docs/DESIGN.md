# Design

The screens are on a Claude Design canvas (private to the author):
https://claude.ai/artifact/4w9i62xtNQi9Nz8VeopPwG

1. **Capture.** Frozen screen, dimmed outside the selection. Red 1.5 px selection edge with corner
   handles, size readout above the selection, pixel loupe with coordinates and color at the cursor,
   one line of key hints at the bottom.
2. **After capture.** Thumbnail card bottom left: the shot, "Copied to clipboard", size, and four
   actions with their keys (Save S, Mark up E, Pin P, Text T). Fades after seven seconds.
3. **Mark up.** Tools in one row (arrow, text, rectangle, highlight, pixelate, step number, crop),
   four colors, stroke width. Enter copies and closes. Pixelated areas are random blocks around one
   coarse average color, never a function of the pixels underneath.
4. **Settings.** One page: shortcuts, after capture, files, system.
5. **History.** A bar across the top of the screen: the last 20 shots, newest first, and one line of
   keys. Closes when it loses focus.
6. **Scrolling capture.** The picker says at the top what the pick is for. Then a red frame around the
   area and a panel beside it, painted by the core: title, height, the picture so far with its newest
   rows in view, Done and Cancel. Too fast turns the line and the picture's edge light red. The panel is
   never in the shot; where the system cannot leave it out and there is no room beside the area
   (Linux with one display), it is a small bar with the title, one line, Done and Cancel.

## Icon

Two capture corners and a red dot (`assets/mark.svg`), chosen 30 Dec 2026 from four options. On
graphite in a rounded square it is the app icon (`assets/icon.svg`, rendered by
`scripts/make-icon.sh`); in one color it is the menu bar mark, drawn in code.

## Rules

- **One accent.** Red `#FF5A5F` for lines and the selected tool; `#C7353A` where white text sits on
  red. Everything else is graphite (`#101114`, `#17191C`, `#2A2D33`) and white.
- **Two faces.** Inter for labels, JetBrains Mono for numbers, sizes and keys.
- **Every action has one key**, shown beside its label. No menus on the capture path.
- **No status pills.** State is said in words next to a small red square.
- **Decisions over options.** A new setting needs a reason no default can cover.
- **The same on three systems.** Only the modifier key changes (Cmd on macOS, Ctrl elsewhere).
