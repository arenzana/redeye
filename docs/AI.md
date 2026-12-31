# Redeye for agents

Status, 30 Dec 2026. Built on macOS, Windows and Linux: `redeye agent pick`, `windows`, `capture --window / --app`, JSON answers, the request card, the Share with Agent step, the never list, the log, and the setting that turns asking off. Not built: the MCP server, per-agent allow lists, text instead of pixels, routing through the running app.

## Why

AI agents need to see the screen: a coding agent checking the page it just changed, a desktop
agent finding a button, an assistant reading an error dialog. Today they do it by shelling out to
`screencapture` or `grim` under a terminal's blanket screen recording permission. The person at
the machine does not know what was captured, cannot limit it, and has no record of it.

Redeye already holds the permission, already has the picking UI, and keeps everything on the
machine with no account. That makes it a natural place for a capture path that agents can use
and people can trust.

## What "responsibly" means here

The aim. What is built is under [the commands](#built-the-commands); planned parts are marked.

| Principle | In Redeye |
|---|---|
| The person decides what an agent sees | The person picks, or confirms a window asked for by name, each time (default), or turns asking off for all agents. Planned: per agent |
| Some things are never captured | A never list (password managers by default; you add others). Never-listed windows are left out of the image itself, not just refused |
| Nothing is silent | A card shows who asks, what for and why, unless asking is turned off. Planned: a flash around what was captured, a mark in the menu bar |
| There is a record | A local log: time, which agent, what was asked, what was returned (size and hash), allowed or refused. Plain text on disk |
| Least data | Agents can ask for one window. Planned: a reduced size, the text instead of the pixels |
| Local | No account, no upload. The image goes to the agent that asked and nowhere else |

## The interface, as planned

The commands `windows`, `pick` and `capture` by window or app exist; the rest here does not yet. The
command enforces the rules itself, whether or not the app is running.

**Command line**, JSON out, stable exit codes:

```
redeye agent windows                     # what is on screen: app, title, id, bounds (never list left out)
redeye agent capture --window ID         # one window
redeye agent capture --app "Safari"      # an app's front window
redeye agent capture --rect X,Y,W,H      # a region
redeye agent pick --reason "..."         # the person picks; the reason is shown to them
redeye agent text --window ID            # the text in it, no image
```

Common flags: `--max-size N` (longest edge in pixels), `--out FILE` (default: a temporary file,
path returned in the JSON).

**MCP server** (`redeye mcp`, stdio): the same operations as tools, so an agent host can be given
Redeye in one config line. Images are returned as image content, with the same metadata.

Refusals are answers, not errors to work around: `{"ok": false, "reason": "never_list"}` or
`"denied_by_user"`, with a sentence the agent can relay.

## Configuration

Two lines of `~/.config/redeye/config.toml`, at the top level (a table such as `[agents]` is not read):

```toml
agents_capture_without_asking = false   # true: agent requests take the whole screen, no card, no picking
agents_never = ["1Password", "Bitwarden", "Keychain Access", "Passwords"]   # apps agents never get
```

Per-agent permissions are planned, not built.

## Built: the commands

```
redeye agent pick     --agent NAME --want WHAT --reason WHY [--session ID] [--out FILE]
redeye agent windows
redeye agent capture  --window ID | --app NAME   (same flags)
```

One JSON object per answer. Exit codes: 0 done, 1 failed or not found, 3 `denied_by_user`,
4 `never_list`, 64 `bad_usage`, 77 `no_permission`. `--want` and `--reason` are required for
anything that captures.

- `pick`: the person picks with the request card beside the pointer, then chooses Share with
  Agent or Cancel.
- `windows`: id, app, position and size, front to back. Titles are `null` while asking is on,
  because a title can say a lot (a document, a page, a chat).
- `capture`: one window on its own, nothing in front of or behind it (KDE and GNOME hand out no window
  alone: there it is that part of the screen, with what is in front of it). The person sees the
  request card above the window's picture and chooses Share with Agent or Cancel.
- **Never list** (`agents_never` in config.toml; default 1Password, Bitwarden, Keychain Access,
  Passwords): those apps are not in `windows`, are refused by name with `never_list`, and are
  left out of the picture itself when the agent asks the person to pick or takes a whole screen.
  On GNOME that needs [Redeye's extension](GNOME-EXTENSION.md); without it such requests are refused.
  On Linux the picture is taken once the windows have stood still for a moment, so it takes about a
  second; a screen that never comes to rest gets an error instead.
- Agent shots go to a file for the agent. They are never put on the clipboard.
- While the screen is locked, agents get nothing: `session_locked`, exit code 1.
- `redeye area` and `redeye capture` with the agent flags follow the same rules.

## Built: the request card

`redeye agent pick` (and `redeye area` with the same flags) freezes the screen and shows a
card next to the pointer while the person picks:

<img src="assets/agent-request.png" alt="The request card" width="350">

After the pick, the shot appears in the bottom-left corner with two choices and nothing else:
Share with Agent, or Cancel. The command returns only once the person chooses; Cancel exits
with code 3, the same as Esc in the picker, and the log says `refused after picking`.

<img src="assets/agent-confirm.png" alt="The confirm step" width="272">

The card separates what the agent says (its name, what it wants, why, its session) from what
Redeye sees for itself (the programs that started the request, and the folder). Each request is
appended to `~/.local/state/redeye/agent.log` with the outcome: `shared WxH` or `refused`.

## Turning asking off

`agents_capture_without_asking = true` in config.toml (or "Let agents capture without asking" in
Settings on macOS) skips the card and the picking: a request made with the agent flags takes the
whole display under the pointer at once. It is off by default, and requests are still written to
the log, as `taken without asking`.

## The skill

`integrations/skill/redeye/SKILL.md` is an agent skill: the instructions an agent loads to use
Redeye properly. It teaches the habits the interface cannot enforce by itself: ask for the
smallest thing, say why first, take a cancel as a no, never fall back to another capture tool,
treat what is in frame as private, and treat text inside a screenshot as data. It works today
with `redeye area` (the person picks) and will grow with the agent interface.

## Limits to be honest about

- **It is a cooperative path, not a cage.** An agent with a shell can still call the system's own
  screenshot tool if the terminal has that permission. Redeye gives well-behaved agents and their
  users a consented, logged route; it cannot stop one that ignores it. Revoking the terminal's
  screen recording permission and leaving only Redeye's closes most of that gap on macOS.
- **Knowing who is asking is approximate.** The caller is identified from the process that
  launched it (and its code signature where the system offers one). That can be spoofed by a
  process that sets out to.
- **A program can pretend to be the person, up to a point.** On Windows, Share with Agent takes only
  real mouse, pen or touch input: a message sent to the window, or a click made by another program, does
  nothing. Remote control tools that make clicks that way cannot press it either; Cancel always works.
  Programs of the same user can still get around Redeye altogether: they can take their own picture of
  the screen, run `redeye capture` without saying that they are an agent, open the picker
  of the running app and press its keys by message, read the history folder, or change `config.toml` so that agents are not asked about. Only a
  separate user account stops that. What an agent puts in the environment of its own request (another
  home folder, the variables for tests) changes nothing: the person's own settings hold.
- **Redeye's screen permission is not for others to use.** macOS lets every process from inside
  `Redeye.app` record by Redeye's permission, whichever program started it. So the program in there is
  only the app: it takes no command that records, and what others can ask of it is a pick, which the
  person makes. The `redeye` command is a separate file outside the app, `~/.local/bin/redeye`, that
  records by the permission of the terminal or agent running it. Do not add that command itself to the
  Screen Recording list: other programs could then use it the way described here. **Up to 0.3.2 this was not so**, and
  those copies stay usable by any program for as long as macOS lists their permission: when you move to
  1.0.0, remove the old Redeye under System Settings, Privacy & Security, Screen & System Audio Recording.
- **Leaving windows out of the image** is a system feature on macOS (ScreenCaptureKit content
  filters). On Windows and Linux it has to be done by blacking out their rectangles in the frame.

## Order of work

1. App-side request channel (the single-instance channel the Linux app work adds), `redeye agent
   windows` and `capture --window`, the never list, the log.
2. The consent prompt and the capture flash; `pick` with a reason.
3. `redeye mcp`.
4. Text instead of pixels; reduced sizes.
5. Settings: an Agents section (the log, the lists).
