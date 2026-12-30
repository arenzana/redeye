# Redeye in Switchblade

One pack per system, each a folder with a `switchblade.toml`. The command names are identical, so
the aliases in `aliases.tsv` work on all three.

| Alias | Command | Runs | Works today |
|---|---|---|---|
| `ca` | Capture Area | `redeye area` | macOS |
| `cfs` | Capture Fullscreen | `redeye capture` | macOS |
| `cc` | Mark Up Clipboard Image | `redeye markup --clipboard` | no |
| `ch` | Open History | `redeye history` | no |
| `cs` | Scrolling Capture | `redeye scroll` | no |
| | Capture Window | `redeye window` | no |
| | Capture Text | `redeye text` | no |
| | Pin Clipboard Image | `redeye pin --clipboard` | no |

A command that is not built yet exits with code 2 and does nothing.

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
makes the path differ per account; there the pack uses `redeye://` links instead. The links are not
handled yet. Once they are, on every system, the three packs become one.
