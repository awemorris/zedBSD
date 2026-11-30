# Using the Terminal

Status: how-to

Terminal is the desktop's VT100 terminal: a window of the Keiland desktop
whose tabs each run a shell on a pseudo-terminal. Its program is
[`userland/desktop/terminal`](../../userland/desktop/terminal). The same core
(emulator, tabs, menus and settings tab) is built as [mikuterm](mikuterm.md),
the Windows build whose tabs are SSH connections.

This guide covers the command line, the settings Terminal keeps, the settings
tab, tabs and menus.

## Start it

```sh
terminal [--display=NAME] [--font=PATH] [--fallback-font=PATH] [--font-size=PIXELS]
         [--columns=N] [--rows=N] [--command=COMMAND] [--token=NAME] [--timeout-s=N]
```

| Option | Meaning | Without it |
| --- | --- | --- |
| `--display=NAME` | the Wayland display | the session's display |
| `--font=PATH` | the font file the grid is drawn with | `terminal.font`, else `keiland-mono.ttf` |
| `--fallback-font=PATH` | the font for characters the first font lacks (CJK) | `terminal.fallback-font`, else `keiland-fallback.ttf` |
| `--font-size=PIXELS` | text size in pixels at 100 % | `terminal.font-size`, else 16 |
| `--columns=N`, `--rows=N` | the grid the window opens with (1 to 240, 1 to 100) | `terminal.columns`, `terminal.rows`, else 90 and 28 |
| `--command=COMMAND` | each tab runs `/bin/sh -c COMMAND` instead of an interactive `/bin/sh` | an interactive shell |
| `--token=NAME` | the name of the run in its log lines | `term` |
| `--timeout-s=N` | ends the run after N seconds | no limit |

An option on the command line wins over a kept setting for that run. The
default fonts are in the desktop's font directory (`/usr/share/fonts/`).

## Settings Terminal keeps

Terminal keeps its settings in the desktop settings (`libkeiland`'s
`kl_settings_*`) as the application's own keys, in
`~/.config/keiland/terminal.conf` (`name=value` lines). A key at its default
has no line.

| Key | Value | Default | Takes effect | Changed by |
| --- | --- | --- | --- | --- |
| `terminal.font-size` | pixels at 100 %, 8 to 32 | 16 | at once | View > Zoom, View > Text Size, the settings tab |
| `terminal.theme` | 0 dark, 1 light, 2 high contrast | 0 | at once | View > Theme, the settings tab |
| `terminal.ambiguous-wide` | 0 or 1: East Asian Ambiguous characters take two cells | 0 | at once | View > Treat Ambiguous-Width Characters as Wide, the settings tab |
| `terminal.copy-on-select` | 0 or 1: selected text is also put on the clipboard (it is always the primary selection) | 0 | at once | the settings tab |
| `terminal.font` | full path of the font file | `keiland-mono.ttf` | next start | the settings tab |
| `terminal.fallback-font` | full path of the fallback font | `keiland-fallback.ttf` | next start | the settings tab |
| `terminal.columns`, `terminal.rows` | the opening grid | 90, 28 | next start | the settings tab |
| `terminal.term` | the `TERM` each tab's shell gets | `xterm` | next tab | the settings tab |

A change marked "at once" is followed at once by the windows and tabs of the
Terminal that made it; another running Terminal reads the settings when it
starts. If a kept font cannot be opened at start (the file is gone), Terminal
falls back to `keiland-mono.ttf` and logs `ZTERM FONT font=refused`.

## The settings tab

Shell > Settings... (F12) opens the settings as a tab beside the others, or
selects it when it is open. F12 on the settings tab returns to the tab it was
opened from. A window has one settings tab. It is a page of libkeiland
widgets with a sidebar; Ctrl+Down shows the next pane, Ctrl+Up the previous
one, and Tab moves between a pane's controls.

| Pane | Setting | Takes effect | Kept in |
| --- | --- | --- | --- |
| Hosts | `~/.ssh/config`, one host at a time; Open in Text Editor for the rest | next `ssh` | `~/.ssh/config` |
| Appearance | text size, theme, ambiguous width | at once, as the View menu | `terminal.font-size`, `terminal.theme`, `terminal.ambiguous-wide` |
| Appearance | Font, Fallback font (a full path, or a file name in the font directory; checked to open), Columns, Rows | next start | `terminal.font`, `terminal.fallback-font`, `terminal.columns`, `terminal.rows` |
| Behavior | copy-on-select | at once | `terminal.copy-on-select` |
| Behavior | TERM | next tab | `terminal.term` |
| Keys | a new `ssh-ed25519` key, a key's public key, `~/.ssh/known_hosts` | at once | `~/.ssh/` |

