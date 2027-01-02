# Session Management and Graphical Login

Status: current

This document describes the session architecture of zedBSD, the operation of
the session manager (`sessiond`), user authentication, desktop lifecycle, and
automatic fallback mechanisms.

---

## 1. Architectural Role of `sessiond`

In zedBSD, [`sessiond`](../../userland/desktop/sessiond/main.c) is the system's
graphical session manager. It runs as root and replaces the traditional text
console `getty` when graphical login is enabled (`login=graphical` in boot
parameters).

### Design Principles

1. **Zero Drawing / Minimal Attack Surface**:
   `sessiond` does not render pixels, decode image files, or parse TrueType fonts.
   All graphical rendering is delegated to the unprivileged greeter or user
   compositor.
2. **Strict Privilege Separation**:
   - The login greeter runs under a dedicated, unprivileged system account (`_greeter`).
   - The user desktop session runs strictly under the authenticated user's UID/GID.
   - `sessiond` retains root privileges only to manage PAM/shadow authentication,
     allocate terminal/seat devices, adjust process limits, and orchestrate
     power management actions.
3. **Deterministic Fallback**:
   If graphical display hardware fails, crashes repeatedly, or cannot be claimed,
   `sessiond` restores the text console and drops into a text login `getty`.

---

## 2. Session Lifecycle and State Machine

```
              +------------------------------------+
              |          System Boot (init)        |
              +------------------------------------+
                                |
                                v
              +------------------------------------+
              |           Start sessiond           |
              +------------------------------------+
                                |
             +------------------+------------------+
             |                                     |
    [Autologin Configured]                [Standard Boot]
             |                                     |
             v                                     v
+--------------------------+          +--------------------------+
|  User Session (Bypass)   |          |  Greeter Phase           |
|  /etc/keiland/session    |          |  /usr/bin/wayland --greeter  |
+--------------------------+          +--------------------------+
             |                                     |
             |                                     | Authentication
             |                                     | Success
             |                                     v
             |                        +--------------------------+
             +----------------------->|  User Desktop Session    |
                                      |  /etc/keiland/session    |
                                      +--------------------------+
                                                   |
                         +-------------------------+-------------------------+
                         |                                                   |
                 [Clean Logout]                                       [Session Crash]
                         |                                                   |
                         v                                                   v
            +--------------------------+                        +--------------------------+
            |  Restart Greeter Phase   |                        |  Immediate Restart       |
            |  (Return to Login Screen)|                        |  (Restore Screen Lock)   |
            +--------------------------+                        +--------------------------+
                                                                             |
                                                                (>= 3 crashes in 2 mins)
                                                                             |
                                                                             v
                                                                +--------------------------+
                                                                |  Fallback to Greeter     |
                                                                +--------------------------+
```

Before the first greeter or automatic session of a boot, `sessiond` writes the
line that names the system (`kern.banner`, the line `getty` shows over its
prompt) on `/dev/console` and waits one second, so that a graphical start shows
which system it is. The mark `desktop-shown` tells the first one from a later
one. With `kmsg=quiet` the text console is not on the screen, and there is no
line and no wait. `SIGTERM` ends the wait.

Ctrl-C typed on the console in that second ends `sessiond` with 0 before any
greeter, and `init` starts the console's getty, as it does when the graphical
login cannot start, but without the line that says why. `sessiond` takes the
console's keys one by one and without signals only for that second and gives the
console its settings back in every case. A Ctrl-C typed earlier is not seen: the
terminal line discipline has no process to signal then and drops it. The mark
`desktop-shown` is made, so that a later `service start greeter` shows no line.

`sessiond` leaves two marks in `/run`. `desktop-shown` tells `init` not to wait
any longer: it is also made when the graphical login fails to start, and it
stays. `login-shown` says that the login screen or a desktop is on the display
now: it is made when one takes the display, kept as the same file while one is
there, and removed when none is left.

