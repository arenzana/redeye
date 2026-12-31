# Updates

Redeye updates itself on macOS, on Windows, and on Linux for the copy installed from the tarball.

## How it works (macOS, built)

- **Where updates come from:** GitHub Releases. Each release carries the downloads and a small
  `update.toml` that names the version, each system's download and its SHA-256. Redeye asks
  GitHub for the newest release, pre-releases included, and reads that release's `update.toml`,
  so publishing a release is all it takes. Attach `update.toml` last: a release without it is
  not offered.
- **After a failure:** the automatic check waits longer each time (up to two days) and stays
  quiet. Only a check the person asked for shows an error.
- **When:** about 90 seconds after starting, then every six hours, and only while idle. The menu
  has **Check for Updates…** for doing it now.
- **After a shot:** once the last corner preview has been gone for 20 seconds, at most once an hour.
  Commands such as `redeye area` do the same in the background when the app is not running, so a
  setup with only a compositor shortcut stays up to date too. `redeye update` does it at once.
  Canceled picks and agents' requests never start a check.
- **What is checked before anything is replaced:** the SHA-256 from the manifest; that the new app
  is validly signed by the same developer team and has the same identifier as the running copy;
  that macOS accepts it as notarized; that its version is the one the manifest names and is
  higher than the running one. Any failure leaves the installed copy untouched.
- **Installing:** unpack next to the app, swap the bundle in one step, relaunch. Same signer
  means the screen recording permission carries over.
- **Who updates:** a signed app bundle in a folder it can write to. A copy built inside a source
  checkout, or the bare command line binary, does not update itself.
- **Turning it off:** `auto_update = false` in `config.toml`. Check for Updates… still works.

Making a release's update file:

```sh
REDEYE_SIGN_ID="Developer ID Application: ..." scripts/bundle-macos.sh
REDEYE_NOTARY_KEY=AuthKey.p8 REDEYE_NOTARY_KEY_ID=... REDEYE_NOTARY_ISSUER=... scripts/update-zip-macos.sh
```

It prints the three `update.toml` lines. Attach the zip and `update.toml` to the release.

Tested (30 Dec 2026) against a local server with `REDEYE_UPDATE_URL`: a 0.1.0 copy updated itself
to 0.2.0 and relaunched; a wrong checksum, a version that did not match the manifest, an app
re-signed by someone else and a missing download were each refused.

Not built yet: a signature on the manifest itself (today its authenticity rests on HTTPS to
GitHub plus the signer check on the app), staged rollout, a "what changed" note.

## How it works (Windows, built)

- **Who updates:** the per-user install (`install.cmd` in the release zip, to
  `%LocalAppData%\Programs\Redeye`), or any folder the user can write. Not a checkout's `dist`.
- **What is checked:** the SHA-256 from the manifest, then that the new `redeye.exe version`
  answers exactly the announced version. Builds are not code signed yet, so there is no signer
  check; `SIGNER CHECK` in `platform/windows/update_win.c` marks where it goes.
- **Installing:** `tar.exe` (part of Windows) unpacks; the running programs are renamed to `*.old`,
  the new ones move in, and everything is put back if a step fails. The next start deletes the
  leftovers.

```sh
scripts/build-windows.sh && scripts/update-zip-windows.sh   # the zip, and its manifest lines
```

Tested (30 Dec 2026) on Windows 11 with a local server: 0.1.0 updated itself to 0.2.0 and
relaunched; a wrong checksum, a wrong version and a missing download were refused.

## How it works (Linux, built)

- **Who updates:** only the copy from the release tarball, installed per user by its
  `install.sh` (`~/.local/bin/redeye`): a regular file the user owns, in a folder the user owns
  and can write. A copy under `/usr`, `/opt`, `/nix` and the like belongs to a package manager
  (AUR, `.deb`, `.rpm`) and never updates itself: **Check for Updates…** answers "This copy does
  not update itself", and Settings does not show "Update automatically". A build inside a source
  checkout (a `.git` beside or above it, up to the home folder) does not either.
- **Where from and when:** the same as macOS: GitHub Releases, 90 seconds after starting and
  every six hours while idle, never while a corner preview is waiting; `auto_update = false` or
  the Settings checkbox turns the automatic checks off.
- **What is checked before anything is replaced:** the download's SHA-256 against the manifest;
  that it unpacks and holds `redeye`; that the new program runs on this machine and
  `redeye version` reports exactly the version the manifest announced (the core has already
  required that version to be higher). Any failure leaves the installed file untouched.
- **No system signature.** Linux has none for programs, so the checksum is the check, and its
  authenticity rests on the manifest being fetched from GitHub over HTTPS. Redirects are
  followed only to HTTPS. A signature on the manifest itself (below) is the missing piece.
- **Installing:** the tarball is unpacked in a hidden folder beside the installed file, so the
  swap is one `rename` on the same filesystem; then Redeye starts the new file in place of
  itself (same process id, quietly, as at login). Only the binary is replaced: the launcher
  entry and icon stay as `install.sh` left them.
- **What it uses:** the system's `libcurl` (loaded only when checking; any `libcurl.so.4`) and
  `tar`. Without them the copy simply does not update itself. SHA-256 is built in.

The manifest lines are `linux_x86_64_url` and `linux_x86_64_sha256` (and `linux_aarch64_*`).
Making them:

```sh
scripts/package-linux.sh          # dist/linux: the tarball, a .deb and an .rpm; prints the lines
```

Tested (30 Dec 2026) on Arch with a local server and `REDEYE_UPDATE_URL`: a 0.1.0 copy updated
itself to 0.2.0 and relaunched, both by the timer and from the menu; a wrong checksum, a version
that did not match the manifest, a missing download and a file that was not a tarball were each
refused with the installed copy byte for byte intact; "Redeye is up to date" when it is;
`auto_update = false` kept the timer quiet; a copy under `/usr` said it does not update itself.
HTTPS with redirects was checked against a real file on GitHub Releases.

