# Redeye in Switchblade

One pack per system, each a folder with a `switchblade.toml`. The command names are identical, so
the aliases in `aliases.tsv` work on all three.

| Alias | Command | Runs |
|---|---|---|
| `ca` | Capture Area | `redeye area` |
| `cfs` | Capture Fullscreen | `redeye capture` (on Windows the picker opens; press Space) |
| `cc` | Mark Up Clipboard Image | `redeye markup --clipboard` |
| `ch` | Search Screenshots | `redeye history` |
| `cs` | Scrolling Capture | `redeye scroll` |

**Search Screenshots** opens a bar at the top of the screen with your last 20 shots. Arrow keys or the
wheel move, Enter or a click copies the shot, E marks it up, Delete removes it, and a shot can be
dragged out as a file. It looks by eye: text inside the shots is not searched.

## Install

1. Quit Switchblade. It rewrites `overrides.tsv` while running.
2. Copy the folder for your system to `~/.config/switchblade/extensions/redeye`
   (`%UserProfile%\.config\switchblade\extensions\redeye` on Windows). Copy it; Switchblade does
   not accept a symlinked manifest.
3. Add the lines of `aliases.tsv` to `~/.config/switchblade/overrides.tsv`. They replace any
   aliases with the same letters.
4. Start Switchblade and check: `switchblade ext validate ~/.config/switchblade/extensions/redeye`.

## Where the packs expect Redeye

| System | Path |
|---|---|
| macOS | `/Applications/Redeye.app/Contents/MacOS/redeye` |
| Linux | `/usr/bin/redeye` |
| Windows | no path: the pack uses `redeye://` links, which the installer registers |

Switchblade needs absolute paths, which is why the packages in `docs/PACKAGING.md` put Redeye in
exactly these places. Windows installs per user (so updates need no administrator prompt), which
makes the path differ per account; there the pack uses `redeye://` links, which the installer
registers. A web page can open a link too, so Redeye accepts only the ones that leave the choice with
you: `redeye://area`, `redeye://history`, `redeye://scroll` and `redeye://markup?from=clipboard`.

On macOS the program in the app takes these commands and hands them to the running app: `capture`
becomes a pick, where Space takes the whole screen.

## Screen recording on macOS

macOS judges a command by the app that started it, so a command from Switchblade counts as
Switchblade. You do not have to let Switchblade record the screen: when it may not, `redeye area`,
`redeye scroll` and `redeye capture` hand the work to Redeye itself, and start it if needed. A
whole-screen capture then asks first: press Space, so that no app gets your screen through Redeye
without you.