---

## 3. The Greeter Phase

When no automatic login is configured, `sessiond` initializes the greeter:

1. **Display Detection**:
   Checks whether `/dev/gpu0` is available. If the kernel indicates an ongoing
   GPU probe (`hw.gpu.attaching` sysctl), `sessiond` waits for up to 10 seconds
   for driver initialization to complete.
2. **Process Spawning**:
   `sessiond` creates a connected socketpair (`auth_fd`), drops privileges to the
   `_greeter` user, and executes `/usr/bin/wayland --greeter --auth-fd=<fd>`.
3. **Authentication Exchange**:
   - The greeter presents the list of users, avatar icons, and password fields.
   - When the user submits credentials, the greeter sends an authentication request
     message over `auth_fd`.
   - `sessiond` verifies the password against `/etc/shadow` using the system
     authentication routines.
   - Upon verification, `sessiond` sends an approval response. The greeter
     stays on the screen ("Starting session") until the new session is ready
     to take the display; `sessiond` then has it give the display back and
     end (section 4).

---

## 4. The User Session Phase

Once authenticated, `sessiond` launches the user's desktop environment:

1. **Environment & Seat Setup**:
   - Initializes environment variables (`HOME`, `USER`, `LOGNAME`, `SHELL`,
     `XDG_RUNTIME_DIR`). `sshd` gives `XDG_RUNTIME_DIR` to its own logins too
     while the directory is there and the user's alone, so that a command run
     over SSH (`displayctl`, for one) reaches the desktop.
   - Ensures `$XDG_RUNTIME_DIR` exists (`/run/user/<uid>`) with mode `0700` and
     user ownership. `sessiond` and `rdpd` share one rule for it
     (`userland/desktop/sessiond/runtime-dir.c`): `/run/user` must be root's and
     writable by no one else, the user's directory is made and opened by its name
     in it and never through a link, and it is accepted only when it belongs to the
     user or to root. The owner and the mode are set on the opened directory. When
     any step fails there is no session, and the system log says which step it was.
   - Root makes nothing inside `/run/user/<uid>`, because its names are the user's
     to change. `rdpd` makes the directory of one connection
     (`/run/user/<uid>/rdp-<pid>.XXXXXX`) after it has become the user, under a name
     that was not there before.
   - Opens an IPC control descriptor (`control_fd`) to monitor the session's readiness.
   - The input event nodes are not handed to the user. On a machine that boots
     with `login=graphical`, devfs makes them root's alone (mode `0600`) from the
     start, so they are so before `sessiond` runs and when a device is plugged
     in; `sessiond` opens them for the compositor that holds the seat and sets
     the same mode when it takes the seat.
   - What was opened before is taken back: the device the login screen is given,
     or a session that no login screen precedes (the automatic login, a session
     started again after a crash), is made that compositor's only open
     (`EVIOCREVOKEOTHERS`), so other processes that hold it open read nothing
     more. A session started from the login screen is not, as the two read side
     by side for a moment while the display is handed over; the login screen's
     own hand-over already revoked the others.
2. **Executing the Session Script**:
   - Switches UID, GID, and supplementary groups to the authenticated user.
   - Executes `/etc/keiland/session`, which starts `/usr/bin/wayland --session --control-fd=<fd>`
     alongside the desktop panel, notification daemon, and background services.
3. **Readiness Acknowledgment**:
   - The user compositor signals `READY` over `control_fd` once its display pipelines
     are established. `sessiond` then shuts down its side of the greeter's socket,
     waits for the greeter's `RELEASED`, and answers the session `GO`.
   - While it waits for `READY` and for `RELEASED`, `sessiond` keeps opening the
     input devices the compositors ask for on their seat sockets, so the session
     reads its keyboard and pointer while the greeter still reads its own.
   - `sessiond` does not wait for the greeter's process to end. The session's loop
     reaps it; one that has not ended after 10 seconds is sent `SIGTERM`, and
     3 seconds later `SIGKILL`. A session that ends first, and `sessiond` when it
     stops, wait for it.
   - A lock asked for on the login screen after `OK` (Super+L, the lid, a sleep)
     is sent by the greeter as `LOCKED`. `sessiond` then writes `LOCK` to the
     session before `GO`, so the session's first picture is its lock screen. A
     session that has not said `READY` is told as well.
   - If the session fails to report readiness within 60 seconds, `sessiond` considers
     the startup failed and triggers fallback recovery.