Tested (31 Dec 2026) on Hyprland, looking after a shot: 0.3.0 test builds updated to the published
0.3.1 after the last of three previews was closed, saved, marked up or dragged out, and from a
compositor shortcut without the app. A server that does not answer holds up no shot: the look is
given up when somebody wants something and comes back a minute later. No restart while Settings is open.

## Background

- **macOS:** the author has a Developer ID certificate, and official Mac builds are signed and
  notarized, so they can update themselves. A copy someone compiles and signs themselves updates by
  `git pull` and rebuild.
- **Windows:** built (above). No code signing certificate yet; self-update does not need one.
- **Linux:** built (above). No system signing exists; until the manifest is signed, the checksum
  from GitHub over HTTPS is the check.

## Updating without operating-system code signing

The update's authenticity comes from Redeye's own Ed25519 signature on the manifest, checked
against a public key compiled into the app. That is independent of Apple or Microsoft signing, and
it is all Switchblade has on Linux.

| System | Without OS signing | What still hurts |
|---|---|---|
| Windows | Works. Files the updater downloads itself carry no "from the internet" mark, so SmartScreen does not judge them. | The first install from a browser still warns. Smart App Control, where on, blocks unsigned apps outright. Some antivirus distrusts unsigned self-replacing programs. |
| Linux | Works; this is the normal case. | Nothing extra. |
| macOS | Works mechanically, but an unsigned or ad-hoc app is a new identity after every update, so macOS asks for screen recording again each time. | For Redeye that makes it unusable: on macOS the stable signature is needed for the permission, not for the update. |

The other route is to let a package manager do it: Homebrew, winget, Scoop and the AUR all update
apps with no code signing of their own. Redeye then only announces that a newer version exists.

## The rule

Redeye updates itself where it installed itself. Where a package manager installed it, Redeye says
an update exists and names the command; it never fights the package manager.

| Installed by | Update path |
|---|---|
| macOS app from the zip, or the Homebrew cask (marked `auto_updates`) | Redeye replaces its own bundle |
| Windows installer | Redeye replaces its own files |
| Linux tarball in the home folder | Redeye replaces its own binary |
| AUR, a `.deb`, an `.rpm` | Today: "This copy does not update itself". Planned: "Redeye 0.3.2 is available: `yay -Syu redeye-bin`" |

## What it takes

**1. A place to publish.** One small JSON manifest per channel at a fixed HTTPS address, listing
the version, and for each system a file address, its SHA-256 and its size. GitHub Releases can hold
the files; the manifest needs an address that never changes (a GitHub Pages file or a bucket with a
custom domain). Switchblade uses Anomaly's own release service; Redeye needs nothing that heavy.

**2. A signing key for the manifest.** An Ed25519 key pair. The public key is compiled into Redeye;
the private key lives in a password manager and in the release job's secrets, nowhere else. Redeye refuses a
manifest whose signature does not verify, so a hijacked download address cannot push an update.
This is separate from, and on top of, the code signing below. Losing the private key means no
installed copy can ever be updated again, so it is backed up before the first release.

**3. Code signing on every system**, which packaging needs anyway:

| System | Before installing an update Redeye checks |
|---|---|
| macOS | SHA-256, then that the new bundle is signed by the same Developer ID team, notarized, and has the same bundle identifier. Same signer also means the screen recording grant survives. |
| Windows | SHA-256, then the Authenticode signature and that the signer is the expected one. |
| Linux | SHA-256 and the manifest signature. There is no system signature to lean on, so this is the only check: the signature is mandatory here. |

**4. An installer step per system**, in the host layer:

- **macOS:** unpack beside the app, verify, swap the bundle with an atomic rename, keep the old one
  until the new one has started, relaunch. Roll back if it does not start.
- **Windows:** a running `.exe` cannot be overwritten. Rename the running file aside, move the new
  one in, relaunch, delete the old one on next start. Installing per user means no administrator
  prompt (see PACKAGING.md).
- **Linux:** write the new binary next to the old one and rename over it; relaunch.

**5. A policy**, in the core, with no system calls so it can be tested:

- Check shortly after start, then every few hours; back off after failures.
- Download in the background. Install only when Redeye is idle: never during a capture, never
  while previews wait in the corner. (An open mark-up editor is a program of its own and stays.)
- Staged rollout: the manifest carries a percentage; each install has a fixed random bucket.
- Channels: stable and preview. Local builds never update.
- One setting: "Update automatically", on by default. Off means it still tells you.
- After an update, a short "what changed" note the next time the thumbnail appears.

**6. A release job** that builds all three systems, signs, notarizes, writes and signs the
manifest, uploads, and only then moves the manifest to the new version. See PACKAGING.md.

**7. A process that is running.** Redeye already stays in the background for its shortcut and the
thumbnail, so the check costs nothing extra.

## Risks

- **Blood's cryptography and TLS are unaudited.** Download through the system's HTTPS client in the
  host layer. Ed25519 verification is in Blood's standard library; Switchblade relies on it, but it
  carries the same warning, so SHA-256 from the system is checked as well.
- **A bad update is the one bug that cannot be fixed by an update.** The updater is the smallest,
  most tested part, ships early while there are few users, and always keeps the previous version.
- **Windows SmartScreen** judges the installer, not the updater, but a new signing certificate
  resets reputation. Pick the certificate once.

## Order of work

1. Manifest format and the policy state machine, with tests.
2. macOS installer step (the grant-preserving swap is the hardest to get right).
3. Release job, signing key, first signed manifest.
4. Windows, then the Linux tarball path and the "use your package manager" notice.
