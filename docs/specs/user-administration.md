# useradd, usermod and userdel

Status: specification

`useradd`, `usermod` and `userdel` add, change and remove people's accounts
from a terminal. They live in `/sbin` and only root runs them, directly or
through `sudo`. They are not set-user-ID.

Each command reads and writes no account file itself. It turns its options
into one request and passes it to `/usr/libexec/account-admin`, the program
that also carries out Settings > Users, so the terminal and Settings follow the
same rules: the same names, the same groups and the same protection of root,
the system accounts and the last administrator. The request format, the
checks and the effect of each change are in
[Account administration](../architecture/security.md#account-administration).
The programs are in [useradd](../../userland/base/useradd/main.c),
[usermod](../../userland/base/usermod/main.c),
[userdel](../../userland/base/userdel/main.c), the shared
[front end](../../userland/base/user-control/front.c) and
[account-admin](../../userland/base/account-admin/main.c).

The options follow the Linux shadow-utils commands of the same names, but only
a part of them is offered. POSIX defines no such utility.

## useradd

```text
useradd [-c COMMENT] [-g GROUP] [-G GROUP[,GROUP]] [-m | -M] [-s SHELL] [-u UID] NAME
```

| Option | Meaning |
| --- | --- |
| `-c COMMENT` | Display name (GECOS field): printable, no `:`, at most 64 bytes. Empty by default |
| `-g GROUP` | Primary group: `wheel`, `network` or NAME (the user's own group, the default) |
| `-G GROUP[,GROUP]` | Other groups: `wheel` and `network`, separated by `,` |
| `-m` | Make `/home/NAME` from `/etc/skel` (the default) |
| `-M` | Make no home |
| `-s SHELL` | Absolute path of an existing program; `/bin/sh` by default |
| `-u UID` | User ID from 1000 to 59999 that no user or group uses. By default one more than the highest ID ever given |

- The user always gets a private group with the same name and number, even
  with `-g`, so that `usermod -g NAME` can move the user back to it.
- The home is always `/home/NAME`. If it already exists (for example kept by an
  earlier `userdel`), the user is not added (status 12); remove the old home or
  use `-M`.
- The password is locked (`!` in `/etc/shadow`). Set it with `passwd NAME`.
  Until then the user cannot log in and does not count as an administrator.
- A user in `wheel` is an administrator.

## usermod

```text
usermod [-c COMMENT] [-g GROUP] [-G GROUP[,GROUP] [-a]] [-s SHELL] [-L | -U] NAME
```

At least one option is required.

| Option | Meaning |
| --- | --- |
| `-c COMMENT` | Set the display name |
| `-g GROUP` | Set the primary group: `wheel`, `network` or NAME |
| `-G GROUP[,GROUP]` | Replace the user's groups (`wheel`, `network`); `-G ''` removes the user from all |
| `-a` | With `-G`: add to the groups instead of replacing them |
| `-s SHELL` | Set the shell |
| `-L` | Lock the password (put `!` before the hash) |
| `-U` | Unlock the password. Refused when no password is behind the lock (a user from `useradd` with no password yet); use `passwd NAME` |

`-L` and `-U` are not taken together. Not offered: renaming (`-l`), changing
the user ID (`-u`) or home (`-d`, `-m`), and expiry (`-e`, `-f`). `passwd NAME`
replaces the whole hash and so also unlocks a locked password.

An expiry day written in `/etc/shadow` by hand is honored: from that day on the
account cannot log in, by any program or method, and cannot use `sudo`. Its cron
and `at` jobs still start. None of these commands changes the field; emptying it
lets the account in again. An empty field, 0 or a negative number is no expiry.
A field that is not a decimal number (a date, or a number with a blank after it)
counts as expired.

When the only administrator has expired, nobody can use `sudo` to empty the
field. Empty it, or make another user an administrator, before the day. After
it, use one of these:

- Start from the installation medium and, in a terminal as root, mount the
  installed system's root partition (`mount -t ufs PARTITION DIRECTORY`) and
  empty the eighth field of the user's line in its `etc/shadow`.
- Add the line `init=/bin/sh` to `zedbsd.cfg` on the boot partition from any
  computer (on a Raspberry Pi, add the word to the line in `cmdline.txt`). The
  machine starts a root shell with the root file system mounted. Empty the field
  in `/etc/shadow`, take `init=/bin/sh` out again, run `sync`, and switch the
  power off and on. `reboot` needs `init`, which does not run there.
- On a PC with the amd64 UEFI loader, type `boot init=/bin/sh` at the `ok`
  prompt of the boot menu's command line instead: the same shell for one start,
  with no line to take out afterwards
  ([boot and storage](../howto/boot-and-storage.md#the-first-screen-and-the-menu)).

`shadow(5)` has the commands.

## userdel

```text
userdel [-r | -f] NAME
```

Removes the lines of NAME in `/etc/passwd`, `/etc/shadow` and `/etc/passkey`,
the name in every group, the user's own group (unless another user has it as
primary group or it has other members), the user's cron table and `at` jobs,
and `/etc/keiland/autologin` when it names the user.

| Option | Meaning |
| --- | --- |
| `-r` | Also remove `/home/NAME` when the user owns it. Another file system mounted inside it is not touched |
| `-f` | Remove the user even while the user has a running process |

`-r` and `-f` are not taken together: a running program could keep writing in
the home while it is removed.

## Protection

None of the commands changes root or a system account (user ID below 1000),
and none makes a change that would leave no administrator who can log in when
there was one. An administrator who can log in is in `wheel`, has a login
shell, has a password that is set and not locked, and has an account that has
not expired. A user ID is never given twice, and a removed user's ID is not
reused. Every change is logged to syslog (`auth`) with the user who ran `sudo`.

## Exit status

The statuses follow shadow-utils where it has one for the same case. A message
on standard error says what happened.

| Status | Meaning |
| --- | --- |
| 0 | Done |
| 1 | Refused or failed: not run by root, root or a system account, the last administrator, no password to unlock, the account files could not be changed |
| 2 | Usage: unknown option, missing or extra name, options that are not taken together |
| 3 | A value outside its rules: name, display name, shell, user ID, groups |
| 4 | The user ID is used by a user or a group |
| 6 | The user does not exist |
| 8 | The user has a running process (`userdel` without `-f`) |
| 9 | The name is used by a user or a group |
| 12 | The home already exists, or the user was added but the home could not be made |