4. **Online Synchronization Daemons**:
   - Inside an active user session (never on the greeter or under `--testing`),
     the compositor starts and watches per-kind online synchronization daemons
     (`mailsync`, `calendarsync`, `cloudsync`) whenever at least one account
     enables that use, its background setting is enabled, or its local `held`
     marker exists, stopping them gracefully with `SIGTERM` (and `SIGKILL` after
     10 seconds) on logout or when no longer wanted.  The daemon of Remote
     Files, `remotefilesd`, is watched in the same way and is started by its
     `held` marker alone.
5. **Log Out**:
   - `sessiond` first starts a new greeter, then tells the session to quit
     (`QUIT`, answered by `RELEASED` within 5 seconds), and tells the greeter to
     take the display. The greeter shows at once, but its requests for the input
     devices are held, unread on its seat socket, until the session before has
     ended.
   - A session that has not ended 20 seconds after that is killed; one that
     still cannot be collected 3 seconds later is left behind.
   - What the session left is then ended: the process group, and every process of
     the user (not for root), asked with `SIGTERM`, killed with `SIGKILL` after
     2 seconds, and killed again until none is left, for up to 3 more seconds.
     This runs as the user in a child. Since the child has the user's identity,
     its report alone is not taken: when it says that none is left, `sessiond`
     counts the user's processes itself, as root. The child is run again (up to
     three times in all) when it does not say that none is left, or the count
     still finds one or cannot be taken. When none of the runs is confirmed, the
     log says how many processes are left.
   - The input devices are then opened for the greeter.
   - The longest these waits can take, after the display is released (at most
     5 seconds), is about 40 seconds: 20 + 3 seconds for the session's end, then
     17 seconds for three runs of the sweep (6, 4 and 4 seconds, and 1 second
     each to collect a run that had to be killed). The new greeter shows but has
     no input all that time, and while the sweep runs `sessiond` answers nothing
     else. This is reached only when the session hangs; an ordinary end takes
     far less.
6. **Stop** (`service stop greeter`, a shutdown or a reboot: `init` sends
   `SIGTERM` and, 5 seconds later, `SIGKILL`):
   - No more input devices are opened. In a session, the session is sent
     `SIGTERM`; one that has not ended after 2.5 seconds is killed and waited for
     0.5 seconds more. What it left is then ended by one run of the sweep, at
     most 1 second: `SIGTERM`, so that a program beside the session can write
     what it keeps, then `SIGKILL` to what is left after 0.7 seconds, confirmed
     by the count as at a Log Out.
   - The devices go back to the console. The event nodes become 0640 again only
     when nothing of a session before is left; otherwise they stay 0600 and the
     log says so. A `sessiond` killed before it could finish (a process stuck in
     the kernel) leaves them 0600.
   - On the login screen the devices go back before the greeter is ended.
