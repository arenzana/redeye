# The GNOME extension

GNOME Shell tells no program which windows are open or where the pointer is, and lets no program place
its own windows. Without those, Redeye cannot leave an app out of a picture, pick a window with a click,
or keep its panel out of a scrolling capture. Only code inside GNOME Shell can answer, so Redeye brings a
small extension: one file of JavaScript, `packaging/gnome/extension.js`.

It is off until you turn it on in Redeye's Settings. Without it Redeye works as it did before.

A service that lists windows is useful to spyware too. This page says what it hands out, to whom, and
what it cannot promise.

## What it offers

A name on the session bus, `org.arenzana.Redeye.Shell`, with two methods:

| Method | Gives |
|---|---|
| `Windows(titles)` | The windows now: id, app names, rectangle, order, whether each is a menu or dialog and whether it is drawn somewhere else at the moment. The displays, their work areas and the pointer. Titles only when asked for, which only `redeye agent windows` does |
| `Place(title, x, y)` | Puts the caller's own window of that title at a point, above the others and without the keyboard |

It takes no picture, does nothing to a window of another process, reads no keys and no clipboard, uses no
network, and has no method that runs what it is given.

## Who gets an answer

For each call, the extension asks the bus for the caller's process id and compares the file that process
runs (`/proc/PID/exe`, by device and inode) with the Redeye it was installed with. That file must be a
regular one that no other account can write, and under `/usr` it must belong to root. Everybody else gets
"access denied".

The extension has a bus connection of its own. GNOME Shell's holds names that sandboxed apps may talk to,
such as the one for notifications, and through those they could reach anything else on it.

Redeye checks the other side as well: the process that owns the name has to be the one that runs the
Wayland display. A program that takes the name to say "no password manager is open" is ignored.

| Who | Kept out? |
|---|---|
| A sandboxed app (Flatpak, Snap) with ordinary permissions | Yes. Its bus is filtered: it does not see the name, and its file is not Redeye |
| Another account on the computer | Yes. The session bus is not open to it |
| A program of yours that just asks | Yes |
| A copy of Redeye elsewhere, or a program mounted over Redeye's name | Yes, the file is another one |
| A program of yours, outside a sandbox, that sets out to get in | **No** |
| A sandboxed app allowed to use the whole session bus and to run programs outside | **No**. It is not in a sandbox in any useful sense |

The last two cannot be fixed on a Linux desktop. Programs of the same account are not walled off from each
other. Such a program can load itself into Redeye (`LD_PRELOAD`), connect and then turn into Redeye
(`exec`), change the extension's files in your home folder, or run `redeye agent windows` and read the
answer. It could also turn on an extension of its own, and it can read your files. The check keeps out
programs that look around and all that are in a sandbox. It is not a wall against malware that already
runs as you.

Two smaller points:

- With a package, the extension and the program belong to root. With the tarball both are in your home
  folder, where your other programs can change them.
- GNOME prefers an extension in the home folder over one of the same name under `/usr`.

## When agents are refused

With apps on the never list, an agent gets a picture only when Redeye knows where every window was in it.
It waits until nothing has moved for 0.6 seconds, takes the picture, and asks for the list again. Every
move, new window, change of size, order or workspace counts up a number; the number and the list have to
be the same before and after. If not, it tries again up to four times, then refuses.

It also refuses when:

- the extension is missing, off, speaks another protocol, or takes more than 1.5 seconds;
- a window of a listed app is shown somewhere else than where it is: in the overview, in a window switcher
  with pictures, while it slides;
- GNOME's own screenshot screen is open, or a window has no known place;
- the screen is locked (GNOME turns extensions off there).

A window that does not say which app it belongs to is blacked out as if it were on the list. What is
blacked out is what is drawn, not only the size GNOME reports: GNOME 46 can report half of it for a moment
on a second display with another scale.

Not covered, as on the other systems: notifications, and what GNOME's own panels and menus show. A
listed app's notification can be in the picture.

## Turning it on and off

Settings, "Use Redeye's GNOME extension". Redeye then adds it to GNOME's list of extensions
(`org.gnome.shell enabled-extensions`).

- **Package:** the files are in `/usr/share/gnome-shell/extensions`. If the package was there when you
  logged in, it works at once. Otherwise log out and back in: GNOME looks for new extensions only then.
- **Tarball:** Redeye writes the files into `~/.local/share/gnome-shell/extensions` when you turn it on,
  and removes them when you turn it off. The first time, log out and back in.

After an update GNOME runs the old extension until the next login. Settings says so. While both speak the
same protocol everything works; when they do not, Redeye does without it. A Redeye that still runs from
before an update is refused until it is started again, because its file is no longer the installed one.

`uninstall.sh` removes the files and the entry in GNOME's list. A package removes its files. It cannot
change your settings, so the name stays in GNOME's list, where it does nothing unless Redeye is installed
again. Turn the switch off first if you do not want that.

It is not on extensions.gnome.org.

## GNOME versions

46, 48, 49, 50 and 51: those of Ubuntu 24.04 and 26.04, Debian 13, and Fedora 43 to 45. GNOME loads an
extension only on the versions it names, so a new GNOME needs a new Redeye, and Settings says when that is
the case. 47 is left out because nothing was tested on it.

Before GNOME 49 an extension cannot say that a window never takes the keyboard. There the keyboard goes
to a preview for an instant when it is clicked, and straight back.

## Working on it

- `packaging/gnome` is the source. `python3 scripts/gnome-extension.py` writes it into
  `platform/linux/extension_files.c`, from where the tarball's Redeye installs it; run it after every change.
- Raise `PROTOCOL` in `extension.js` and `platform/linux/shell_linux.c` together, with every change that
  the other side would misread and with every security fix.
- Try each GNOME version in the list, with the overview open right after login too: a window that opens
  there has no place yet.
- `REDEYE_DEBUG=1` prints what the extension answers, `REDEYE_NO_EXTENSION=1` does without it. Agent
  requests ignore both.
