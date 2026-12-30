# Cloud: sharing a shot

Research done on 30 Dec 2026, and the decision taken from it.

## What "cloud" means here

Press one key on the thumbnail and get a link on the clipboard. The shot goes to storage you
already own. Redeye runs no service, has no accounts and never uploads unless you ask.

## What a synced folder gives you, and what it does not

Saving into a Dropbox, iCloud Drive, OneDrive or Syncthing folder gets the file onto your other
devices. It does not get you a link: no provider hands out a link for a file without a call to its
API any more (Dropbox's Public folder is long gone). Dropbox's own "share screenshots" feature
still exists on macOS and Windows, but it hooks the system screenshot keys, not files other apps
write.

So: a synced folder is the save location, labeled honestly as "sync, no link".

## Decision (30 Dec 2026)

**Save to a folder only, for now.** Redeye writes the shot to the folder you choose, and offers
your synced folders (Dropbox, iCloud Drive, OneDrive) as choices, labeled as sync without a link.
Share links may come later; nothing below this line is scheduled.

## If links are added later

| Piece | What it does | What you set up |
|---|---|---|
| Your own bucket | Uploads to S3-compatible storage (Cloudflare R2, Backblaze B2, AWS S3, MinIO) and copies a direct image link | A bucket and a key, once |
| Command hook | Runs your command with the file path; the last line it prints becomes the link | Your command |

Why a bucket and not "Sign in with Dropbox": a bucket needs no app registration and no provider
review. Dropbox caps an unreviewed app at 500 users; Google Drive and OneDrive links open a viewer
page, not the image.

A command hook would make Dropbox work through rclone:

```sh
rclone copyto "$1" dropbox:Screenshots/"$(basename "$1")" && rclone link dropbox:Screenshots/"$(basename "$1")"
```

## Rules for links

- **Only on an explicit key press.** Flameshot removed its uploader after people shared sensitive
  shots by accident. The thumbnail shows where the shot will go before it goes.
- **Unguessable names.** 128 random bits, no timestamp and no window title in the link.
- **Expiry by default.** A lifecycle rule on the bucket deletes old shots; the setup guide includes it.
- **Flattened pixels only.** The upload is a re-encoded PNG: no metadata, no editable marks.
- **A key that can do one thing.** The setup guide creates a key limited to the one bucket.
- **Secrets stay out of the config file.** macOS Keychain, Windows Credential Manager, the Secret
  Service on Linux. On a Linux box with no keyring: a command you name (`pass show ...`,
  `op read ...`), then an environment variable.
- **Offline is not an error.** Uploads queue and retry; the link is copied when it exists.

## Later, if asked for

A custom HTTP uploader that can import ShareX `.sxcu` files; Nextcloud; Immich; Dropbox sign-in
with an app folder.

## Not planned

Anonymous hosts such as Imgur (registration closed, no deletion guarantee), Google Drive (viewer
links, verification burden), anything Redeye would have to host.

## Open questions

- Request signing for the bucket (SigV4) is a few hundred lines on top of SHA-256 and HMAC. Blood's
  cryptography and TLS are unaudited, so the HTTPS request itself should go through the system's
  own client in the host layer (URLSession, WinHTTP, libcurl).
- Immich's upload and shared-link API changed in version 3 and was not verified.