7. **A session left running** (`sessiond` ended without its session, which
   still holds the display):
   - While a session runs, `sessiond` keeps its leader and its user in
     `/run/session-running` (`PID UID`, root's, mode 0600). `init` removes the
     file at each boot, so a record never names a process of an earlier boot.
   - A `sessiond` that finds the record at its start, before the automatic
     login and the login screen, signals the leader's group only when the
     process is still that leader (the ID is its session's and its process
     group's, and its user is the recorded one): `SIGTERM`, then after 20
     seconds `SIGKILL`, looked at again just before. The user's other processes
     are then ended as after a Log Out (not for root), whether or not the
     leader still ran. The session is then recorded as ended in utmpx,
     `networkd` is told that it closed, and the record is removed.
   - A `sessiond` told to stop meanwhile leaves the record for the next one.

---

## 5. Automatic Login (`autologin`)

zedBSD supports zero-interaction graphical login for embedded devices, kiosks,
or single-user workstations:

- **Configuration**:
  Specified in `/etc/keiland/autologin` containing the target username.
  Settings > Users, for an administrator, and the Installer set it; an empty
  file or none means the login screen.
- **Boot Flow**:
  `sessiond` directly reads `/etc/keiland/autologin`. If the user exists and the
  account is valid, `sessiond` skips the greeter phase and immediately launches
  `/etc/keiland/session` for that user.
- **Once in a Boot**:
  `sessiond` makes the mark `/run/autologin-done` before it reads the file, and
  makes it also when no account is named. A later `sessiond` of the same boot
  finds the mark and shows the login screen, and so does one that cannot make
  the mark. `init` removes the mark at each boot, because `/run` is a directory
  of the root file system and is kept over a restart. A Ctrl-C under the
  system's line leaves the turn to a later `service start greeter`.
- **What it opens**:
  No store derives its key from the sign-in password, so the online accounts,
  the saved passwords and Wi-Fi work as they do after a sign-in by hand. The
  screen lock, the return from sleep and Log Out still ask for a secret, but
  turning the computer off and on again brings up the desktop without passing
  the lock. The setting stays when the password is changed and goes when the
  user is removed; a locked or expired account is left at the login screen.
- **Fail-safe**:
  If the automatically logged-in session fails to claim the display or crashes
  within 60 seconds, automatic login is aborted and the system reverts to the
  standard greeter phase.

---

## 6. Fault Tolerance and Text Console Fallback

A key feature of `sessiond` is its ability to handle driver crashes or corrupt
display states without bricking the operating system.

### 6.1 Retry Rules & Exponential Backoff

If the greeter or user session exits unexpectedly before taking over the display,
`sessiond` applies the rules defined in `fallback-rules.c`:
- **Backoff Interval**: The delay between retry attempts increases exponentially
  from 1 second up to 16 seconds (giving hardware and GPU firmware time to recover).
- **Max Retries**: A maximum of 6 consecutive failures is permitted.
- **Maximum Time Horizon**: If 90 seconds elapse in continuous failure states,
  retries are halted.

### 6.2 Restoring the Text Console (`/dev/system`)

When `sessiond` exhausts its retry limit or detects that no display is present:
1. It issues a restore ioctl to `/dev/system`.
2. The kernel gives the display back to the text console when no display lease is
   left and the display driver confirms the boot framebuffer is shown again (the
   console is otherwise left off the display), clears any stuck boot splash, and
   restores kernel console messaging to the framebuffer or VGA text console.
   `sessiond` also sets the input event nodes that exist to group `wheel`, mode
   `0640`, the nodes of a console boot, and does the same when it is stopped.
   It sets `0600` again when it next takes the seat. A node made while the
   console has the screen still follows the boot parameter.
3. `sessiond` outputs a clear diagnostic line explaining why the graphical login
   was abandoned (e.g. `sessiond: graphical login unavailable: no display device`).
4. `sessiond` exits with code 0.
5. In response, `init` restarts the console `getty` service, providing the user
   with an interactive text login prompt.

### 6.3 User Session Crash Recovery

If an active user session crashes after it has successfully been running:
- `sessiond` treats it as a transient fault, not a failed boot.
- It immediately relaunches the session for the **same user** without showing
  the greeter.
- The session is started in locked state (`--locked`), preserving the user's
  security.
- If 3 crashes occur within a rolling 2-minute window, `sessiond` abandons
  the session and returns to the login greeter.
