# Updates

Redeye updates itself on macOS. Windows and Linux do not yet; the plan for them is below.

## How it works (macOS, built)

- **Where updates come from:** GitHub Releases. Each release carries the zipped app and a small
  `update.toml` that names the version, the download and its SHA-256. Redeye reads
  `https://github.com/arenzana/redeye/releases/latest/download/update.toml`, so publishing a
  release is all it takes. A pre-release is not "latest" and is never offered.
- **When:** about 90 seconds after starting, then every six hours, and only while idle. The menu
  has **Check for Updates…** for doing it now.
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
GitHub plus the signer check on the app), staged rollout, a "what changed" note, a Settings
checkbox, Windows and Linux.

## Background and the plan for Windows and Linux

- **macOS:** the author has a Developer ID certificate, and official Mac builds are signed and
  notarized, so they can update themselves. A copy someone compiles and signs themselves updates by
  `git pull` and rebuild.
- **Windows:** no code signing certificate yet. Self-update does not need one (next section).
- **Linux:** no system signing exists; the manifest signature is the check.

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
| AUR, a `.deb` | "Redeye 0.3.0 is available: `yay -Syu redeye-bin`" |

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
  with the mark-up editor open.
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
