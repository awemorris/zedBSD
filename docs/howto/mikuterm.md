# Using mikuterm

Status: how-to

mikuterm (Micro Unicode Terminal) is zedBSD's [Terminal](terminal.md) built
as a portable Windows program whose tabs are SSH connections. The terminal
core, libkeiland's Windows layer, libtruetype, libcrypto and zedBSD's
own SSH client ([`userland/base/ssh`](../../userland/base/ssh)) are linked
into one `mikuterm.exe`. The program is in
[`apps/terminal/win32`](../../apps/terminal/win32); the code shared with its
Linux and Android builds is in [`apps/terminal/common`](../../apps/terminal/common).
Connecting to WSL has its own guide: [mikuterm and WSL](mikuterm-wsl.md).

## What you need

- Windows 10 version 1903 or later (the manifest's UTF-8 code page needs it),
  x64 or ARM64. Drawing is on the processor through GDI; no GPU driver is
  needed.
- No installation. Unpack the ZIP anywhere you can write. mikuterm uses no
  registry entry, no `%APPDATA%` and no administrator rights; it reads and
  writes only its own folder.
- Build: CMake in `apps/terminal/win32` with llvm-mingw (toolchain files
  under `cmake/`); the `zip` target makes the ZIPs.
- A Linux build (`apps/terminal/linux`) is a Wayland program with the same
  tabs. Its folder is `$XDG_CONFIG_HOME/mikuterm`. It has no WSL row, and it
  has `[l] Login Shell`.

## The folder

The folder is the directory `mikuterm.exe` is in (found from the program's
own path, not the current directory).

| Path | Written by | Contents |
| --- | --- | --- |
| `mikuterm.exe`, `README.txt` | the ZIP | the program and its guide |
| `config/mikuterm.conf` | you, and the settings tab | the settings (next section); the ZIP has a commented sample |
| `config/state.conf` | mikuterm | what the View menu, settings tab and SFTP tab changed at once |
| `ssh/config` | you, and the settings tab | the hosts, in `ssh_config(5)` form |
| `ssh/id_ed25519` | you, or the settings tab's Make Key | the default private key |
| `ssh/known_hosts` | mikuterm | the host keys you accepted |
| `rdp/hosts` | you | RDP hosts (optional) |
| `rdp/known_hosts` | mikuterm | the RDP server certificates you accepted |
| `fonts/` | you | your fonts, found before `share/fonts/` |
| `share/fonts/`, `share/licenses/` | the ZIP | the fonts (`keiland-mono.ttf`, `keiland-fallback.ttf`, `keiland-fallback-mono.ttf`, and others) and their licences |

mikuterm shows a path with `/` between folders: a file of the folder by its
path inside it (`ssh/known_hosts`), any other file by its whole path
(`C:/Users/me/known_hosts`). Windows accepts `/` and `\` alike.

If the folder cannot be written, mikuterm still runs. The View menu's choices
are not kept, and a host key you accept holds for that connection only (the
tab says so).

## `config/mikuterm.conf`

One `Keyword value` (or `Keyword=value`) per line. Keywords are case
insensitive, `#` starts a comment, and a value in double quotes may contain
spaces. The first line of a keyword counts. A line that cannot be used is
named in the first tab (`line N: why`) and skipped; the rest still applies.

| Keyword | Value | Default |
| --- | --- | --- |
| `Font` | a font file in `fonts/` or `share/fonts/`, or a full path | `keiland-mono.ttf` |
| `FontFallback` | the font for characters `Font` lacks | `keiland-fallback.ttf` |
| `FontSize` | pixels at 96 dpi, 8 to 32 | 16 |
| `Columns`, `Rows` | the opening grid (1 to 240, 1 to 100) | 90, 28 |
| `Theme` | `dark`, `light`, `contrast` | `dark` |
| `AmbiguousWide` | `yes`, `no`: East Asian Ambiguous characters take two cells | `no` |
| `Term` | the `TERM` sent to the host | `xterm-256color` |
| `Connect` | the host the first tab connects to (a `Host` of `ssh/config`, or `[user@]host[:port]`) | none: the first tab lists the hosts |
| `CopyOnSelect` | `yes`, `no`: selected text also goes to the clipboard | `yes` |
| `ConnectTimeout` | seconds for the TCP connection, 0 for no limit (`ssh/config`'s value wins) | 15 |
| `WslPort` | port of a WSL distribution's own sshd when `ssh/config` has no `Host wsl-NAME` for it | 22 |
| `X11Scale` | `auto` or a percent from 100 to 400 in steps of 25: the size of remote X pixels | `auto` |
| `X11Render` | `auto` (Vulkan where available, else the processor) or `cpu` | `auto` |
| `X11PrimaryToClipboard` | `yes`, `no`: what an X program selects also goes to the Windows clipboard | `no` |
| `Sftp` | `yes`, `no`: allow an SFTP browser tab on an SSH connection (`no` sends `no-more-sessions@openssh.com`, so no second session channel can be opened) | `yes` |
| `SftpPreserveTimes` | `yes`, `no`: keep modification times on SFTP transfers | `yes` |
| `SftpShowHidden` | `yes`, `no`: show dot-files in SFTP listings | `yes` |
| `RdpPort`, `RdpResize` | port (1 to 65535) and `yes`/`no` for RDP connections | 3389, `yes` |

A full path for `Font` and `FontFallback` starts at a drive (`C:/...`) or a
server (`//server/share/...`). Anything else, including a path from the root
of the current drive, is a name in `fonts/` or `share/fonts/`.

Arabic, Hebrew, Thai and Hangul characters that `Font` lacks are drawn from the
program's fonts of those scripts in `share/fonts/`, then from `FontFallback`;
a `FontFallback` of your own (not the program's `keiland-fallback.ttf`) comes
first. Signs and other letters neither has are drawn from the program's other
fonts.

`config/state.conf` has the same form and keeps what the View menu, the
settings tab and the SFTP tab choose at once: `FontSize`, `Theme`,
`AmbiguousWide`, `CopyOnSelect`, `SftpShowHidden`, `HideX11Keyboard` and
`SftpSplit` (the SFTP folder pane's width). Its values win over
`mikuterm.conf`; delete it to return to `mikuterm.conf`.

The settings tab writes the other keywords into `mikuterm.conf` itself. It
replaces the first line of a keyword, keeps every other line and comment,
appends a keyword that has no line, and removes the line when the value is
emptied. A value is checked as the file would be read before it is written.

## `ssh/config`

The file is read by the same parser as zedBSD's `ssh`, so its rules are
those of that client. `Host` patterns (`*`, `?`, `!`) select the lines that
apply. The names without a pattern character are the list a new tab shows.

- Acted on: `Host`, `HostName`, `User`, `Port`, `IdentityFile`,
  `StrictHostKeyChecking` (`yes`, `no`, `ask`, `accept-new`, `off`),
  `UserKnownHostsFile`, `GlobalKnownHostsFile`, `BatchMode`,
  `ConnectTimeout`, `ServerAliveInterval`, `ServerAliveCountMax`,
  `PasswordAuthentication`, `PubkeyAuthentication`, `LogLevel`,
  `ForwardX11`, `ForwardX11Trusted`, `ForwardX11Timeout`, `LocalForward`,
  `RemoteForward`, `GatewayPorts`, `ExitOnForwardFailure`,
  `ClearAllForwardings`, `RemoteCommand`, `ProxyCommand`, `IgnoreUnknown`,
  and mikuterm's own `X11RootWindow` and `X11WindowTabify` (below). The
  client also reads `UseRDP` and `RDPPort` (marks a host as an RDP host).
- `RequestTTY` is read and checked but changes nothing: a tab is a terminal,
  so mikuterm always requests one, for `RemoteCommand` too.
- `SessionType none` is read but refused (the tab says it is not supported).
- Accepted only with a value that changes nothing: `HashKnownHosts no`,
  `ForwardAgent no`, `Compression no`, and similar.
- Anything else, including `Match`, `Include` and `ProxyJump`, is an error:
  the tab shows `ssh/config: line N: ...` and does not connect. A
  `~/.ssh/config` copied from Linux may need such lines removed. A file that
  OpenSSH also reads can put `IgnoreUnknown X11RootWindow,X11WindowTabify`
  before the first `Host`.

**Paths.** `~/.ssh/X` means `<folder>/ssh/X`; `~/X` means `<folder>/X`; a
bare `X` or `dir/X` is in `ssh/`; `C:/...` and `//server/share/...` are used
as written; any other `/...` names no file on Windows (`/dev/null` keeps
nothing). The defaults are `IdentityFile ~/.ssh/id_ed25519` and
`UserKnownHostsFile ~/.ssh/known_hosts`; `/etc/ssh/ssh_known_hosts` names no
file here.

**Keys and algorithms.** Keys are `ssh-ed25519` in OpenSSH's private key
format, in the clear or encrypted as `ssh-keygen` writes it (`aes256-ctr`
with the `bcrypt` KDF); other ciphers are passed over. Key exchange is
`mlkem768x25519-sha256`, then `curve25519-sha256`; host key `ssh-ed25519`;
cipher `chacha20-poly1305@openssh.com`; strict key exchange is required.
Authentication tries the keys, then the password. keyboard-interactive and
agents are not supported.

### Port forwarding and `RemoteCommand`

`LocalForward` and `RemoteForward` forward TCP ports as OpenSSH's `-L` and
`-R` do:

```
Host db
    HostName server.example.org
    LocalForward 8080 127.0.0.1:80
    RemoteForward 9000 localhost:3000
```

- `LocalForward [address:]port host:hostport`: mikuterm listens on this PC.
  Without an address it listens on the loopback addresses only; with
  `GatewayPorts yes`, or the address `*`, it listens on every address.
- `RemoteForward [address:]port host:hostport`: the server listens on `port`
  (its sshd's `GatewayPorts` decides what is allowed) and connections come to
  `host:hostport` as this PC reaches it. Port 0 lets the server choose.
- `ExitOnForwardFailure yes` ends the connection when a forwarding cannot be
  set up; `ClearAllForwardings yes` drops them all.
- Forwardings start after login and last as long as the connection. If the
  shell ends while forwarded connections remain, the connection stays until
  they end (the tab says so); close the tab to end them. Each tab has its
  own forwardings, so a second tab with the same `LocalForward` cannot bind
  the same port.
- Failures show OpenSSH-like lines (`bind [127.0.0.1]:8080: Address already
  in use`, `Could not request local forwarding.`, `Warning: remote port
  forwarding failed for listen port 9000`, `Allocated port N for remote
  forward to ...`). `DynamicForward` (SOCKS) and Unix-socket forwarding are
  not supported.
- Listening on every address may make Windows Defender Firewall ask whether
  mikuterm may accept connections.

`RemoteCommand` runs that command instead of the shell, on a terminal. It
accepts OpenSSH's tokens (`%%`, `%h`, `%n`, `%k`, `%p`, `%r`, `%u`, `%d`,
`%l`, `%L`, `%j`); `%C`, `%i`, an unknown token or a trailing `%` stop the
connection with a message.

### Remote X programs

`ForwardX11 yes` shows the host's X11 programs as windows on the PC through an
X server mikuterm runs for the connection (the folder's `README.txt` has the
steps; the host's sshd needs `X11Forwarding yes` and `xauth`).

- `X11WindowTabify yes` opens each top-level window of the host's programs as
  a tab of mikuterm's window (titled `[host] title`). Dialogs, menus, tooltips
  and shaped windows stay windows of their own. Closing the tab asks the
  program to close the window.
- `X11RootWindow WxH` (320x200 to 7680x4320) draws the whole X screen in one
  window of that size, for a remote desktop (start a window manager there).
- The X server offers no GLX, so programs that draw with OpenGL through it do
  not show. GTK 4 programs are faster over a network with
  `GSK_RENDERER=cairo` on the host.

### `ProxyCommand` and GitHub Codespaces

`ProxyCommand COMMAND` reaches the host through a program that mikuterm's
connection is piped to (`none` disables it). The tokens are `%h`, `%n`, `%p`,
`%r` and `%%`. Unlike OpenSSH, no shell runs the command: its first word is
the program (a quoted path, a Windows path, or a name looked up in `PATH`),
and pipes, redirections, `&&` and `%NAME%` are not read. The program runs
without a console window in a job that ends with the connection or the tab.
The key files are read after the server's first bytes arrive, so a command
may create the key it hands the server. On Linux the line is split like a
simple POSIX command and any pipe, list, redirection or expansion is an
error.

The `[c] GitHub Codespaces` row uses GitHub CLI (`gh codespace list`, then
`gh codespace ssh -c NAME --config`) and connects through the settings gh
writes (its `User`, `IdentityFile`, a `ProxyCommand` running `gh codespace
ssh --stdio`, and host key checking off). Your `ssh/config` settings for the
generated `Host` (`cs.NAME.BRANCH`, so `Host cs.*` works) come first.

## Tabs and the launch screen

A new tab (Shell > New Tab, Ctrl+Alt+T) shows the launch screen; the first
tab connects to `Connect` directly when it is set. A window has at most ten
tabs, the settings tab included. A tab's title is its connection number and
`mikuterm` until the host sets one.

| Keys | Tab |
| --- | --- |
| Ctrl+Alt+1 to Ctrl+Alt+9, Ctrl+Alt+0 | the tab at that place, counted from the left (0 is the tenth) |
| Ctrl+Alt+Page Up, Page Down | the previous and next tab, wrapping |

The digits are the top row's. These keys use the left Alt only and never
reach the host; the right Alt (AltGr) still types its characters. When the
tabs do not fit, the tab bar scrolls (arrows, wheel) and a button lists the
tabs out of sight.

```
MikμTerm 0.1.0

Hosts:
 [1] me@server
 [2] backup
 [h] Host
 [w] WSL
 [c] GitHub Codespaces
 [r] RDP
 [n] DisplaySink (Display Mode)
 [x] Settings

>>> me@server
```

- The first line is the program's name and version; notices about
  `mikuterm.conf` problems appear under it.
- `Hosts:` lists the `Host` names of `ssh/config` that have no `*`, `?` or `!`
  (each once, at most 32), numbered from 1 and shown as `USER@NAME` when the
  host gives a `User`; an RDP host carries an `(RDP)` note. Then come
  `[h] Host`, `[w] WSL`, `[c] GitHub Codespaces`, `[r] RDP`,
  `[n] DisplaySink (Display Mode)` and `[x] Settings`. On Linux `[l] Login
  Shell` replaces `[w] WSL`; a Flatpak build runs no program of the computer,
  so it has no Login Shell, `ProxyCommand` or Codespaces.
- Up and Down choose a row. While the `>>> ` line holds a row's text, the
  row's key chooses it; any other character starts a line typed by hand.
  Backspace and Ctrl+U edit it, and Escape puts the chosen row's text back.
- Enter opens the chosen row. A typed line is a host as `[user@]host[:port]`
  (an IPv6 address in brackets) or a `Host` of `ssh/config` by name. A name
  that starts with a digit, `w`, `c` or `x` is typed after Ctrl+U.
- `[x] Settings` opens the settings tab beside this one. Ctrl+C or Ctrl+D
  closes the tab.
- `[w] WSL` lists the WSL distributions (`wsl.exe -l -q`), starts the chosen
  one and connects to its sshd; see [mikuterm and WSL](mikuterm-wsl.md).
- `[c] GitHub Codespaces` lists your codespaces (needs `gh` and a prior
  `gh auth login`); a stopped codespace starts when chosen.
- `[r] RDP` and `[n] DisplaySink (Display Mode)` open RDP and
  [DisplaySink](../specs/displaysink.md) connections; they are not covered
  further here.

### Questions the tab asks

Questions are answered on a line of the tab. Backspace and Ctrl+U edit,
Enter answers, and Ctrl+C or Ctrl+D gives the question up. They follow
OpenSSH's `ssh`.

| When | The tab shows | Answer |
| --- | --- | --- |
| No `User` for the host | `login as: ` | a name |
| Unknown host key (`StrictHostKeyChecking ask`) | `The authenticity of host 'NAME (ADDRESS)' can't be established.`, the `ED25519` SHA256 fingerprint, `Are you sure you want to continue connecting (yes/no/[fingerprint])? ` | `yes` or the fingerprint trusts and keeps it; `no` or nothing refuses |
| The server would take an encrypted key | `Enter passphrase for key 'FILE': ` with a box `Remember the passphrase until you sign out of Windows` (Tab switches it), up to three tries | the passphrase (not shown); nothing or Ctrl+C passes the key over |
| The server asks for a password | `USER@HOST's password: `; `Permission denied, please try again.` after a refusal | the password (not shown) |
| The host's key changed | the `WARNING: REMOTE HOST IDENTIFICATION HAS CHANGED!` frame, the offending file and line | none: refused |
| The key is on an `@revoked` line | the `REVOKED HOST KEY DETECTED!` frame | none: refused |
| Unknown key with `StrictHostKeyChecking yes` or `BatchMode yes` | `No ED25519 host key is known for NAME and you have requested strict checking.` | none: refused |

`NAME` is the host as known_hosts names it (`host`, or `[host]:port` for a
port other than 22, in lower case).

While a question asks for a secret the input is not echoed and the input
method is off. A password asked by a program on the host (`sudo`, `su`)
cannot be told from other input; Session > Disable Input Method (Ctrl+Shift+I)
turns the input method off until you turn it on again.

A passphrase accepted with the box checked is kept in Windows' Credential
Manager as a generic credential named `mikuterm:passphrase:` plus the key
file's path, for the logon session only (held in memory, never written to
disk, gone at sign-out). Session > Forget Remembered Passphrases deletes
every credential of mikuterm's. Nothing else of yours is read or changed.

A connection that ends normally closes its tab. One that fails shows why and
`Press Enter to connect again (Ctrl+C closes the tab).`

### known_hosts

- Read: your file and the global one, in OpenSSH's format. Lines whose names
  are hashed (`|1|...`) cannot be matched and are skipped, so a host known
  only by a hashed line is asked about again. `@cert-authority` lines are
  skipped; `@revoked` lines are honoured.
- Written: when you accept a key (or `StrictHostKeyChecking` is `accept-new`
  or `no`), one line `NAME ssh-ed25519 KEY` is appended, never hashed
  (`HashKnownHosts yes` is an error). The tab shows `Warning: Permanently
  added 'NAME' (ED25519) to the list of known hosts.` A missing file is
  created.
- If the file cannot be written, the tab says `Failed to add the host to the
  list of known hosts (FILE).` and the key is trusted for that connection
  only. `UserKnownHostsFile /dev/null` reads and keeps nothing.
- A changed key is never replaced from the tab: delete the line the warning
  names (the settings tab's Keys pane can remove it).

RDP connections check the server's TLS certificate before recalling or asking
for a password, and keep accepted self-signed or private certificates in
`rdp/known_hosts` (one `host:port sha256:<64 hex digits>` line per server, with
IPv6 addresses in brackets as `[address]:port`). Certificates trusted by the
system's authorities are accepted without prompting; otherwise an unknown
certificate shows its SHA-256 fingerprint and asks `yes`, `no`, or the
fingerprint (ignoring spaces and case) before saving it, while a changed
certificate warns with the offending line number and refuses the connection
until you remove that line from `rdp/known_hosts`. If `rdp/known_hosts` exists
but cannot be read, mikuterm refuses to connect; if it cannot be written after
you accept a new certificate, mikuterm warns and trusts it for that connection
only.

## The settings tab

Shell > Settings... (F12) opens the settings tab, or selects it if it is
open; F12 on it returns to the tab it came from. `[x] Settings` on the launch
screen does the same. It is the page described for [Terminal](terminal.md),
with these differences: files live in the folder (`ssh/`, `config/`), and the
panes cover mikuterm's keywords.

| Pane | Setting | Takes effect | Kept in |
| --- | --- | --- | --- |
| Hosts | `ssh/config`, one host at a time; Open in Text Editor | next connection | `ssh/config` |
| Appearance | text size, theme, ambiguous width | at once | `config/state.conf` |
| Appearance | `Font`, `FontFallback`, `Columns`, `Rows` | next start | `config/mikuterm.conf` |
| Behavior | copy-on-select | at once | `config/state.conf` |
| Behavior | `Term`, `ConnectTimeout`, `WslPort`, `X11Scale`, `X11Render`, `X11PrimaryToClipboard`, `Sftp`, `SftpPreserveTimes` | next connection | `config/mikuterm.conf` |
| Behavior | `Connect` | next start | `config/mikuterm.conf` |
| Keys | a new key, a key's public key, `ssh/known_hosts` | at once | `ssh/` |
| DisplaySink | the extended-display feature | | not covered here |

The Hosts form adds the X11 keywords (`ForwardX11`, `ForwardX11Trusted`,
`ForwardX11Timeout`, `X11RootWindow`, `X11WindowTabify`) to the fields
described for Terminal. A value that an earlier block of the file already
sets for the host is marked `Overridden by line N`. Only the lines a change
concerns are rewritten, keeping spelling, indentation and comments. Save
(Ctrl+S) writes nothing when a changed line cannot be read, and refuses a
file changed outside since it was read; Revert (Ctrl+R) reads it again. Open
in Text Editor opens `ssh/config` in the editor Windows has for it.

The Keys pane makes an `ssh-ed25519` key with the system's random generator
(`BCryptGenRandom`). It writes `ssh/NAME` (OpenSSH format, `aes256-ctr` and
`bcrypt` with a passphrase, readable only by you through its access list) and
`ssh/NAME.pub`, and never overwrites an existing file. The X11 settings and
the connection-only settings (`ConnectTimeout`, `WslPort`, `Connect`) exist
in mikuterm only: zedBSD's `ssh` does not forward X11.

## Menus and keys

mikuterm has Terminal's menus with these differences:

| Item | Shortcut | Note |
| --- | --- | --- |
| Session > Disable Input Method | Ctrl+Shift+I | checked while the input method is off |
| Session > Forget Remembered Passphrases | none | clears Credential Manager entries of mikuterm |
| View > Fullscreen | Alt+Enter | not F11 |
| Shell > Open SFTP | Ctrl+Shift+O | SFTP browser tab for the active SSH connection |
| Shell > Open File in vi... | Ctrl+Shift+E | present in the menu (purpose not described here) |
| Shell > New Window | Ctrl+Shift+N | starts another `mikuterm.exe` |

F1 to F11 reach the host (htop and mc use F10 and F11); F12 opens the
settings; Alt+F11 toggles Treat Ambiguous-Width Characters as Wide. Zoom is
Ctrl+Alt++ and Ctrl+Alt+-, so Ctrl+- and Ctrl+Shift+- reach the host. On a
layout whose AltGr types a character on those keys, Ctrl+Alt with the key
types the character.

## SFTP

When `Sftp` is `yes`, Shell > Open SFTP (or Open SFTP in a terminal tab's
context menu) opens an SFTP browser tab on a logged-in connection without
authenticating again. mikuterm opens a second session channel on the same
connection and requests the `sftp` subsystem (SFTP version 3). One SFTP tab
per connection. It is unavailable when `Sftp` is `no`, and for accounts
restricted to `ForceCommand internal-sftp`. If the shell exits while the SFTP
tab is open, the connection stays until the SFTP tab closes; closing the
terminal tab ends both. Closing a tab or window during transfers asks for
confirmation.

- Layout: a folder tree on the left (resizable) and a detailed list on the
  right (Name, Size, Modified, Perm.; click a header to sort). The top bar has
  Back, Forward, Up, an editable path bar (Ctrl+L), Refresh (F5) and New
  folder.
- Keys: Enter or double-click opens a folder; Backspace or Alt+Up goes up;
  F2 renames; Delete deletes recursively after showing the item count (a
  symlinked folder loses only the link); Ctrl+A selects all. The right-click
  menu offers Download, New folder, Rename, Delete, Copy path, Refresh and
  Show hidden files.
- Download saves into the Windows Downloads folder through a temporary file
  (`.NAME.mikuterm-part`) that replaces the target when complete, so a
  cancelled download keeps the original. If the target exists you choose
  Overwrite, Skip, Overwrite all, Skip all or Cancel. Unix execute bits are
  not kept.
- Dragging selected items to Explorer or the desktop offers them as virtual
  files; a drop target that reads synchronously is refused above a size
  limit, with advice to use Download. Entries whose names Windows cannot
  hold (reserved names, `: * ? " < > |`, trailing dot or space) are skipped
  and reported.
- Upload is a drag from Explorer onto the list or a folder; an existing
  remote file asks first, and local symlinks and junctions are not followed.
  Dropping files onto a terminal tab is not accepted. Dragging within the tab
  onto a folder renames (moves) and refuses an existing name.
- `SftpPreserveTimes` copies modification times on upload and download. A
  transfer bar shows progress, speed, time left and the queue, with Cancel
  and Cancel all.

## Licences

`mikuterm.exe` is under the zlib licence. The fonts in `share/fonts/` carry
their authors' licences (SIL Open Font License 1.1, Apache License 2.0 and
others), each in `share/licenses/`. The East Asian width table derives from
the Unicode Character Database.
