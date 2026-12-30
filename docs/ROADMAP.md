# Roadmap

| Step | macOS | Windows | Linux |
|---|---|---|---|
| Capture a display or rectangle from the command line | done | done | done (wlroots compositors; tested on Hyprland) |
| Copy to clipboard, save with a dated name | done | done | done |
| App bundle, signed by the person building it | script done | | |
| Frozen overlay: area, window, whole screen, loupe | built; tested with real mouse and keyboard input | built; tested with real input, drawing not yet looked at | built; real input tested on sway, scripted input on Hyprland; window click on Hyprland only |
| Overlay: arrow-key nudge, repeat last area, color under the cursor | | | |
| Corner preview: Save, Mark Up, Close, drag out | built; Save tested, drag not yet | | |
| Corner preview: single keys, stacking several shots | | | |
| Menu bar or tray item | built; tested with real input | built; menu not yet clicked by hand | not built |
| First-run walkthrough for the screen permission | built; walked through by hand | built; tested with real clicks |  |
| Settings window | built; switches tested with real clicks | built; tested with real clicks |  |
| Changeable shortcut | done | done | the compositor owns shortcuts: bind `redeye area` |
| Magnifier while picking can be turned off | done | config file only | config file only |
| Settings in one TOML file | done | done | done |
| Hide the menu bar icon; opening Redeye again shows Settings | done | done |  |
| Mark-up editor | built; scripted input | built; tested with posted input | built; real input tested on sway |
| Screenshot history bar | built; scripted input | built; tested with posted input | built; real input tested on sway |
| Pin | | | |
| Capture text | | | |
| Scrolling capture, scrolled by hand | built; joining checked on prepared frames | built; a live capture not yet tested | built; live capture tested on sway |
| Scrolling capture that scrolls by itself | | | |
| Search the text inside kept shots | | | |
| Save folder with synced folders offered | | | |
| Signed installer and package manager entry | | | |

Order: the shared core and the macOS shell first, because Blood is proven there. Windows next,
Linux after, each brought to the same step before the next step starts on any system. A step is
done on a system when it has been used there, not when it compiles.

Deferred: share links (docs/CLOUD.md), self-update (docs/UPDATES.md, blocked on signing).
Not planned: screen recording, a hosted cloud service, accounts.

## Known limits today

- macOS 15.2 or later on Apple Silicon only.
- A rectangle that spans two displays is not stitched; the overlay covers only the display under
  the pointer.
- Colors are converted to sRGB; HDR content is not tone-mapped.