A DisplaySink pane appears only in builds that provide the extended-display
feature (mikuterm on Windows); see [DisplaySink](../specs/displaysink.md).

Save keeps the fields that changed, in order. The first value refused is
named under the button with the reason, and the save stops there (earlier
fields stay kept). A font named without a directory is kept as its full path;
an empty field, or the default, removes the kept value. A note on the card
says whether the change applies "from the next start" or "from the next tab".

**Hosts pane.** Each `Host` of `~/.ssh/config` is shown as a form: Name, Host
address, Port, User, Command (`RemoteCommand`), Identity files and Port
forwarding (`LocalForward`, `RemoteForward`). Only the lines a change concerns
are rewritten. Save (Ctrl+S) refuses a changed line that the SSH client's
reader cannot use (an existing problem elsewhere in the file does not stop
it) and refuses to write over a file changed outside since it was read.
Revert (Ctrl+R) reads the file again. Open in Text Editor starts `textedit`
on `~/.ssh/config` (created empty with mode 0600 when missing); the pane picks
up the editor's changes on Revert or the next start. This is the file
zedBSD's `ssh` reads: forwarding lines are set up by each `ssh` to the host as
`-L` and `-R` are. A Command runs without a terminal unless `ssh` is given
`-t` or the host has `RequestTTY yes`, as with OpenSSH (mikuterm always
allocates one).

**Keys pane.** The key's file name in `~/.ssh/` defaults to `id_ed25519`. If a
key of that name exists, its public-key line and SHA256 fingerprint are shown
with Copy Public Key. Otherwise Comment (`user@host`), Passphrase and Again
create a new key: `~/.ssh/NAME` in OpenSSH's private key format (mode 0600;
with a passphrase it is encrypted with `aes256-ctr` under the `bcrypt` KDF)
and `~/.ssh/NAME.pub` (0644). `~/.ssh` is created with mode 0700 when
missing, and an existing file of either name is never overwritten. Each line
of `~/.ssh/known_hosts` is listed with a button that removes it after one
more confirmation.

## Tabs

| Action | Keys |
| --- | --- |
| New tab | Shell > New Tab, Ctrl+Alt+T, the titlebar's + |
| Close tab | Shell > Close Tab, Ctrl+Shift+W, the tab's close button; the shell is hung up, and closing the last tab ends Terminal |
| Next, previous tab | Ctrl+Tab and Ctrl+Page Down; Ctrl+Shift+Tab and Ctrl+Page Up (handled by the desktop's titlebar) |
| Settings | Shell > Settings..., F12 |

A window has at most ten tabs. A shell that exits closes its tab.
Shift+Page Up and Shift+Page Down scroll the tab's history.

## Menus

| Item | Shortcut |
| --- | --- |
| Shell > New Window | Ctrl+Shift+N |
| Shell > New Tab, Close Tab, Close Window | Ctrl+Alt+T, Ctrl+Shift+W, Ctrl+Shift+Q |
| Shell > Settings... | F12 |
| Edit > Copy, Paste, Select All | Ctrl+Shift+C, Ctrl+Shift+V, Ctrl+Shift+A |
| Edit > Find..., Find Next, Find Previous | Ctrl+Shift+F, Ctrl+Shift+G, Ctrl+Shift+H |
| View > Zoom In, Zoom Out, Normal Size | Ctrl+Alt++ (Ctrl+Alt+= too), Ctrl+Alt+-, Ctrl+0 |
| View > Text Size (Small, Medium, Large, Huge), Theme (Dark, Light, High Contrast) | none |
| View > Fullscreen | F11 |
| View > Treat Ambiguous-Width Characters as Wide | Alt+F11 |
| Session > Send Interrupt, Send End of File, Clear Screen, Reset Terminal | none |
| Help > About Terminal | none |

Zoom uses Control with Alt so that Ctrl+- and Ctrl+Shift+- (`C-_`, 0x1F,
Emacs' undo) reach the shell. The keypad's + and - zoom too. A desktop
without the System Menu gives the window no menus; F11 and F12 still work.

mikuterm adds Session > Disable Input Method, Session > Forget Remembered
Passphrases and Shell > Open SFTP, and moves Fullscreen to Alt+Enter; see
[mikuterm](mikuterm.md#menus-and-keys).
