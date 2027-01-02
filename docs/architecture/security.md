# Security design

This document records where zedBSD and Keiland draw their privilege
boundaries and why. It covers account administration, the authentication of
the graphical login, and the processes that read a PDF for the browser and PDF
Viewer and pictures for the desktop's programs. Later sections will cover the
other privileged paths.
The secrets of external online accounts and the programs' named secrets are
held by the account daemon; see [Online accounts](online-accounts.md).

## Principles

- **The desktop holds no privilege.** The compositor, Settings and the other
  Keiland programs run as the logged-in user. An action that needs root goes
  through a small privileged program whose whole job is that action, and that
  program checks the request itself. It never trusts the caller.
- **A privileged program is small and has one job.** It reads a fixed request
  format, checks the caller and the request, does the work and exits. There
  is no general command channel and no shell.
- **The administrator proves presence.** A change to the accounts needs the
  administrator's own password at the time of the change. The desktop's
  account changes ask every time; [`sudo`](#sudo) remembers the password for
  five minutes (or as long as `/etc/sudoers` says) on the terminal, or for the
  parent process, it was given at, and a `NOPASSWD:` rule of that file asks for
  none.
  A change to a system setting that touches no account (the login screen's
  language, the time zone) needs the administrator's allowance in the
  compositor's own dialog: an admin action with `wheel consent`, which
  starts `account-admin` as root only after a member of `wheel` pressed
  Allow. A logged-in session alone is not enough, because an unlocked,
  unattended session must not be able to create accounts.
- **Administrators are the wheel group.** A user is an administrator when
  `wheel` is the user's primary group or names the user. root is not managed
  from the desktop.
- **Every privileged request is logged** to syslog's `auth` facility with the
  caller, the operation and the result. Passwords and hashes are never logged.
- **The kernel log is for the superuser.** A fault record holds words of the
  failing program's stack, and drivers log kernel addresses. So
  `kern.msgbuf`, which `dmesg` reads, answers only the superuser, and
  syslogd creates its copies of the log with mode 0640.
- **System files are replaced atomically.** A reader sees the old file or the
  new one, never a part (see [Shared account core](#shared-account-core)).

## Account administration

### What it covers

An administrator can do the following from Settings > Users:

- add a user, with a name, a display name, a password, a PIN and an
  administrator switch; the new user is also put in the `video` group, whose members may
  open the GPU and so start the desktop from a console login (`useradd`
  puts only the groups it is given);
- remove a user, keeping the home directory by default;
- reset another user's password;
- add a user to or remove a user from the `wheel` and `network` groups;
- choose the one account that is signed in by itself when the computer
  starts, or none.

root can do the same and a little more from a terminal with `useradd`,
`usermod` and `userdel`: set the shell, the display name, the user ID of a
new user and the primary group, replace or add to the groups, lock and
unlock the password, and remove a user that still has programs running.

Every user can see the list of users. Every user can change their own
password; that path is separate (`passwd -s`, below).

### The path

```text
Settings (user)  ->  compositor (user)  ->  libkeiland-backend (user)  --+
                                                                         | runs as a child,
useradd / usermod / userdel (root, in a terminal or through sudo)  ------+ request on stdin
                                                                         v
                                                      account-admin (set-user-ID root)
                                                                         |
                                                                         v
                                   /etc/passwd, /etc/shadow, /etc/group, /etc/passkey, /home
```

- Settings asks for the operation through a `kl_system_account_*` request on
  the compositor's system extension. Settings itself has no privilege and
  never runs the tool.
- The compositor's operating-system backend starts `account-admin` as a
  child, writes one request to its standard input, reads one answer from its
  standard output and waits for it to exit. This is the same pattern as the
  user's own password change through `passwd -s`.
- `useradd`, `usermod` and `userdel` are front ends that only root runs.
  They turn their options into one request and run `account-admin` the same
  way. They read and write no account file themselves. Their options and
  exit statuses are in [the specification](../specs/user-administration.md).
- `account-admin` is the only part that changes the account files. It is a
  set-user-ID root program in the base system (source
  `userland/base/account-admin/`), installed as
  `/usr/libexec/account-admin`, mode 4555, owned by root. It is not on any
  user's `PATH`, because no one runs it by hand. Keeping every edit, check
  and lock in one program means Settings and the terminal tools follow the
  same rules.

The tool was chosen over a new request on `sessiond`, the root session
daemon. `sessiond` could identify the caller from its socket and skip the
password, but each new request widens the interface of a long-running root
daemon. A short-lived tool that checks the password and exits keeps the
privileged surface small, can be audited on its own, and follows the same
rule as `sudo`: the administrator types their password for each change.

### Request format

The request is text on standard input, one field per line, ending at end of
file. Its form depends on the caller's real user ID.

A caller that is not root (Settings) gives its password first:

```text
<caller's password>
<operation>
<arguments, one per line>
```

| Operation | Arguments |
| --- | --- |
| `add` | name, display name, new password, new PIN, `admin` or `user` |
| `remove` | name, `keep-home` or `remove-home` |
| `reset-password` | name, new password |
| `group-add` | name, group (`wheel` or `network`) |
| `group-remove` | name, group (`wheel` or `network`) |
| `system-language` | `en` or `ja` (the login screen's language) |
| `automatic-login` | name, `on` or `off` |

root (real user ID 0) gives no password. The first line is the operation,
and every other line is `KEY VALUE`: the key, one space, and the value to
the end of the line (it may be empty). A key may appear once.

| Operation | Keys (`name` is required) | Front end |
| --- | --- | --- |
| `user-add` | `name`, `comment`, `shell`, `uid`, `group`, `groups`, `home` (`make` or `none`) | `useradd` |
| `user-modify` | `name`, `comment`, `shell`, `group`, `groups` or `groups-add`, `password` (`lock` or `unlock`) | `usermod` |
| `user-remove` | `name`, `home` (`keep` or `remove`), `force` (`yes`) | `userdel` |

- `comment` is the display name. `shell` is an absolute path to a program
  that exists. `uid` is from 1000 to 59999 and is not used by any user or
  group. `group` (the primary group) is `wheel`, `network` or the user's own
  group. `groups` and `groups-add` are lists of `wheel` and `network`
  separated by `,`. `groups` replaces the user's groups (an empty list takes
  the user out of all of them); `groups-add` adds to them.
- A `user-modify` must change something. `home remove` and `force yes`
  cannot be given together, because a running program could keep writing in
  the home while it is removed.
- root cannot use Settings' operations, and other callers cannot use root's.

root also takes two system settings as a request of two lines, the operation
and its one value. They are what the admin actions `system-language` and
`system-timezone` (`/etc/keiland/admin.d/`, `wheel consent`, `others refuse`)
run, after the person at the screen allowed them in the compositor's dialog.
Neither touches an account file, so neither takes the lock of the account
files.

| Operation | Value | File written (mode 0644, replaced atomically) |
| --- | --- | --- |
| `system-language` | `en`, `ja`, `fr`, `es`, `de` or `zh` | `/etc/keiland/language` |
| `system-timezone` | an Olson name such as `Asia/Tokyo`: 1 to 64 bytes of letters, digits, `/`, `_`, `+` and `-`; not starting with `/` or `-`; no `..` and no `//` | `/etc/timezone` |

The time zone's name is checked for its form only, so that what is written
can never leave the zone database and is a name the programs that read the
file accept. Settings checks the name against its own list before it asks.

Nothing comes from the command line. The tool ignores `argv` beyond its
name and clears its environment before it starts. The one exception is
`SUDO_USER` when the caller is root: it is read only to be written to the
log, because anyone can set it.

The answer is one line on standard output, `ok` or `error <reason>`, and the
exit status is 0 or 1. The reasons are fixed words, such as
`not-administrator`, `bad-password`, `no-such-user`, `name-taken`,
`bad-name`, `weak-password`, `bad-pin` (a PIN that is not four to six
digits), `last-administrator`, `self`, `root`, `busy`,
`home-exists`, `failed`, `bad-request`, `bad-value` (a key's value outside
its rules), `id-taken`, `no-password` (an unlock with no password behind
the lock), `home-failed` (the account was made but its home could not
be) and `cannot-log-in` (an automatic login for an account that cannot
sign in), so that Settings and the front ends can show a message in the
user's language.

### Checks, in order

1. **The caller.** The caller is the real user ID.
   - root is accepted without a password: it can already edit the files.
   - Any other caller is looked up in `/etc/passwd` and must be in
     `wheel`. Otherwise the answer is `not-administrator`, and the password
     is not checked, so the tool cannot be used to test passwords of
     non-administrators.
   - That caller's password must match the hash in `/etc/shadow`. A wrong
     password is answered after a fixed delay of 2 seconds, and the failure
     is logged.
2. **The target.**
   - root and system accounts (user ID below 1000, or above 59999) are
     refused (`root`).
   - In Settings, an administrator cannot remove themselves or take
     themselves out of `wheel` (`self`). root's front ends have no such
     check, because under `sudo` the tool cannot know reliably who is
     typing; the next rule protects the machine instead.
   - A user who has a running process cannot be removed (`busy`), unless
     root forces it.
3. **The values.**
   - A new name is a lower-case letter followed by up to 31 lower-case
     letters, digits, `-` or `_`, and must not be taken as a user or a group
     (`bad-name`, `name-taken`).
   - A display name may not contain `:` or a control character.
   - A new password from Settings follows the shared password rules (at
     least 8 printable characters).
   - A new user's PIN from Settings is four to six decimal digits
     (`bad-pin`).
   - root's keys follow the rules under [Request format](#request-format).
4. **The last administrator.** The tool makes the new texts of all three
   files in memory first. If the files had at least one administrator who
   can log in and the new texts have none, the change is refused
   (`last-administrator`). This one rule covers every way to lose the last
   one: removing them, locking their password, giving them a shell that
   does not log in, moving their primary group off `wheel`, or replacing
   their groups. An administrator who can log in is a user with an ID from
   1000 to 59999 who:
   - is in `wheel` (as the primary group or by name);
   - has a shell that logs in (no shell, or one that is not a `nologin` or
     `false`);
   - has a shadow line whose hash is not empty and not locked (`*passkey`
     counts: [Locked accounts](#what-each-operation-changes));
   - has an account that has not expired (the shadow's expiry field is
     empty, 0, negative, or a later day; anything that is not a number is
     expired).

   root does not count. It is always in `wheel`, but its password is locked
   in a release build, so the machine must keep an administrator who can log
   in. A user that `useradd` made without a password does not count either.
   A machine that had no such administrator before the change is not refused,
   because the change cannot make it worse.

Only after every check passes does the tool change anything.

### What each operation changes

- **add / user-add:** gives the user a new user ID and a private group of
  the same name and number (always, even when another primary group is
  chosen), writes the `/etc/passwd`, `/etc/group` and `/etc/shadow` lines,
  and adds the user to the groups asked for. Settings writes the password's
  hash (SHA-512 crypt), and the hash of the PIN the administrator typed into
  `/etc/passkey`. `useradd` writes `!`, a locked password, and the
  password is set later with `passwd NAME`; its account has no PIN. The home is always
  `/home/<name>`. Unless `home none` is given, the tool creates it with mode
  0700, owned by the new user and their primary group, and copies the
  skeleton files from `/etc/skel` into it: only the regular files directly
  in it, owned by the new user, without group and other permissions.
  Directories in the skeleton are not copied. If `/home/<name>` already
  exists (for example kept from an earlier removal), the request is refused
  (`home-exists`) and the directory is left alone, so an old home's files
  never pass silently to a new account.
- **The new user ID** is one more than the highest of all of these, so an ID
  is never given twice while anything of its last owner may be left:
  - every user ID and group ID from 1000 to 59999 in the files;
  - the record of the highest ID ever given (`/etc/account-admin.last-id`,
    written before the account files);
  - the owners of the entries in `/home`;
  - cron's tables, named by user ID;
  - the owners of at's jobs.

  root may give the ID with `uid` instead.
- **remove / user-remove:** removes the user's lines from `/etc/passkey`,
  `/etc/shadow` and `/etc/passwd`, and the user's name from every group's
  member list. The user's own group is removed too, unless it is another
  user's primary group or has other members; such a group is kept, and the
  log says so. After the change, the tool removes the user's cron table and
  at jobs, and removes `/etc/keiland/autologin` when it names the user, so a
  later account of the same name is not logged in by itself. The home
  directory is kept unless `remove-home` (or `home remove`) was given. It is
  removed only when it is `/home/<name>`, the user's home in `/etc/passwd`,
  and a directory the user owns. In Settings, the administrator confirms it
  first. While removing it, the tool never follows a symbolic link and
  never enters another file system mounted inside it. What it leaves is
  said in the log. To find a running process (`busy`), the tool looks for
  any process with that user's ID in the kernel's process list, and for a
  login record naming them.
- **automatic-login:** writes `/etc/keiland/autologin` (mode 0644,
  replaced atomically, under the lock of the account files), the file
  `sessiond` reads when the computer starts. `on` makes it the name and one
  line end, in place of any name that was there: only one account is signed
  in by itself, and an administrator may choose their own. The account must
  be a person's (`root` otherwise) with a password or `*passkey`, not locked
  and not expired (`cannot-log-in`), and a name of at most 63 bytes, which
  `sessiond` reads whole (`bad-name`). `off` empties the file, as the
  installer leaves it for no automatic login, only when it names that user;
  otherwise nothing changes and the answer is `ok`, so that a stale list
  never turns off another's.
- **Leftovers:** if a crash left lines of a name without its `/etc/passwd`
  line, removing that name cleans its shadow line, its own group, its name
  in the member lists and its `/etc/passkey` lines. The answer is
  `no-such-user` only when nothing of the name is left.
- **reset-password:** replaces the user's hash, and removes the user's PIN
  and security keys from `/etc/passkey`. The user is not told the old one,
  and no one can read it.
- **group-add / group-remove:** edits the member list of `wheel` or
  `network` in `/etc/group`.
- **user-modify:** sets the display name (`comment`), the shell, or the
  primary group in `/etc/passwd`, and edits the member lists in
  `/etc/group`. `password lock` puts a `!` in front of the hash. `password
  unlock` takes it off, but is refused (`no-password`) when nothing that
  can be typed is behind it (`*passkey` is the one exception, and comes back
  as it was): an empty hash would let anyone log in with an empty
  password.
- **root's `passwd NAME`** is not part of this tool. It replaces the whole
  hash field, so it also unlocks a locked password. It does not remove the
  user's PIN and security keys. To revoke those as well, use Settings'
  password reset.
- **Locked accounts and automatic login:** a password field that begins with
  `!` or `*` is a locked account, except a field that is exactly
  `*passkey`: that account has no password and signs in with a PIN or a
  security key, and is neither locked nor without a password in the empty
  sense. `account_password_kind()` (`userland/base/common/account.c`) is the
  one place that reads the field so, for `passkey` and its helpers,
  `account-admin` and `sessiond`; the other parts of this document mean this
  when they say locked. `login`, `su`, `sshd` and `rdpd` still refuse a
  `*passkey` account. `sessiond` does not log in the account named by
  `/etc/keiland/autologin` when its shadow line is missing, its password is
  locked, or the account has expired. It shows the login screen instead.
- **Expired accounts:** from the day in the shadow line's expiry field on, an
  account is refused by `login`, `su`, `sudo`, `passwd`, `account-admin`,
  `passkey` and `sshd` (with a password or a key), root's too. The password
  checks share `login_verify` and the expiry rule `login_expired`
  (`userland/base/login/verify.c`). Who gave a password is told the same as for a
  wrong password, after the same work; only the system log says that the account
  has expired. `sudo` refuses its caller's expired account before it asks
  anything, and a locked one too unless a `NOPASSWD:` rule lets it through. A PIN or a key is answered as for a locked account. An empty
  field, 0 or a negative number is no expiry. A field that is not a number is
  read by the C library as a day long past, and the line is kept: a skipped line
  would look like an account without a shadow entry. Running programs are not
  stopped, cron and `at` jobs still start, and root can still use `su` to an
  expired account.

### Robustness

- The account files are changed under the shared lock (see
  [Shared account core](#shared-account-core)). Under the lock, the tool
  writes only the files: the record of the last user ID, `/etc/passkey`,
  then each account file that changed, replaced atomically. The order is
  `group`, `passwd`, `shadow` for an addition, and `shadow`, `passwd`,
  `group` for any other change. A crash between files leaves at most an
  unused group or an account without a password entry, which cannot log in.
  It never leaves a PIN or security key that a later account of the same
  name inherits.
- If a file cannot be written, the files written before it are written back
  from the texts read under the lock, and the answer is `failed`.
- What can take long happens after the lock is released, so other tools
  that wait for the lock are not held: creating a home, copying the skeleton,
  removing a home, and cleaning the job spools and the automatic login.
- Signals that would stop the tool midway are held during the change.
- The tool reads a bounded request (4 KiB). Longer input is refused before
  any check.
- Password buffers are cleared before the tool exits.
- Every request's result goes to the system log (auth), with the caller.
  For root, the log also gives `SUDO_USER` when it is set. Passwords and
  hashes are never logged.

### Other operating systems

On Linux and FreeBSD the Keiland ports show the list of users, but the
administrative operations answer "not supported here". Those systems have
their own account tools (AccountsService, `pw`), and wrapping them is a
separate design.

## Login authentication

The programs, their rules and which of them a new program uses are summed up in
[Security keys and account sign-in](passkey.md).

### What it covers

The graphical login screen and the lock screen accept three kinds of
credential, called styles:

- **password**: the account's password, as everywhere else;
- **pin**: a PIN of four to six digits, for an account that has one, kept as a
  hash ([The PIN](#the-pin)) or checked by the machine's security chip
  ([The Secure PIN](#the-secure-pin));
- **fido2**: a FIDO2 security key the user registers on the same page,
  touched (or tapped on an NFC reader) and unlocked with the key's own PIN,
  unless the account chose otherwise.

The PIN and the security key are conveniences for the person at the machine.
`login` on the console, `su`, `passwd` and SSH do not take them now, and
always take the password; [`sudo`](#sudo) takes the password, and the PIN or
a security key of the account in its place only when it is given `--passkey`,
or when the account has no password.
They are offered only for the people's
accounts (user ID 1000 and up), never for root or a system account, and only
while the account is neither locked nor expired (an account without a
password, `*passkey`, is not locked:
[Locked accounts](#what-each-operation-changes)).

### The parts

```text
greeter / lock screen (no privilege)
        |  one request per line on its socket pair
        v
sessiond (root, resident)  -- chooses the style, counts failures, delays
        |                                  sudo --passkey (set-user-ID root)
        |  request on stdin, answer on stdout      |  "enrolled", "auth", "auth-fido2"
        v                                          v
/usr/sbin/passkey (root, short-lived)  -- password and PIN; /etc/passkey
        |  the same request format
        v
/usr/libexec/passkey-fido2 (root, short-lived)  -- security keys: the challenge and the check
        |  the device descriptors only
        v
device helper (_passkey, chroot /var/empty)  -- talks CTAP to the security key

/usr/sbin/passkey also starts /usr/libexec/passkey-tpm for a Secure PIN
([The Secure PIN](#the-secure-pin)).
```

- **sessiond** never checks a credential itself. For each attempt it starts
  `/usr/sbin/passkey` in a process group of its own, writes the request to its
  standard input and reads the answer from its standard output, while its
  own loop keeps serving the session (the answer is a descriptor it polls,
  not a wait). It keeps the failure counts and applies the delays. The
  account it names is the one the greeter chose for a login, and always the
  session's own user for an unlock or a change. The other caller of passkey
  is [`sudo --passkey`](#sudo), for its own caller's account.
- **`/usr/sbin/passkey`** is a base program, mode 0500, owned by root and not
  set-user-ID. It refuses to run unless its real user ID is 0. It reads one
  bounded request (4 KiB), does that one thing and exits. Nothing comes from
  its command line or its environment. It checks passwords and hashed PINs
  with the C library's `crypt()` alone, so a password login never depends on
  anything outside the base system.
- **`/usr/libexec/passkey-fido2`** is passkey's companion for the security
  key style, started by passkey with the same request. It is the only part
  that links the cryptography library a security key needs. It makes the
  challenge, starts the device helper, and checks the key's answer itself.
- **The device helper** is a child of passkey-fido2. It runs as the
  `_passkey` account inside an empty root directory, cannot open files by name
  or raise its descriptor limit above the descriptors it already holds, keeps
  no core file, and holds only the descriptors of the security keys' device
  nodes, which passkey-fido2 opened, and of its pipe. Before starting it,
  passkey-fido2 erases the file and password-check buffers it read. The helper
  sends the keys their requests and returns the chosen key's answer as bytes. It
  does not read `/etc/passkey`, does not choose the challenge and does not
  decide whether the answer is good. It ends when its parent's pipe closes.

### The request

The request is text, one field per line; every field ends with a line end,
and each operation has an exact number of fields. A field may not contain a
NUL or another control character. Anything else is answered `bad-request`.

```text
<operation>
<account name>      (key-owner: or -)
<arguments>         (as the operation's row says)
```

| Operation | Fields after the account name |
| --- | --- |
| `auth` | the style (`password`, `pin`, `fido2` or `recovery`); the password, the PIN, the key's PIN, or [the recovery code](#the-recovery-code) |
| `auth-fido2` | `login`, `unlock` or `sudo`; the key's PIN (empty when the account asks none) |
| `styles` | none: the styles the account has enrolled and may use now, with `secure-pin=1` before `styles=` when the PIN is a Secure PIN |
| `enrolled` | none: the account's PIN, keys and options, without secrets: `pin=0|1|3` (none, a hashed PIN, a Secure PIN) `fido2=N key-pin=0|1 key-touch=0|1 methods=N`, then `key=REF/LABEL` for each key (its reference and its label's bytes in hexadecimal) |
| `enroll-pin` | the current password; the new PIN. `tpm` and `recovery` lines go with the old PIN |
| `set-pin` | the new PIN; the new password, or empty to leave it as it is (no current password: sessiond has confirmed the person; an account without a password, `*passkey`, must be given one). `tpm` and `recovery` lines go with the old PIN |
| `remove-pin` | the current password. The `pin` and `tpm` lines go |
| `enroll-tpm` | the new PIN; `same`, or `changed` when the user was told that the chip is another one (no password: the caller has confirmed the person) |
| `make-line` | a user ID; a PIN: answers the line of a Secure PIN without reading or changing any file, for an installer |
| `chip-state` | none: what the security chip is and can do for the account |
| `enroll-fido2` | the current password; a label; the key's PIN |
| `remove-fido2` | the current password; the credential's ID, or its reference |
| `set-options` | the current password; `key-pin` 0 or 1; `key-touch` 0 or 1 |
| `set-methods` | the current password; the methods, separated by commas |
| `key-info` | none |
| `key-set-pin` | the key's new PIN |
| `key-change-pin` | the key's PIN; its new one |
| `key-reset` | the current password |
| `key-owner` | none |

The answer is zero or more `status touch` lines (the user should touch or tap
the key), then `ok uid=<user ID>` (with `id=<credential ID>` after
`enroll-fido2`), `ok line=<line>` after `make-line`, the chip's fields after
`chip-state` ([passkey-tpm(8)](../../userland/base/passkey-tpm/passkey-tpm.8)),
or `fail <reason>`. A key's reference is the 64-bit FNV-1a
hash of its credential ID's base64url text in 16 hexadecimal digits: a short
name for one of an account's few keys, not a secret. sessiond compares the
user ID with the account it asked about. The reasons are fixed words:
`bad-secret`, `no-such-user`, `not-enrolled`, `locked-account`, `style-off`,
`no-key`, `many-keys`, `timeout`, `canceled`, `device`, `cloned`,
`bad-request`, `busy` and `internal`; for a Secure PIN also `chip-gone`,
`chip-changed`, `chip-locked`, `chip-owned`, `chip-unfit`, `chip-none` and
`changed-meanwhile`; for a key also `bad-key-pin`,
`key-locked`, `key-replug`, `no-pin`, `pin-required`, `pin-policy`, `pin-set`
and `not-allowed`, and for `key-owner` `none` and `many-owners`. `pin-off` is
passkey's answer while the account's PIN is off after wrong PINs in a row
([Failure counts and delays](#failure-counts-and-delays)); sessiond gives it
too, without starting passkey, while its own count has turned the PIN off. For
an account without a password the PIN is only off for a wait, and sessiond
tells the screens `pin-wait`. The
exit status is 0 for `ok`, 1 for `fail` and 2 for an internal error. sessiond
tells a passkey that ends without an answer as `internal` (it logs how it
ended), and refuses at once with `internal`, without counting an attempt, when
`/usr/sbin/passkey` is not there; `timeout` is only an attempt sessiond
stopped. Every image with sessiond has passkey, because the sessiond package
requires it.

passkey-fido2 waits 30 seconds for the user to touch a key. sessiond gives
passkey 10 seconds for a password, a PIN, `key-info` or `key-owner`, 35
seconds for any other work with a key and 75 for a reset, then sends the
process group `SIGTERM`, and `SIGKILL` 2 seconds later (`sudo --passkey`
does the same with 10 seconds for `enrolled` and the account's PIN, and 35 for
the key). passkey
holds its signals while it rewrites `/etc/passkey`. The greeter and the lock
screen can stop a security key attempt with `CANCEL`; the key's request is
then cancelled, and the screen is told `timeout`.

### Failure counts and delays

This part is about the screens. The servers that take a password over the
network limit how often one can be tried, and lock no account: `sshd` answers
no sooner than one second after a password came, holds at most `MaxStartups`
connections that have not signed in, and gives each `LoginGraceTime`. `rdpd`
does the same with fixed values: one second, 10 connections and 120 seconds.

sessiond counts the failures in a row for each account (by user ID; the
unknown names share one count) and style in memory. Only the wrong PINs in a
row are also kept in a file, `/var/db/sessiond/pin-tries` (root's alone, mode
0600 in a directory of mode 0700, one line `UID TRIES` for each account with
some), written before passkey is started; the other counts are never written,
so that an attempt leaves as little trace as it can. A Secure PIN that the chip
did not judge gives its count back ([The Secure PIN](#the-secure-pin)). An attempt is counted before passkey is started and the count is
cleared only by a success, so a crash or a timeout in the middle of an
attempt counts as a failure. After a failure the answer waits: 2 seconds,
doubling after every three failures in a row, up to 16 seconds, for every
style of the account together. A wrong password given to set or remove a
PIN or a key counts the same way.

The PIN is offered from the start, before any password: a tablet without a
keyboard logs in and unlocks with the PIN on the screen's keypad, so a rule
that asked for the password first after a restart would lock it out. After
five wrong PINs in a row the PIN is turned off until the account logs in or
unlocks with its password or a security key, or proves its password to set
or remove its PIN or a key, to change its sign-in settings or to reset a key. Because the wrong PINs are kept in their file, a
restart, which anyone at the login screen can cause, gives no new PIN
attempts. A security key counts its own wrong PINs and locks
itself after eight.

An account without a password (`*passkey`) has none to turn its PIN on again
with, so its PIN waits instead of staying off. After five wrong PINs passkey
answers `pin-off` without looking at a PIN until 300 seconds have passed since
the last one it looked at; then it looks at one. A right one clears the count,
a wrong one leaves it at five and starts another wait. Tries made during the
wait do not make it longer, and a try after the wait that the chip did not
judge also leaves the count at five and waits again. The time of the last look
is in `/var/db/passkey/UID.wait` (root's alone, mode 0600: the monotonic
clock's seconds and a line end), written before the PIN is looked at, so that
a try cut short gives no free one. A time that is missing, cannot be read or
is ahead of the clock (from before a restart) starts a whole wait then, so a
restart brings no try sooner than 300 seconds after it; a time that cannot be
written gives no try. sessiond does not turn such an account's PIN off at
five: it asks passkey, tells its `pin-off` as `pin-wait` at once without
counting the try, and `STYLES` still offers the PIN.

passkey counts the wrong PINs too, so that the limit of five holds for every
root program that sends it a PIN, not only sessiond. Its count is one file for
each account, `/var/db/passkey/UID` (root's alone, mode 0600 in a directory of
mode 0700), a digit and a line end. passkey counts a try and flushes it to the
disk before it looks at the PIN, and holds the file's lock until the check is
done: a try cut short counts as wrong, and tries made at once get no more than
five between them. At five every PIN is answered `pin-off`, the hash not being
computed (an account without a password gets one look after each wait, as
above). A Secure PIN's try is counted the same way; when the chip did not
judge the PIN (`chip-gone`, `chip-changed`, `chip-locked`, `chip-owned`,
`device` or `busy`), passkey gives the try back. passkey's count starts again
after a right PIN, an `auth` with the password, a security key or the recovery
code, `auth-fido2`, and `enroll-pin`, `set-pin`, `remove-pin`, `enroll-tpm`,
`enroll-fido2`, `remove-fido2`, `set-options`, `set-methods` or `key-reset`
that ends well. A count that cannot be read, written or made sense of also
answers `pin-off`; the password and the keys still sign in, and they repair a
damaged file. For an account without a password, a count that makes no sense
is read as five, and the next look after a wait repairs it.

sessiond keeps its own count beside passkey's, and the same events start both
again, with one difference: sessiond's starts again as soon as a key reset's
password has proved right, passkey's only when the reset ends well.

### /etc/passkey

The enrolled credentials live in `/etc/passkey`, owned by root with mode
0600, beside `/etc/passwd` and `/etc/shadow`, which do not change. passkey
refuses the PIN and security key styles (not the password) while the file is
owned by anyone else or readable by anyone else. It is rewritten atomically
under the shared account lock, read again under that lock for every change,
like `/etc/shadow`.

```text
# zedBSD passkey 1
<name>:<uid>:pin:<SHA-512 crypt hash>
<name>:<uid>:tpm:1:o:<parent key's digest>:<public part>:<private part>:<date>
<name>:<uid>:recovery:<SHA-512 crypt hash>
<name>:<uid>:fido2:<credential ID>:<COSE public key>:<signature count>:<relying party>:<label>:<date>
```

A line counts only while both its name and its user ID match the account in
`/etc/passwd`. The credential ID and the key are base64url. An account has at
most one PIN, one Secure PIN ([its line](#the-secure-pin)), one recovery code
and five security keys; a label has at most 32 characters, none
of them a control character or `:`. A line of a kind passkey does not know is
kept as it is when the file is rewritten; a file whose first line names a
later version is only read. A malformed line is ignored and logged once. The
file is at most 65535 bytes: a change that would make it larger fails and
leaves it as it was.

When an account is removed, its lines go first, before its `/etc/shadow`,
`/etc/passwd` and `/etc/group` entries; adding an account removes any line
left for its name, and Settings' addition writes the PIN the administrator
typed. Resetting a user's password through account
administration removes the user's PIN, Secure PIN and security keys too, since a
reset often follows a lost or misused account.

### The PIN

A PIN is four to six decimal digits, hashed like a password (SHA-512 crypt).
Setting or changing it from the desktop is confirmed by `sessiond`
([Changing the PIN from the desktop](#changing-the-pin-from-the-desktop));
`enroll-pin` and `remove-pin` require the account's current password. A
locked account cannot have a PIN (`*passkey` is not locked:
[Locked accounts](#what-each-operation-changes)).

The people of an installed system choose their PIN during the installation.
Settings' Add User gives the new account the PIN the administrator typed. An
account that `useradd` makes has no PIN; its user sets one in Settings. Only
the default user of an installation image has the PIN 0000, so that a tablet
without a keyboard can log in to it; anyone who knows that default can log in
to an account whose PIN was never changed.
Four digits give ten thousand combinations and six a million: the
protection is the file's permissions, the limit of five attempts and the
file of wrong attempts that a restart does not clear, not the hash.

### The recovery code

An account without a password (`*passkey`) may have a recovery code, so that
its person still gets in when the PIN or the key can no longer be checked. It
is 20 characters of the digits and the capital letters without I, L, O and U,
100 random bits, and the account's `recovery` line keeps only its SHA-512
crypt hash. [`recovery.c`](../../userland/base/passkey/recovery.c) makes a
code, reads one as it was typed (spaces and hyphens left out, small letters as
large ones, O as 0, I and L as 1) and makes the line.

`auth NAME recovery CODE` answers `ok` for a right code of such an account,
and starts the count of wrong PINs again. The line stays: the code is not used
up, so a person who signed in with it and lost power before choosing a new PIN
still has it. A `set-pin` or `enroll-pin`, the removal of the account and a
password reset take the line away, and it signs in nobody once the account has a password.
The account's sign-in methods do not turn it off. Wrong codes are not counted
and passkey does not delay them: 100 bits cannot be guessed (the screens wait
as after any wrong secret), and a count would let anybody shut the account's
last way in. `styles` and `enrolled` do not tell of it.

`sessiond` takes the code from the login and lock screens (`AUTH name
recovery` and `UNLOCK recovery`, then the code's line), and lists `recovery`
first in the `STYLES` of an account without a password, never beside
`password`. A wrong code is delayed as any wrong secret. The screens offer it
in the password's place, as `Recovery code`, and send what is typed as it is.

Only the installer makes a code. A user set up with a Secure PIN and without a
password is shown it once, to write down
([the installer](../specs/installer.md)), and the installed `/etc/passkey` gets
the line with its hash. Settings neither makes nor shows a code, so an account
whose line was taken away, or that lost its code, gets no new one there; it
can be given a password.

The console `login` asks an account without a password for its PIN or its
recovery code (`Secure PIN or recovery code:`): four to six digits are checked
as the PIN, anything else as the code. `passwd` asks the same of the account's
own user in place of the current password, and writes the new one; the account
then has a password, so the code signs in nobody any more, while its PIN or
Secure PIN stays. Both do it in
[`passkey-check.c`](../../userland/base/login/passkey-check.c), which runs
`passkey` with nothing of the caller's and ends it when it does not answer in
15 seconds. `su` and SSH do not ask for either.

### The Secure PIN

A Secure PIN is the same four to six digits, checked by a key in the machine's
security chip (a TPM 2.0) instead of a hash in a file. `/etc/passkey` then
holds nothing the digits could be found from: the key's stored form opens only
in the chip that made it, and that chip counts the wrong tries.

| Part | Where | What it does |
| --- | --- | --- |
| `/usr/libexec/passkey-tpm` | [`userland/base/passkey-tpm`](../../userland/base/passkey-tpm) | Started by `passkey` with the same request, like `passkey-fido2`. Its root side makes a challenge and checks the signature with the account's public key; its helper runs as `_passkey` in an empty root, holds the open node, and speaks to the chip. |
| `libsecurity` | [`userland/base/libsecurity`](../../userland/base/libsecurity) | Source files that `passkey-tpm` compiles in: the chip's messages, the two keys, the protected session. |
| `/dev/securityN` | [The security chip's node](#the-security-chips-node) | Carries the messages between the helper and the chip. |

**The keys.** Nothing is stored in the chip. For each use it makes the same
parent key again from its owner's seed, loads the account's signing key under
it, signs the challenge, and forgets both. The signing key opens with a value
made from the account's user ID and the PIN. The chip's owner is not taken and
none of its settings is changed, so another system installed beside zedBSD
keeps its own use of the chip.

**The proof.** An attempt succeeds only when the signature of a challenge made
for that attempt verifies under the public key of the account's line. No
answer "right" of the chip or of the helper counts. The value made from the
PIN never travels in the clear: it is encrypted once, when the key is made, and
afterwards only goes into the computation that authorizes the signature.

**The record.** The line replaces the account's `pin` line in one rewrite, and
the other way round:

```text
<name>:<uid>:tpm:1:o:<parent key's digest>:<public part>:<private part>:<date>
```

`1` is the version of the key's form and `o` the way the parent key is made.
The three parts are base64url. When an account has both lines, which only
going back to an older zedBSD and forward again can cause, the `pin` line
counts, since it is the later one.

**Another chip.** The digest of the parent key is compared before anything made
from the PIN is sent. A chip that was cleared or replaced gives another digest
and ends the attempt with `chip-changed`; an enrolment then goes on only after
the user was told and chose to. The comparison is always made the way the
line's letter names.

**The chip's count.** The chip counts wrong tries for all systems of the
machine together, and refuses everybody at its limit until time passes with
the power on. zedBSD stops earlier: it keeps a reserve of a third of the limit,
eight at most, and answers `chip-locked` without trying. It never resets the
count and never changes the limit. A chip whose settings would allow all
numbers of four digits to be tried within a week, that never forgets a try, or
that would stop before the account's own five wrong tries, is refused at the
enrolment (`chip-unfit`).

**Which failures count.** A wrong PIN, and any attempt whose answer was lost
after the signature was asked for (`internal`), because dropping answers must
not give free tries. passkey does not count the ones where the chip did not
judge: `chip-gone`, `chip-changed`, `chip-locked`, `chip-owned`, `device` and
`busy`; it gives the try back. The boundary is the request for the
signature: a failure before it costs no try, and once it was asked for, an
outcome that nobody knows costs one. The password always remains a way in; it
never opens the chip.

sessiond gives back the count it took for such a try, in memory and in
`pin-tries`, tells it without a delay, and marks the account, so that the person
is not held at the PIN's field. The screens hear `chip-gone` for each of the
four words about the chip, and `device` and `busy` as they are; syslog keeps
passkey's own word, not as a failure in a row. A wrong PIN and `internal` count
and are delayed as ever.

| passkey's word | The PIN afterwards |
| --- | --- |
| `busy` | offered as before |
| `chip-locked`, `device` | away for 10 minutes |
| `chip-gone`, `chip-changed`, `chip-owned` | away until a new one is set |

While it is away, `STYLES` leaves the PIN out (`password` alone when there is
nothing else), and an `AUTH`, an `UNLOCK` and a confirmation with it are
answered `chip-gone` without starting passkey and without counting. A
confirmation drops the PIN from its ways at once, leaving the password, or the
recovery code of an account without one. A new PIN set from the desktop,
`ENROLL pin` and `REMOVE pin` that end well take the mark away, and so does a
restart of sessiond, since the mark is kept in memory only. Each account has
its own.

| Against | What the Secure PIN does |
| --- | --- |
| A stolen disk | The PIN cannot be searched for without the chip. The disk itself is not encrypted, so its contents are not protected. An earlier hash of the same digits may remain in free blocks: choosing new digits avoids it. |
| A stolen machine | The screen allows five wrong tries (then, for an account without a password, one every five minutes), and the chip's count slows down another system started on it. Where the chip's lockout authorization is empty, that other system can reset the count. |
| Somebody on the chip's wires | Can make an attempt fail, and cannot make one succeed or read the PIN. One who was there at the first enrolment is not noticed. |
| A user's program | Cannot open the node, read the lines, or use up the chip's count. |
| root | Nothing. |

The key is not bound to the measurements of the start (PCRs): the loader makes
none, and an update of the firmware would turn every Secure PIN off.

### Changing the PIN from the desktop

Settings asks for a change of the PIN and hears how it ended. It handles no
secret: who the person is, and the new PIN, are asked for by the compositor in
a card over everything it draws, and `sessiond` decides and does the rest.

```text
Settings              compositor                    sessiond             passkey
  | change (what) ------>|                              |                    |
  |                      | CHANGE origin what --------->| styles ----------->|
  |                      |<- ASK id styles (if needed) -|                    |
  |                      | CONFIRM id style, secret --->| auth ------------->|
  |                      |<- AGAIN id reason styles ----| (wrong)            |
  |                      |<- NEED id pin|account -------| (right)            |
  |                      | GIVE id pin|account, new --->| set-pin ---------->|
  |                      |                              | or enroll-tpm ---->|
  |<------ result -------|<- CHANGE OK / FAIL reason ---|                    |
```

| Part | Where |
| --- | --- |
| The application's calls | `kl_system_account_change` and `kl_system_account_pin_state` in [`<keiland/keiland_system.h>`](../../include/libc/keiland/keiland_system.h) (`KL_SYSTEM_HAS_SIGN_IN`) |
| Settings' PIN card | [`page-users-pin.c`](../../userland/desktop/settings/page-users-pin.c), on the Sign-in page: with a chip that can hold a Secure PIN, or with one already set, a row each for the Secure PIN and the PIN; a desktop without the change offers none |
| The card | [`confirm-form.h`](../../userland/desktop/wayland/confirm-form.h) (what each step takes), [`confirm-ask.h`](../../userland/desktop/wayland/confirm-ask.h) (the input and the drawing) |
| The change under way | [`sessiond/confirm.h`](../../userland/desktop/sessiond/confirm.h); the lines and the rules in [`confirm-rules.h`](../../userland/desktop/sessiond/confirm-rules.h) |

**What Settings and the screens are told.** Settings hears the state of the
PIN (none, a PIN, or a Secure PIN) and whether the computer can hold a Secure
PIN, which is whether `/dev/security0` is there.
The login screen, the lock screen and the card name a Secure PIN by its own
name. When the chip does not judge it (`chip-gone`, `device`) they say that the
Secure PIN cannot be used now, with what is left to sign in with (the password,
the recovery code on the card, or another way), and take it out of the ways
offered; `busy` asks to try again. The words are in
[`pin-words.h`](../../userland/desktop/wayland/pin-words.h).

**Who decides.** `sessiond` keeps the change from the asking to its end and
alone decides whether the person has to confirm who they are. Neither the
application nor the compositor has a word for "confirmed": the compositor
passes on what was typed and passkey judges it.

**When nothing is asked.** A change within five minutes of the person typing
a secret to sign in or to unlock the screen asks only for the new PIN. An
automatic login, a security key alone and a swipe do not start the five
minutes, and the lock, a sleep and the end of the session end them. A change
that another program than Settings asks for, or that comes when nobody has
pressed anything for ten seconds, is always confirmed.

**The new PIN.** `NEED id pin` asks for it alone, and `NEED id account` for
it with a new password, of an account that has none. A Secure PIN is asked for
alone whatever the account.

| What the change is | What passkey is asked | It may take |
| --- | --- | --- |
| `pin` | `set-pin`, with the new password where the account has none | 10 seconds |
| `secure-pin` | `enroll-tpm`, with `same` | 40 seconds, for a slow chip |
| `secure-pin-changed` | `enroll-tpm`, with `changed`: the person was told that the chip is not the one of before | 40 seconds |

A Secure PIN that was not made is told with passkey's own word
(`CHANGE FAIL chip-unfit`, for one), without a delay; it changes no count and
no mark.

**What confirms.** The PIN or the Secure PIN, or the password; the recovery
code for an account without a password. A wrong one counts and waits as a
wrong one of the lock screen does, and a Secure PIN the chip did not judge does
not ([The Secure PIN](#the-secure-pin)). A security key does not
confirm a change of the PIN yet.

An account that has no password and whose PIN is unset, or waits for its next
try, confirms with its [recovery code](#the-recovery-code); without one it
cannot confirm a change.

**The end.** The person's Cancel, a minute without a touch, the lock, a sleep,
the power button, the program's window closing or five minutes in all end the
change, and `sessiond` erases what it holds. The card cannot be cancelled
while the new PIN is being set, and the minute does not run while a secret is
checked or the PIN is set. passkey writes the PIN in one rewrite of its file,
so a change that was stopped leaves the old PIN or the new one. An account
given its first password with the PIN has the password written first, and
keeps it if writing the PIN then fails. A change that was made is told in a
notification and in syslog.

What it does not protect against: someone who knows the PIN, or sits down
within the five minutes, can change it (the notification tells the owner); a
full-screen program can draw a card that looks the same; and a program of the
same user can read the compositor's memory.

### The security key

The relying party is `zedbsd.login`, a name that cannot collide with a web
site's. Only ES256 credentials (COSE algorithm -7, P-256) are used. A
registration verifies the user with the key's own PIN, so a key without one
cannot be registered. A login or an unlock does the same unless the account
chose otherwise (below).

**Choosing the key.** The key's PIN goes to one key only, never to every key
that is plugged in: a key that does not know the PIN would count it as a
wrong one, and an unregistered device must not receive it. passkey-fido2 first
asks each key present, without user presence or verification, whether it holds
one of the account's credentials, and checks each answer's signature against
the account's stored public keys before proceeding. When a key's answer
verifies (the first such key when several registered keys are present), only
then does the helper agree a PIN/UV secret with that key, send it the PIN and
ask for the assertion. A key that holds none of the credentials answers `no-key`
without ever seeing the PIN. A card tapped during the attempt is asked when
no key had answered before it; a USB key plugged in after the attempt started
is not asked.

**A key held to an NFC reader.** passkey-fido2 also opens every smart card
slot (`/dev/smartcardN`) and hands them to the helper, which powers a card
and selects its FIDO applet only when it asks it; a slot whose card does not
answer (a reader's SAM slot, a card that is not a security key) is let go and
not counted. For an NFC key, being in the reader's field is the user's
presence, and a card left lying on the reader counts too (the user's decision
of 2026-10-10): a login asks the cards already on a reader after the USB
keys, and when no key answers at all, the screen asks to touch the key or hold
it to the reader and the helper waits for a card until the touch's time is
nearly out (`timeout` when none came). So a key left on the reader is like a
key that is touched: with the key's PIN not required, anyone at the machine
signs in or unlocks with it, which Settings says when that choice is made.
Registering counts a card already on the reader as the one key (two keys, USB
or NFC, are refused), and with no key at all waits for one to be held there
the same way. `sudo --passkey` is the exception: it takes only a card that
arrives at a reader while it waits ([sudo](#sudo)).

**Registering.** Registration asks for exactly one security key: with two or
more present it is refused (`many-keys`), so a second device cannot slip in
its own credential. A USB key currently held by another program is not counted;
if another card is lying on an NFC reader at that time, that card is registered,
so leave only the intended key connected and clear the reader before adding a
key. The settings page shows the key's name before
the user touches it. The key makes a new non-resident ES256 credential with
user verification. passkey-fido2 reads the key's answer itself: the
relying-party hash, the user-present, user-verified and attested-data flags,
the credential ID in the attested data, and an ES256 public key on the curve.
The key's attestation statement is not checked, so the make of the key is
not part of the trust: what registration protects against is a credential
the user did not create on a key they hold, not a counterfeit key.

**How a key signs in.** An account with a key chooses on Settings' Sign-in
page how it signs in (a line of /etc/passkey,
`name:uid:options:methods=...:key-pin=0|1:key-touch=0|1`, which WS200's
Sign-in Methods shares; none, several or one that does not read are the
defaults): the key's PIN and a touch (the default), a touch alone, or
neither to unlock. The login screen always asks for a touch; only an unlock
may go without one, and the compositor sends `UNLOCK` only after the lock
screen's swipe (`sessiond` itself does not see pointer or touch input). Without the
PIN the key does not verify the user, so anyone who holds the key signs in
with a touch; and a key left plugged in, or lying on an NFC reader (being
in the field counts as a touch), signs in or unlocks for anyone at the
machine. Settings says so, and asks the password, before a weaker choice.
sessiond sends a key's login as `auth-fido2 NAME login PIN` and an unlock
as `... unlock PIN`, and passkey-fido2 reads the account's line: an empty
PIN only when the PIN is not asked, no touch only for an unlock when the
touch is not asked, and the flags it checks in the answer follow.
`sudo --passkey` sends `auth-fido2 NAME sudo PIN`, which always asks for a
touch, whatever `key-touch` says, and takes no card that already lay on a
reader. A key's
login or unlock counts as a wrong attempt only when the key's PIN was wrong,
the key is a clone or its answer does not verify; a key that was not there,
not touched or taken away is not counted and is answered at once (the key
counts its own wrong PINs). When an account's last key goes, its key's
choice goes back to the default.

**Sign-in methods.** The user chooses on Settings' Users page which of the
password, the PIN and a security key the login and lock screens take (the
same options line's `methods=password,pin,fido2` or part of it; `set-methods
NAME PASSWORD METHODS`, checked by the account's password, through sessiond's
`SETMETHODS`). A method takes effect only while it is set up (a PIN, a key
registered); when none of the methods that take effect is the password or a
key, the password takes effect too, because the PIN alone is never the first
sign-in after a start. So the methods can never shut an account out of the
screens, and `set-methods` refuses methods without the password or a key, and
without the password unless the account has a key. passkey answers `styles`
with the methods that take effect, and refuses `auth` in a method the account
turned off with `style-off` before it looks at the secret (passkey-fido2 does
the same for a key, and leaves such an account out of a key's owners). The
console, `su`, `passwd` and SSH do not ask passkey and always take the
password; `sudo` asks it only with `--passkey`, and takes the password
whenever neither the PIN nor the key signs the caller in. For an account without
a password `sudo` asks it without the option too, and has no password to fall
back on. That is how a user
who turned the password off and lost the key gets back in. `enrolled` tells the methods as bits after `key-touch=`
(`methods=N`: 1 the password, 2 the PIN, 4 a key).

**The key's owner.** When a key is plugged in or held to a reader while the
login screen shows (or while the lock screen's card shows, after a swipe),
the screen asks sessiond whose it is (`KEYOWNER`; passkey's
`key-owner NAME|-`). passkey-fido2 asks the one key there, silently (no
touch, no PIN), which account's registrations it holds (every person's
account that may log in, or on the lock screen the session's user alone),
and checks the answer's signature with that account's own public key: an
answer that does not verify names nobody. The answer is the owner and its
key's choice (`user=NAME key-pin=0|1 key-touch=0|1 card=0|1`), or `none`,
`many-owners`, `no-key` or `many-keys`. The screen then selects the owner
and asks for the key's PIN (a keypad under the field) and its touch, or for
the touch alone; a lock screen whose account asks neither says "Checking
your security key..." for half a second at least and unlocks. `KEYOWNER` is
not an attempt: it neither counts, clears the counts, delays nor offers the
PIN, and sessiond answers one a second (the others `ERROR busy`; the screen
asks for the last key of a burst). It tells whoever plugs in a registered key
whose account it is, which the key's holder knows anyway. With the lock
screen's card closed a key that comes or goes does nothing, and a sleep
closes the card and cancels the key's attempt under way, so a key left
plugged in never unlocks the screen without the swipe.

**The key's own operations.** Settings' Sign-in page also asks what
key is there, sets or changes the key's PIN, and resets the key, through
sessiond's `KEYINFO`, `KEYPIN set|change` and `KEYRESET` (a session's only;
the greeter cannot ask them) and passkey's `key-info`, `key-set-pin`,
`key-change-pin` and `key-reset`, which passkey-fido2 carries out as
above. What the key is (how many keys, a key's name, whether it has a PIN,
its retries) is told without any secret. Its PIN is checked by the key
alone, which counts the wrong ones itself (eight in all, three per power
cycle), so `KEYINFO` and `KEYPIN` are not attempts of the account: they
neither count, clear the counts, delay nor offer the account's PIN. A reset
erases every credential and the PIN on the key, so it asks the account's
password, counted as a password attempt; once passkey-fido2 says the
password was right (`status verified`) the counts are cleared as by a
password, and later failures are told at once. The key takes a reset only a
few seconds after it is powered, so passkey-fido2 asks the user to plug it
in again (`status replug`, or to take it from the reader and hold it there
again), sends the reset as soon as the key comes back, after looking within
a short time for which of this machine's credentials (of every account) it
held, and removes their lines once the key says it is reset. A reset under
way is cancelled with the key (CTAPHID_CANCEL) when sessiond ends the
request (Cancel, the deadline of 75 seconds, the screen locking or the
machine going to sleep): passkey ignores sessiond's SIGTERM and waits for
passkey-fido2, which passes it to the helper and waits for the key's answer.
Settings is told passkey's own word for a change (`bad-key-pin`,
`key-locked`, `key-replug`, `no-pin`, `pin-policy`, `not-allowed`, ...);
the login and lock screens are told the greeter's words as before.

**Logging in.** passkey-fido2 makes a random 32-byte challenge and the client
data hash `SHA-256("zedbsd.login" NUL name NUL challenge)`. The helper returns
the chosen key's answer, and passkey-fido2 then:

1. finds the public key by the credential ID in the answer, among the
   account's own registrations;
2. checks that the authenticator data's relying party hash is the hash of
   `zedbsd.login`, that its flags say the user was present and verified (as
   the account's choice asks: an unlock without the touch does not require
   the user present, a login without the PIN not verified), and that it
   carries no attested data and nothing after its extensions;
3. checks the signature over the authenticator data and its own client data
   hash;
4. checks the signature count: when the stored count or the new one is not 0,
   the new one must be larger (otherwise `cloned`: the key may have been
   copied). A larger count is stored; the stored count never goes down.

The security keys' device nodes are opened by passkey-fido2 alone while it
runs, and claimed for that time so that no other program can send the key a
request the user's touch would answer. They are never given to the login
screen. On an NFC reader only the contactless slot is used, and a slot
another program holds is left alone.

## sudo

`/usr/bin/sudo` (`userland/base/sudo/`) is set-user-ID root. It authenticates
the caller and then executes the command itself; no parent stays behind. Who
may run what is in [`/etc/sudoers`](#the-rules), which the system does not
ship; without it, root and the members of `wheel` may run any command as any
user.

- **A safe start.** Before it reads anything of the caller's it opens the
  descriptors 0 to 2, records the caller, becomes root in all of its user IDs
  (so the caller can neither signal nor trace it), keeps the environment aside
  and empties it, closes every other descriptor, stops the timers, sets every
  signal to its default, and raises the limits a root command needs. A step
  that fails refuses the run. The limits are not lowered again for the
  command; the caller's umask, with writing by group and others not allowed,
  default signals and only the descriptors 0 to 2 are what the command gets.
- **The identity.** The caller's own account is read from the shadow file
  before anything is asked: an expired entry refuses the caller, a locked or
  missing one too unless a `NOPASSWD:` rule asks for no password, and a file
  that cannot be read refuses. A password field of exactly `*passkey` is not a
  lock: that account has no password and is asked for its PIN or a security key
  instead ([below](#the-pin-and-the-security-key)). root is not asked. The target's groups are
  built from `/etc/group`; the groups only the caller's session holds are not
  passed on.
- **The environment** is built from nothing: the terminal's and the locale's
  variables whose values name no file, the target's `HOME`, `SHELL`, `USER`
  and `LOGNAME`, a fixed `PATH` (or the file's `secure_path`), the variables
  given on the command line and `SUDO_*`. A caller allowed any command (`ALL`)
  may keep the rest too with `-E`
  (which leaves out `LD_*`, `IFS`, a shell's start-up variables and exported
  functions, and keeps the caller's `HOME` and `SHELL`) and may set any
  variable by name; that caller can run `env` as root all the same. Another
  caller's variable that is not allowed, or an environment that does not fit,
  refuses the run.
- **The command** is looked for only in that `PATH`, and the path run is the
  one that was looked at, with its directory made canonical; a rule's path is
  made canonical the same way.
- **The log** has one line per run and per refusal, written before the pause a
  refusal costs; a command that cannot be found or taken is logged as a
  refusal too. Names, paths and arguments have their control characters,
  spaces and backslashes escaped, so that no word of the caller's can look like
  another field or another line.

### The rules

`/etc/sudoers` is read once per run, through the descriptor whose owner, mode
and type were checked: a regular file of root's that others may not write, its
group only when that is group 0, at most 64 KiB. A symbolic link is followed,
and the file it names is the one checked. It has user lists, `%group`, run-as
lists, `NOPASSWD:`, `!` and the settings `timestamp_timeout`, `secure_path`,
`authenticate` and `tty_tickets`
([sudoers(5)](../../userland/base/sudo/sudoers.5)); the last matching command
wins. What it does not support (include files, aliases, host names, wildcards,
environment lists) is an error, never passed over. The reading has four
outcomes:

- **Good:** the file decides. root may run anything whatever it says.
- **Absent:** the built-in rule, root and `wheel`.
- **Wrong** (owner, mode, type, size, a name that leads to no file to read
  such as a link to none or a socket, or any line): no rule of the file holds,
  not even its good lines, so that a refusing line cannot vanish while others
  stay. Only a member of `wheel` may run `/usr/sbin/visudo` with no argument,
  as root, after that member's own password (or PIN or security key, for a
  member without a password), with nothing remembered: without it a system whose
  root password is locked could not be repaired.
- **Unreadable** (no memory, no descriptor, an I/O error): everyone but root is
  refused, the repair too. Were it taken for a wrong file, a caller could open
  the repair by starving `sudo` of resources.

A name of a rule that cannot be looked up refuses the run for the same reason.
A rule does not confine a member of `wheel`, who administers the system, and a
`!` taken from `ALL` stops nothing.

`-l`, `-v` and a run need a password unless the rules say `NOPASSWD:`, or
`!authenticate` for a command without a tag (`-l`: one of the caller's rules;
`-v`: all of them). A command the rules do not allow is logged and refused
before any password, after a pause. Under a file, a command that is not found
is said so to every caller, and logged like a refusal (`command not found`); another reason a command was not taken is told
only to a caller allowed any command (`ALL`). Without the file, someone not of
`wheel` is refused the same way whether the command is there or not.

### The memory of an authentication

For five minutes (or `timestamp_timeout`) after the password, or the PIN or
security key that stood for it, `sudo` does not
ask again from the same session on the same controlling terminal; without a
controlling terminal, from the same parent process; with `!tty_tickets`, from
anywhere as that user. The terminal, the session and the parent are taken from
the kernel's record of the process, not from standard input. A run that goes by
the memory starts
the time anew, so a memory used often enough does not run out; a run that
asks nothing because of `NOPASSWD:`, or by root, neither makes a memory nor
extends one. `-v` asks without running anything, and succeeds also when nothing can be
remembered. `-k` forgets the memory of this place (and the one `!tty_tickets`
keeps) and `-K` every memory of the caller. A
memory that cannot be removed would still stand for the password, so `-k` and
`-K` then say why and fail.

- **What is kept.** One file for each, `/run/sudo/UID.t.SESSION` (a
  terminal's session), `UID.p.PARENT` or `UID.u.0` (the user's), root's own, in
  a directory only root can reach, on the memory file system every boot makes
  anew. It holds the user ID, the kind, the terminal, the session or the
  parent, and the time on the monotonic clock, which no setting of the date
  moves. A record of one kind never stands for another. The password is not in
  it, and nothing made from it.
- **Process IDs.** A session or a parent is told by its process ID, which
  comes again only after about `INT32_MAX` processes have been made; the memory
  is gone at a reboot, and only the same user's programs could wait for that,
  who can already use the user's terminal. So the process's generation is not
  kept.
- **Every doubt asks.** A directory or a file that is not private, a link, a
  size or a field that differs, a time in the future, a kernel that would not
  tell the terminal, or no clock: the password is asked. A directory that others can reach is also told in the
  log.
- **A memory replaces only the password.** The caller's account and the rules
  are checked on every run, so locking or expiring the account, or taking the
  permission away, ends it at once. The log says `METHOD=remembered`.
- **`-S` never uses it**: the password line it would leave unread would reach
  the command. `-k` with a command neither reads nor writes it.

What it does not protect against: the command shares the caller's terminal,
so another program of the same user on that terminal can read what is typed
to it or change the terminal's settings. While the memory lasts, any program
of the same session on the same terminal can use `sudo` without the password;
without a terminal, any program of the same parent process; with
`!tty_tickets`, any program of the user.
A rule that allows a command someone else can rewrite lets that person become
root.

### The PIN and the security key

`sudo --passkey` knows the caller by the account's PIN or a security key
registered for the account in place of the password
(`userland/base/sudo/passkey.c`), the PIN first. An account without a password
(`*passkey`) is known this way with or without the option, and is never asked
for a password. It is used only where a password would be asked: not for root,
not under `NOPASSWD:`, not while a memory stands, and not with `-n`, which
fails first. `--passkey` is a usage error with `-S`, with `-K` and with `-k`
alone. `-S` reads a PIN only for a caller without a password, whose line never
goes to a password check; for a caller with a password the PINs are read from
the controlling terminal alone, so a password line can never reach a key. A
locked or expired account is refused as without it.

The order, each step going on to the next way when it cannot go on, the
password last. An account without a password has no last way: `sudo` logs `not
authenticated`, says `authentication failed` and runs nothing.

1. the caller's user ID is 1000 or more and `/usr/sbin/passkey` can be run;
2. there is a controlling terminal, and `sudo` is in its foreground (`-S`
   needs none);
3. `enrolled` answers for the caller, with a PIN set or a security key
   registered, among the account's sign-in methods (with `-S`, a PIN);
4. with such a PIN, it is asked at that terminal, three tries, and checked by
   `auth NAME pin PIN`. An empty one goes on to the key, or to the password
   without one; with neither it counts as a try. One that is not four to six
   digits is not sent to `passkey` but counts as a try. With `-S` the PIN is one
   line of standard input, read and tried once, and no key is asked after it. A wrong one (`bad-secret`) is asked again; `pin-off`
   ([Failure counts and delays](#failure-counts-and-delays)) and any other
   answer go on at once. `sudo` waits no delay between tries: `passkey` counts
   the wrong PINs and turns the PIN off;
5. with such a key, the key's PIN is asked at that terminal, unless the
   account's `key-pin` is 0 (the choice is made in one place,
   `passkey_pin_needed`); an empty PIN asks for the password, or gives up for
   an account without one;
6. `auth-fido2 NAME sudo PIN` asks the key. It always takes a touch. A USB
   key of the account is used at once. Otherwise the touch is asked for, and
   only an NFC card or key that arrives after a reader was empty for 800 ms or
   more is powered and asked: one lying there from before is not
   (`fido2_tap_step` in passkey-fido2; the reader driver looks every 500 ms,
   so a person lifts the card for a second). With no USB key and no reader the
   answer is `no-key` at once.

The caller is signed in only when the whole answer is `ok uid=` with the
caller's user ID, nothing follows it and passkey ends with status 0. The
memory is then written as after a password, and the log says `METHOD=pin` or
`METHOD=security-key`. Anything else says why in one line, logs passkey's word
as `passkey: WORD`, and goes on; a PIN prompt that is given up ends `sudo`, as
the password's prompt does. A wrong key PIN is not asked again (the key counts
its own wrong PINs).

passkey is run in a session of its own, root in every ID, in `/`, with the
descriptors 0 to 2 alone (2 on `/dev/null`), default signals and an empty
environment: with the real and effective IDs the same, the kernel would not
keep `LD_*` from the run-time linker. While the key is waited for, the
terminal's echo is off and Enter gives the key up; `SIGINT`, `SIGQUIT`,
`SIGHUP` and `SIGTERM` end passkey, put the terminal back and then end `sudo`,
and `SIGTSTP` is held off.

The PIN and the keys are those of the machine `sudo` runs on, whatever the
session: over SSH the key that lights is that machine's, not one at the side of
the person who logged in. What it does not protect against:

- A key that waits does not say why. A `sudo --passkey` that another program
  started (left in the background with a terminal of its own, or in a session
  over SSH) is let through by a person at the machine who touches the key for
  another purpose, when the account does not ask for the key's PIN.
- Another program of the same user can show a false `sudo` and take the PIN or
  the password typed to it, with or without `--passkey`.
- A reader that answers so late that one missed look lasts more than 800 ms can
  count a card left lying on it as new; only an account with `key-pin` 0 whose
  owner leaves the card there is exposed. A program of the same user that may
  use the reader can also make a card left on it go unseen once, so that it
  counts as new; where the key's PIN is asked, as by default, this gains
  nothing.

### visudo

`/usr/sbin/visudo` (`userland/base/sudo/visudo.c`) is not set-user-ID: the
caller's own permissions decide what it may read and write. It edits a private
copy and installs the very bytes it checked, as a new file renamed over the old
one, so a half-written `/etc/sudoers` is never read. The new `/etc/sudoers` is
root's, group 0, mode 0440; another file named with `-f` keeps its owner, group
and mode. A symbolic link is followed and stays. The file itself is locked
while it is edited, and checked after the lock to be still the one at its
name; a file that was not there is linked to its name, so that one made
meanwhile is not replaced. Root's copy is in `/run/sudo`, which only root
reaches ([visudo(8)](../../userland/base/sudo/visudo.8)).

## Security keys for applications

Applications sign in and register with a security key (WebAuthn) through the
compositor (`kl_security_key_manager_v1`,
[Keiland](keiland.md#1-on-zedbsd)). The compositor shows the dialog, takes the
PIN, checks the relying party against the page's origin and speaks to the key;
the application gets only the result. The dialog cannot be covered or typed
into by a program, and a page can only draw something that looks like it.

What it does not protect against:

- A program of the session's user can use a key without the dialog, since the
  nodes are that user's: it can ask the key to sign for any site, learn whether
  a registration exists, lock the PIN with wrong tries or reset a key just
  plugged in, and on a key without a PIN set the first one. What protects the
  user is the key's touch and PIN.
- Such a program can hold a key first, so that the dialog's request ends as
  unusable; and a touch the person gave for something else can be used by a
  program that waits. A card left on a reader has no touch to protect it.
- A debugger of the same user can read the compositor's memory. The PIN is
  zeroed after use and its page is locked where the limit of locked memory
  allows; Linux and FreeBSD may keep it in a core file while a request runs.
- While the screen is captured, the keypad's lit keys can tell the PIN, as on
  the login screen.
- The application's name shown is the program that was connected, not a proof
  of who asks.
- A key that does not answer can delay a logout by about five seconds: the
  compositor waits one second for the keys' threads and then ends, but its
  process is gone only when a write to the key has returned, which the USB
  stack gives up on after five seconds.

## The PDF reader's process

Neither the browser nor PDF Viewer reads a PDF itself: a PDF is hostile input,
so a separate program, `keiland-pdf` (`userland/desktop/pdfhelper/`), reads one
document and draws tiles of it. It holds the pipe of the requests (descriptor
0), the pipe of the answers (1) and the shared file of the pixels (3), and no
standard error. It has no path to a file, no network, no new process and no
other descriptor.

- **zedBSD:** the program that starts it uses `sandbox_spawn`, so the kernel
  confines it from its first instruction. The reader only checks that it is in
  a sandbox.
- **Linux:** the program that starts it gives it only those descriptors, an
  empty environment, limits and no new privileges. Before it reads a byte, the
  reader asks to be killed when the program that started it ends
  (`PR_SET_PDEATHSIG`), checks its limits and installs a seccomp filter. It
  exits without reading if it cannot.
- **FreeBSD** has no such confinement. The browser starts no reader there. PDF
  Viewer there runs the same reader on a thread of its own process: the
  requests and the answers are the same, but nothing confines it, so a PDF that
  takes over the reader takes over the viewer.

The process has limits of memory, CPU time and file size; the viewer's thread
on FreeBSD has none of its own. Neither side trusts the other. The program that
starts the reader checks that each answer is for the request it sent (its
sequence, and the pages or the page and slot it names) and ends a reader whose
answer is not. It copies the pixels out of the shared file before it uses
them, and it does not use a page size outside the protocol's range. The reader
checks every request and ends on one that is not as the protocol says.

To show a document the browser takes from the reader only a status, a page
count, page sizes, flags and pixels. It also asks for a page's links and text,
and takes the boxes, the pages and the URIs (printable ASCII only, one after
another) after checking each one against the protocol's ranges. A reader that
fails at these is ended and the document is not asked for them again, and its
pages go on being drawn; it writes neither a URI nor a character of the
document to a log.

PDF Viewer starts one reader for each document it shows. It opens the file
read-only and sends a copy of its bytes down the pipe of the requests: the
reader gets neither a descriptor of the file nor its path. A file of more than
256 MiB is not given to a reader. Besides sizes and pixels the viewer asks for
a page's text, the table of contents and the image at a point, and uses them
only after checking them against the protocol's ranges. A reader that ends or
fails is replaced, until eight have failed; the document is then given up. The
viewer keeps a document's password while the document is open, for another
reader, and wipes it when the document is closed.

Where the reader is confined, the boundary keeps a PDF that takes over the
reader away from the user's files, cookies and network. It does not judge how
that PDF itself looks, and it does not keep it from using processor time and
memory up to the limits.

## The picture reader's process

A picture from elsewhere is hostile input too. Image Viewer, Files, Photos,
Settings and Phone do not decode one themselves: they have `keiland-preview`
(`userland/desktop/preview/`) read it, a program that can do nothing but
compute. The caller opens the input file and an output file; the program gets
the input as descriptor 0 and the output as descriptor 1, and nothing else. It
reads one file, writes one result and ends, so a file that takes it over holds
no other file and nothing of the next one.

- **zedBSD:** the caller starts it with `sandbox_spawn`, so the kernel
  confines it from its first instruction.
- **Linux:** the caller starts it with only those descriptors, an empty
  environment and limits, and the program installs a seccomp filter before it
  reads a byte.
- **FreeBSD** has no such confinement yet, so the picture is still decoded in
  the caller's own process.

It has limits of memory (1 GiB), time and file size. A small preview is a
binary PPM. Every pixel of a picture, as Image Viewer asks (`--view`), is a
header of 64 bytes and then the pixels (`view.h`), at most 352 MiB, from an
input of at most 192 MiB, made within 30 seconds. The caller does not trust
what was written: it reads it only after the program has ended and been
collected, checks every number of the header and the file's length against
what those numbers make before it takes memory, and then copies the pixels.

The boundary keeps a picture that takes over the reader away from the user's
files and network. It does not judge the pixels themselves, and it does not
keep it from using processor time and memory up to the limits.

## The security chip's node

`CONFIG_DRIVER_TPM` (x86_64 by default) finds the TPM 2.0 the firmware
describes and publishes its node. A chip with the FIFO interface or the
command and response buffer interface is attached. A chip that is started
through a firmware method is attached too; no such machine has been tried.

A TPM 2.0 is one character device, `/dev/securityN`, owned by root with mode
0600 ([`<uapi/security.h>`](../../include/uapi/security.h)). The node carries
whole commands and responses as bytes. What they mean is the user program's
affair; the kernel holds only what a program cannot be trusted to do for
itself:

- **One user at a time.** A program claims the chip and gives it back, at the
  latest with its last close. The claim is asked of the effective user ID too,
  so that a changed mode of the node opens nothing. A claim begins and ends
  with every key and session unloaded, and no program finds another's.
- **A short list of commands.** Seven commands pass, and only with the handles
  a client of the chip needs: the owner to make a key under, no entity to bind a
  session to, loaded keys and sessions for the rest. The chip's ownership, its
  counts, its stored values and its measurements cannot be changed through the
  node. This keeps a program to its purpose. It is not a wall against root.
- **A limit in time.** Each command has one. A command that passes it, or whose
  process is killed, is cancelled at the chip and its response dropped. A chip
  that does not stop either is marked stuck, and the next claim tries to free
  it.
- **The generation.** When the chip loses its keys and sessions (after some
  sleeps, or when it was freed), a number grows, and a command with the old
  number answers `ESTALE` instead of reaching a chip that forgot its context.
- **Sleep and shutdown.** See
  [Power management](power-management.md#the-security-chip).

| Part | Where |
| --- | --- |
| The class: node, claim, copies, times, state, the order at sleep and shutdown | [`include/drivers/generic/security.h`](../../include/drivers/generic/security.h), `src/drivers/generic/security.c` |
| The TPM 2.0: the list of commands, the wait, the kernel's own commands | `src/drivers/tpm/tpm2.h`, `tpm2.c` |
| Its two register interfaces, FIFO and command and response buffer | `src/drivers/tpm/tpm-tis.c`, `tpm-crb.c` |
| Finding it in the ACPI tables: the `TPM2` table, the device `MSFT0101` with its `_STA` and `_CRS`, then the attachment | `src/drivers/tpm/tpm-acpi.c`, called by `src/kern/platform/pcat.c` once the namespace is loaded |

## Shared account core

`passwd`, `su`, `sudo` and `account-admin` share one implementation of the
account rules (`userland/base/common/account.c`):

- **Passwords:** at least 8 printable characters when a user chooses one,
  and different from the one they replace. Hashes are SHA-512 crypt with a
  high round count and 16 random characters of salt from `getentropy`.
- **File replacement:** `/etc/shadow` and the other files are never written
  in place. Under the lock, the whole file is read, the change is applied,
  the result is written to a new file in `/etc` with the original's mode,
  synced, and renamed over the original. Then `/etc` is synced.
- **The lock:** an exclusive `flock` on `/etc/shadow.lock`. `passwd`, `su`,
  `account-admin`, `passkey` and `passkey-fido2` take it before they change
  an account file or `/etc/passkey`. Each of these programs tries for 5
  seconds and then answers that the files are busy. The kernel releases the
  lock when its holder exits or dies, so a crashed tool never leaves it held,
  and a live holder's lock is never taken over. The lock file is never
  removed. Removing it would let a waiter lock a file that nobody else sees.
  `sudo` changes none of these files and takes no lock.
- **wheel:** a user is in `wheel` when it is the primary group or the group
  names the user.
- **Environment:** a command run by `su` as another user keeps only the
  terminal and locale variables of the caller and sets `HOME`, `SHELL`,
  `USER`, `LOGNAME` and a fixed `PATH`. `LD_*`, `IFS`, `ENV` and the rest
  never pass through. `sudo` makes its own environment ([sudo](#sudo)).
