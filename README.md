# Redeye

**Screenshots, without accounts. For you and your agents.**

No sign-in, no cloud, no subscription: one shortcut for an area, a window or the whole screen, the
shot already on your clipboard, a preview in the corner for everything else. When an AI agent needs to see your screen, it asks and
you pick what it gets ([skill](integrations/skill/redeye/SKILL.md), [design](docs/AI.md)). For
macOS, Windows and Linux, written in [Blood](https://blood-lang.org).

**[arenzana.github.io/redeye](https://arenzana.github.io/redeye/)** · [Download 1.0.1](https://github.com/arenzana/redeye/releases/tag/v1.0.1)

> On macOS, Windows and Linux (Hyprland, sway, GNOME and KDE Plasma on Wayland), Redeye is a menu bar (tray) app: it freezes the screen and lets you drag an area, click a window
> or take the whole display, then copies or saves the shot and leaves a preview in the corner. On
> Hyprland and sway the shortcut is a line in the compositor's config. There is a mark-up editor,
> a screenshot history and scrolling capture. On GNOME, scrolling capture, picking a window and agent
> requests with a never list need Redeye's GNOME extension, a switch in Settings.
> [Why](docs/GNOME-EXTENSION.md).

> **Coming from 0.3.2 or older on a Mac?** Install the current version by hand once; older copies do not update to it.
> Allow screen recording for the new Redeye, and remove the old one from the list under System Settings,
> Privacy & Security, Screen & System Audio Recording. [Why](docs/AI.md#limits-to-be-honest-about).

## Why

[CleanShot X](https://cleanshot.com) is the tool to beat and it is Mac only.
[ShareX](https://getsharex.com) does everything on Windows behind a wall of settings. The
cross-platform tools are dated. Redeye is one tool, the same on three systems, with decisions made
for you: few settings, no tabs.

## What it will do

1. **Capture.** The screen freezes. Drag an area, click a window, or press Space for the whole
   screen. A loupe and a live size readout help you place the edges. Scrolling capture, for what is
   taller than the screen, is started on its own.
2. **Keep.** The shot is on the clipboard at once. A thumbnail waits in the corner: drag it into any
   app, or press one key to save, mark up, pin, or copy the text in it. Ignore it and it fades.
3. **Mark up.** Arrow, text, box, highlight, pixelate, step numbers, crop. Marks stay editable.
4. **Save.** To the folder you choose, including one your sync client watches. Share links may
   come later. See [cloud](docs/CLOUD.md).

The design is on a canvas: [screens](docs/DESIGN.md).

## What works today (macOS 15.2 or later, Apple Silicon)

On macOS the app puts the command at `~/.local/bin/redeye` the first time it runs; add that folder to
your PATH if it is not there. The program inside `Redeye.app` is only the app
([why](docs/AI.md#limits-to-be-honest-about)).

```sh
redeye doctor                         # displays, and whether screen recording is allowed
redeye permission                     # ask macOS for screen recording access
redeye app                            # menu bar item; Cmd+Shift+2 captures
redeye area                           # freeze the screen, pick an area or a window
redeye area --save                    # same, also saved to ~/Pictures/Redeye
redeye capture                        # main display, copied to the clipboard
redeye capture --save                 # also saved to ~/Pictures/Redeye
redeye capture --rect 100,100,800,600 --out shot.png --no-copy
redeye scroll                         # drag an area, scroll it, Done: one tall shot
redeye history                        # the last 20 shots in a bar at the top of the screen
redeye markup shot.png                # open a picture in the editor
redeye markup --clipboard             # the same for the picture on the clipboard
```

Opening `dist/Redeye.app` runs the same menu bar app.

## Configuration

Every setting is in one TOML file, `~/.config/redeye/config.toml`, so it can live in your dotfiles
(link the file or the whole folder). The Settings window writes the same file and changes only the
lines it owns; your comments stay. Edits made by hand apply the next time you use Redeye.

```toml
shortcut = "cmd+shift+s"      # modifiers and a key joined by +; empty = the default
copy = true                   # put every shot on the clipboard
save = true                   # also write every shot to a file
folder = "~/Dropbox/Screenshots"   # empty = ~/Pictures/Redeye
magnifier = true              # false: only the crosshair pointer while picking
auto_update = true            # install new versions by themselves
history = 20                  # how many shots the history bar keeps; 0 keeps none
agents_capture_without_asking = false   # true: agent requests take the whole screen, no card, no picking
agents_never = ["1Password", "Bitwarden", "Keychain Access", "Passwords"]   # apps agents never get
menu_bar_icon = true          # false hides it; open Redeye again to reach Settings
```

What is not a setting stays out of it: how far the first-run walkthrough got is kept in
`~/.local/state/redeye/`, and "start at login" is registered with the system.

The first launch walks through the one permission macOS requires (screen recording), and comes
back to the same step after the restart macOS asks for. "Welcome Guide…" in the menu shows it again.

| | |
|---|---|
| ![Welcome](docs/assets/onboarding-welcome.png) | ![Allow screen recording](docs/assets/onboarding-permission.png) |
| ![Turn on Redeye in System Settings](docs/assets/onboarding-waiting.png) | ![You are set](docs/assets/onboarding-ready.png) |

After a shot, a preview sits in the bottom-left corner, with icons to save it, mark it up or close it.
You can also drag it straight into another app. If the shot is already saved, the first icon shows the
file selected in its folder. It never takes focus, and it stays until you close it, use it or drag it out.
More shots stack up above it.

<img src="docs/assets/preview.png" alt="Preview" width="272">

The menu bar item captures and opens Settings, where the switches live: the shortcut (click it,
then type a new one), copy to the clipboard, save a file every time and where, start at login.
The menu bar icon can be hidden; opening Redeye again from a launcher brings Settings back.

<img src="docs/assets/settings.png" alt="Settings" width="520">

### Mark up

Mark Up in the preview, `E` in the history bar, or `redeye markup`. Marks stay editable until you
press Enter (copy and close) or ⌘S / Ctrl+S (save as well): select one to move it, drag its ends,
recolor or delete it. Esc asks again before it throws marks away.

![The mark-up editor](docs/assets/markup.png)

**Pixelate hides for good.** A real mosaic or blur can sometimes be worked back to the text under it.
Redeye's blocks only look like one: they are random, and all they take from the picture is one coarse
average color for the whole area. The marked-up shot replaces the original in the history and on the
clipboard. A copy you had already saved to a file or pasted somewhere stays as it was.

### Screenshot history

![The history bar](docs/assets/history.png)

The last 20 shots, newest first, from the menu, `redeye history` or
[Switchblade](integrations/switchblade/README.md). Arrows or the wheel move, Enter or a click copies,
E marks up, Delete removes, and a shot can be dragged out as a file. They stay in
`~/.local/state/redeye/history`, readable only by you. Shots given to agents are never kept. Turning
the setting off deletes them.

### Scrolling capture

<img src="docs/assets/scroll.png" alt="The panel beside a scrolling capture" width="290">

The picker says it is a scrolling capture. Drag an area and scroll it yourself at a calm pace; Redeye
joins what passes through, and a panel beside the area shows the picture as it grows and how tall it
is. The panel is never in the shot. On Linux, with no room beside the area and no second display, it
is a small bar without the preview. GNOME needs [Redeye's extension](docs/GNOME-EXTENSION.md) for it.
Headers and footers that stay put appear once. If you go too fast it says so:
scroll back a little and it picks up again. Done keeps the shot, Cancel drops it, and so does Esc,
except on Linux, where Esc still goes to the app you scroll. The limit is 30,000 pixels.

### Updates

Redeye updates itself from [GitHub Releases](https://github.com/arenzana/redeye/releases),
pre-releases included: the Mac app, the per-user Windows install, and the Linux tarball. It checks a
few times a day, verifies the download and relaunches. On macOS that means checksum, same developer
signature and notarization; on Windows and Linux, the checksum. Turn it off in Settings or with
`auto_update = false`; **Check for Updates…** in the menu checks on demand. Copies installed by a
package manager (AUR, `.deb`, `.rpm`) leave updates to it. Details in
[docs/UPDATES.md](docs/UPDATES.md).

### Languages

English, Spanish (Spain), French, German and Chinese (Simplified). Redeye follows the system
language when it is one of these, and uses English otherwise. Translations live in one table,
`scripts/strings.py`; a new language is one more column there.

<img src="docs/assets/settings-es.png" alt="Settings in Spanish" width="520">

In the overlay: drag for an area, click for a window, Space for the whole screen, Esc or a right
click to cancel.

Exit codes: 0 done, 1 the capture failed, 2 command not built yet, 3 cancelled by the user, 64 bad arguments, 77 screen
recording not allowed.

## Build

You need [Blood](https://github.com/anomalyco/blood#get-started) 0.0.28 or later and the Xcode
Command Line Tools.

```sh
blood test
blood build                 # ./redeye
./scripts/bundle-macos.sh   # dist/Redeye.app
```

The [downloads](https://github.com/arenzana/redeye/releases) for macOS are signed and notarized. Your
own build you sign yourself: macOS ties the screen recording grant to the app's identifier and signature. Run from a terminal, `./redeye` uses the terminal's
grant. As an app it needs its own, and keeps it across builds only when signed with the same
identity each time: `REDEYE_SIGN_ID="Apple Development: ..." ./scripts/bundle-macos.sh`.

## Switchblade

Command packs for [Switchblade](https://anoma.ly/switchblade/) are in
[integrations/switchblade](integrations/switchblade/README.md): the same command names on all three
systems, so one set of aliases works everywhere.

## Documents

- [Architecture](docs/ARCHITECTURE.md): what is Blood, what is C, and why.
- [Packaging](docs/PACKAGING.md): how Redeye is signed, packaged and updated on each system.
- [Cloud](docs/CLOUD.md): saving to a synced folder now, share links maybe later.
- [Updates](docs/UPDATES.md): how Redeye updates itself.
- [Roadmap](docs/ROADMAP.md): what is built, in what order the rest comes.

## License

[MIT](LICENSE). Redeye is not affiliated with Anomaly, the makers of Blood and Switchblade.
