# Remote Files

Status: SFTP and SMB servers are shown read-only, in a window and from a terminal; writing is to come

This document describes how Remote Files shows a place on a server (SFTP, SMB
and later others) as a folder of the home, and where each part of that work
belongs.

## Purpose

A user registers a server and a place on it; the place appears as
`~/Servers/<name>` and every program uses it as it uses any folder.  One
registration is one server, one place, one mount and one process.  Writes are
kept on the local disk until the server has them; nothing a program wrote is
lost because a connection ended.

## Processes

| Process | What it does |
| --- | --- |
| `remotefiles` | the window, and the command for adding, listing and connecting |
| `remotefilesd` | one per user: the registrations, the state, the questions for the user, and the watch over the children; it touches neither the network nor a mount |
| `remotefilesd --serve <id>` | one per registration: one userfs mount and one connection |

A server that stops answering, or a parser that fails, affects only its own
process and mount.

The compositor starts `remotefilesd` for the user while
`~/.local/share/keiland/remote/held` exists (the command makes that file when it
needs the daemon); with no registration there is no process at all.  The command and the daemon
are two packages, `remotefiles` and `remotefilesd`, built from the same
directory of sources.  The mounts are read-only for now: the kernel refuses every
change, and the part that keeps unsent changes is not part of the daemon.

## The backend port

A protocol is one `struct rf_backend` (`userland/desktop/remotefiles/backend.h`):
a table of functions that wait, which the framework calls from several threads
at once.  Adding a protocol is writing one table and listing it.  A backend
only turns a request into its server's words.  The framework does the mount,
the caches, the read-ahead, the record of unsent writes, the sending, the
conflicts and the reconnection.

The rules of the port:

- A path is relative to the top, without a leading or a trailing `/`, `""` for
  the top.
- Each call carries a deadline and a flag that gives the call up
  (`struct rf_call`).  `rf_call_ended` says whether it must end; a backend
  returns within 500 ms after.  A read or a write moves the deadline on as
  bytes arrive.
- A change that was sent without an answer is marked `unsure`, so that the
  framework looks at the server before doing it again.
- A backend never reconnects.  Once the connection ends, every call answers
  `ENOTCONN`; the framework closes the object, opens a new one and reopens the
  files by their paths.
- Questions to the user (a password, a new host key) are asked only during
  `open`, through `struct rf_asker`.
- `close_file` lets go of the file whatever it answers.  It tells what the
  file is after the last write; when a file opened to write was closed and the
  server did not say what it is now, the kind is `RF_KIND_NONE` rather than
  what the open told.
- `look_file` asks what the open file is now, not what its name leads to: it
  answers also when the name was taken by another file or removed.
- `set_file` sets the mode and the times of the open file (`RF_SET_*`).  The
  caller writes nothing through the file afterwards, and closes it.  Setting
  nothing asks the server nothing.
- `close` lets go of the connection and of every file still open on it: the
  framework does not close a file of a connection that ended, and uses none
  after `close`.

### Errno

| errno | Meaning | What the framework does |
| --- | --- | --- |
| `ENOENT`, `ENOTDIR`, `EISDIR`, `EEXIST`, `ENOTEMPTY`, `EINVAL`, `ENAMETOOLONG`, `EFBIG`, `EROFS` | what the word says | passes it on |
| `ELOOP` | a link leads nowhere useful | `ENOENT`, as the mount has no links |
| `EACCES` | the server refused | passes it on; a refused upload waits for the user |
| `ENOSPC`, `EDQUOT` | the server is full | passes it on; uploads stop and wait |
| `EBUSY` | another user of the server holds it | `EBUSY` for a name; an upload tries again |
| `EOPNOTSUPP` | it cannot be done | passes it on |
| `ENOTCONN` | the connection ended | reconnects |
| `ETIMEDOUT`, `ECANCELED` | what `rf_call_ended` said | `ETIMEDOUT` to the program; three in a row end the connection |
| `EPERM` (`open`) | the sign-in or the server's key was refused | does not try again |
| `EAGAIN` (`open`) | nobody is there to answer a question | asks again when somebody is |
| `EPROTONOSUPPORT` (`open`) | no version or cipher in common | does not try again |
| anything else | | `EIO` |

`rf_error_shown` (`call.c`) gives the errno a program sees.

### The contract tests

`tests/remote-backend-check.c` checks the promises of the port against any
backend: lists, what missing and taken names answer, reads at and past the end,
writes and holes, what an open file is after its name was taken or removed,
setting its attributes before the close, renames, long and Japanese names, calls
from many threads, giving a call up, deadlines, a cut connection and a stopped
one.  It knows only `backend.h`, so every protocol passes the same source.  A
fake backend that keeps its server in memory (`tests/remote-backend-fake.c`)
runs it on the host and can cut a connection before or after a change, delay or
fail any operation, hide what a server would not tell, write only what fits, and
change files as another client would.

## The network thread

A protocol that runs over a socket puts it on `link.c`, which knows no
protocol.  The protocol is an engine that does no I/O (`struct rf_engine`,
`link.h`): it takes received bytes, gives bytes to send, is told the time and
finishes what was waited for.  One connection has one thread and one lock, and
every function of the engine is called with the lock held, so an engine needs no
lock of its own.

- `rf_link_dial` connects on the calling thread.  A name is looked up by a
  helper thread (four at most at once, given fifteen seconds); the addresses
  (up to eight) are tried in their order, the next one started 300 ms after the
  one before or as soon as one failed, each given ten seconds or the time the
  configuration says.  The first to connect wins.  A refusal is reported in
  place of another address's error.
- The thread reads only while the engine takes what it is given, so an engine
  that waits for the user stops the server by its own window and does not spin.
  It sleeps until the time the engine's `tick` named (never more than 60 s) and
  is woken by a byte on a pipe when a caller queued something.  A keepalive
  belongs to the engine.
- A caller takes the lock, queues its request with the engine and waits on a
  `struct rf_wait` (`rf_link_wait`).  It looks at its call every 200 ms, so a
  deadline or a given up call ends the wait within 500 ms.
- The first reason the connection ends is kept (`rf_link_state`), every waiter
  is woken with `ENOTCONN`, and the thread ends after sending what the engine
  still had, such as a disconnect.  `rf_link_stop` does the same on request,
  from any thread.

`tests/remote-link-host-test.sh` checks it against a server on the loopback.

## Signing in with SSH

The SFTP backend puts the SSH engine and the SFTP client of `userland/base/ssh`
(`ssh-client-engine.c`, `sftp-client.c`, both without I/O) together as the engine
of a link (`sftp-session.c`).  `sftp-connect.c` signs in on the thread that
opens: it connects the socket, then takes the engine's questions one at a time
while the network thread carries the exchange.  The questions are not asked on
the network thread, so a server that leaves meanwhile is still noticed.

The configuration is read as `ssh` reads it: `~/.ssh/config`, then
`/etc/ssh/ssh_config`, for the host as registered.  `HostName`, `Port`, `User`,
`IdentityFile`, `UserKnownHostsFile`, `GlobalKnownHostsFile`,
`StrictHostKeyChecking`, `PubkeyAuthentication`, `PasswordAuthentication` and
`ConnectTimeout` take effect; a user, a port or a key file of the registration
wins over the file.  Without a user in either the local account is used.  A line
that cannot be read is `EINVAL`, with the file and the line in the detail.  A
host behind a `ProxyCommand` cannot be reached (`EOPNOTSUPP`).  The keepalive
of the file is not used: after the login one goes after 15 seconds of silence,
and the connection ends when two go unanswered.

The identity files are tried in their order, and one that is not there or cannot
be read is passed over.  A key file of the registration is used alone and must
be readable.  The files are read again for each connection and wiped once the
engine has copied them.

### The server's key

Only an `ssh-ed25519` key is accepted.  It is looked up in the user's and the
system's known_hosts, and `BatchMode` is not looked at, as the asker knows
whether somebody can answer.

| The key | What happens |
| --- | --- |
| known for the host | accepted, nothing asked |
| host not known, `StrictHostKeyChecking ask` (the default) | `RF_ASK_NEW_KEY` with `ED25519 SHA256:…`; yes adds the key, no is `ECANCELED` |
| host not known, `accept-new` or `no` | added |
| host not known, `yes` | `EPERM`, `key-unknown: …` |
| another key known for the host | `EPERM`, `key-changed: <file> line <N>`, never asked |
| revoked | `EPERM`, `key-revoked: <file> line <N>` |
| a known_hosts that cannot be read | `EPERM`, `key-unknown: …` |

A key is added as one line in one write, one writer of the process at a time,
making `~/.ssh` (0700) and the file (0644) when needed; nothing is written for
`/dev/null`.  A file that cannot be written does not stop the connection: one
line on stderr, which does not name the server, says so.

### Questions

A passphrase (`RF_ASK_PASSPHRASE`, the subject is the key file) is asked only
when the server would take the key, and a password (`RF_ASK_PASSWORD`,
`user@host`) after the keys; each three times at most, with `again` set from the
second.  When every method is refused the answer is `EPERM`, `password: …` when
a password was refused and `method: …` otherwise.

A question is asked with no lock held, and the time it takes is added to the
call's deadline.  Nobody to answer is `EAGAIN`, and a user who gives up is
`ECANCELED`.  When the server ended the connection while the user was thinking,
the answer is kept, the connection is made once more and the answer is used for
the same question (for a new key, the same fingerprint); a second time gives the
connection's errno.  Every answer is wiped after use, and no password or
passphrase is written to a message.

### After the sign-in

The server's `limits@openssh.com`, when it has it, gives the size of one read
and write (64 KiB at most, 32 KiB when not told; a write is a whole number of
32 KiB, so that a cut one leaves whole pieces of the hashes below).  The top is the folder of the
registration, an absolute path as it is and another under the folder the sign-in
starts in, as the server's `REALPATH` writes it; it must be a folder.  The
extensions decide `RF_CAN_REPLACE`, `RF_CAN_SPACE` and `RF_CAN_FLUSH`.

The connection ends with these errnos, the server's words in the detail where it
gave any:

| errno | When |
| --- | --- |
| `EADDRNOTAVAIL` | the name has no address |
| `ECONNREFUSED` and other errnos of `connect` | no address answers |
| `EPROTONOSUPPORT` | no version or algorithm in common |
| `EOPNOTSUPP` | no `sftp` subsystem, or `ProxyCommand` |
| `ENOENT`, `ENOTDIR` | the folder |
| `ECANCELED`, `ETIMEDOUT` | the call was given up, or its deadline passed |
| `ENOTCONN` | the connection ended otherwise |

Each request of a session is on the heap: a caller that gives up leaves it, and
it is freed when the server's answer comes or the session closes.  At most 64
are under way, and `rf_sftp_room` waits for a place.  The channel's window is
given back only once the SFTP client took all of a piece of data.

`tests/remote-sftp-connect-host-test.sh` checks the sign-in on the loopback
against the host's `sshd` and against one built from zedBSD's sources.

## The SFTP backend

`sftp.c` is the table of the port and reads, `sftp-write.c` changes the
server, and `sftp-request.c` is what both share; the server object is the
place of the sign-in.  `backends.c` lists the tables.  A call on a connection
that has ended is `ENOTCONN` and sends nothing, so a change not sent is never
left in doubt.

A status becomes an errno in one place:

| Status | errno |
| --- | --- |
| `NO_SUCH_FILE` | `ENOENT` |
| `PERMISSION_DENIED` | `EACCES` |
| `BAD_MESSAGE` | `EINVAL` |
| `OP_UNSUPPORTED` | `EOPNOTSUPP` |
| `NO_CONNECTION`, `CONNECTION_LOST` | `ENOTCONN` |
| `FAILURE` and any other | `EIO` |

The server's words go into the call's detail, at most 255 bytes without
splitting a character, other bytes as `?`.  Where version 3 says only that
something failed, one more request tells why: a folder that cannot be opened
whose name is a file is `ENOTDIR`, and a `FAILURE` on a followed name that is
a link is `ELOOP`.  For a change, a `FAILURE` is looked into:

| Change | What the names are | errno |
| --- | --- | --- |
| `OPEN` of a new file, `MKDIR`, `RENAME` without replacing | the name (the target) is there | `EEXIST` |
| `OPEN` to write | it is a folder | `EISDIR` |
| `REMOVE` (any answer but `NO_SUCH_FILE`) | it is a folder | `EISDIR` |
| `RMDIR` (also `NO_SUCH_FILE`) | it is not a folder, or a folder with a name in it | `ENOTDIR`, `ENOTEMPTY` |

Where `OPEN` to write, `WRITE`, `MKDIR`, the `FSETSTAT` of a resize or
`RENAME` still says only that it failed, the space of the top tells a
read-only file system (`EROFS`) or one with no block or no file left (`ENOSPC`); without the
extension it stays `EIO`.  A server that tells no permissions says nothing of the
kind: the top is a folder, any other name is neither.  A name of a list that
is empty, `.`, `..` or has a `/` is left out.

- A list keeps two `READDIR`s under way until the second brought names, then
  eight, so a small folder costs no more than two questions and a big one does
  not wait for each round trip.
- A read keeps up to 32 `READ`s of the server's size under way (2 MiB at
  most) and gives the bytes to the caller in their order.  It leaves places to
  other callers once it has one under way.  A server that cuts an answer is
  asked for the rest, unless the answer ends at the size the open told, which
  is the end of the file.  A range that starts past that size ends there, as
  the server does not say where the file ends.  An empty answer short of the
  end is `EIO`.
- Only a file is opened: a folder is `EISDIR`, and a pipe, a socket or a device
  is `EOPNOTSUPP` without an `OPEN`, which could stop the server's program.
- Closing asks the attributes and closes in one round trip.  The close is sent
  also when the call has ended.  A written file whose close cannot be sent,
  every place among the requests being taken, answers an errno and is unsure.
- A request whose caller gave up is left; a handle that arrives for it later is
  closed.
- Space is the `statvfs@openssh.com` extension of the top; without it
  `EOPNOTSUPP`.
- Writing to a file that is there looks at it first, as reading does; a new
  file is made with `EXCL` and the mode asked for.
- A write keeps up to 32 `WRITE`s of the server's size under way, by the rule of
  reads, and ends at its first failure.  It is unsure when a `WRITE` was sent
  and not answered.
- Flushing is `fsync@openssh.com`; without it flush does nothing.
- An open file is asked with `FSTAT` and its attributes are set with
  `FSETSTAT`, both on its handle.  A written file whose close brought no
  attributes is told as of no kind.
- Version 3 sends the two times as one pair in whole seconds: a change of one
  asks the server for the other first (`STAT` of the name, `FSTAT` of an open
  file).  A time before 1970 or past 32 bits is `EINVAL`.
- Replacing a name is `posix-rename@openssh.com`; without it a rename that must
  replace is `EOPNOTSUPP`.
- A rename that must not replace looks at the target first (`LSTAT`): a name
  that is there is `EEXIST`, and a target that cannot be looked at is that
  errno; in both cases no `RENAME` is sent, since a server that replaces would
  destroy what the name holds.  Version 3 has no request that does both in one
  step, so a name another client makes between the look and the `RENAME` can
  still be replaced by such a server.  On a server that folds case, a rename
  that changes only the case of a name finds the name there and is `EEXIST`.

`tests/remote-sftp-host-test.sh` checks it against servers on the loopback,
among them one that answers badly, one whose extensions are refused and, where
the host lets a user mount one, one over a small and one over a read-only file
system; it runs `tests/remote-backend-check.c` against the sftp server with
and without its extensions.

## The SMB backend

**The table** (`smb.c`, the read in `smb-read.c`, the other changes in
`smb-write.c`) works on a signed-in connection (`smb-connect.h`); the server
object is that connection's place.  Files can be opened to write or made,
written, resized, flushed, given times and closed, folders made, and files,
links and empty folders removed and renamed.  The table says it may set times,
flush and replace in one step (`RF_CAN_TIME`, `RF_CAN_FLUSH`,
`RF_CAN_REPLACE`), and says read-only only when the share's maximal access
gives neither writing a file's data nor adding to it.  A mount still takes no
change: no child of the daemon gives it a place for what is not sent.  A status of the server
becomes its errno by `smb_status_errno`, and its name goes into the call's
detail.  Names are taken as case-insensitive (`RF_CAN_FOLD`), as SMB servers
are as a rule, so the framework takes a name from the list of its folder.

- A path is the folder of the registration and the path under it, at most 4095
  bytes.  A registration that names no share has no files: every path is
  `ENOENT`, and only the list of shares (`browse`) asks the server.
- What is shown: a folder is `0755`, a file `0644`, a file with the read-only
  attribute `0444`.  A time the server leaves out is not told, and the file's
  number only when the server tells one.
- A symbolic link or a junction the server lets be opened is shown as the file
  or folder it leads to, in a list as in a look, and no name is ever a link.
  Only a name marked as a reparse point costs one more open in a list; other
  reparse points stay what the framework leaves out.  A link the server itself
  follows is already shown as its target; one that leads to a folder above it
  makes a tree without end for a program that walks it.
- A list asks for the first names with the open of the folder and then page by
  page, gives each page before the next, and closes the folder without waiting.
- An open or a look is asked once more when the server says the name is not
  there, as a name being replaced can be missing for a moment.  A name that is
  being made is asked for once.
- A change that was sent without an answer sets the call's `unsure`, whether
  the connection ended, the time ran out or the call was given up; the server
  may still carry it out.  A call that finds the connection already ended is
  `ENOTCONN` and sends nothing.
- A write keeps up to 16 `WRITE`s under way.  A server that takes less than it
  was asked is sent the rest.  After a refusal no more is sent, the answers of
  those under way are waited for, and the first refusal in the order of the
  range is the answer.  A full disk (`ENOSPC`) or quota (`EDQUOT`) leaves what
  was written before it; nothing is taken back.
- A resize sends the size alone, never together with times, so a refused size
  leaves the times as they were.
- `look_file` asks the server about the handle (a `QUERY_INFO` alone), so it
  answers also when the name is gone; the kind is the one the open told.
  `set_file` sets the times on the handle, never with a size: a link the open
  followed keeps its own times and the file takes them.  The permission bits
  are `EOPNOTSUPP` here too, and a file opened only to read may be refused.
  On Windows, a write after a time was set would leave the time as set, which
  is why the caller writes nothing after `set_file`.
- Times are kept to 100 ns, and one not given is left as it is.  A time before
  the year 1601 or after 9999 is `EINVAL`, and the permission bits are
  `EOPNOTSUPP`.  A time asked of a link or a junction is `EOPNOTSUPP`: the link
  would keep it and not the file shown.
- A read-only attribute is left as it is, and opening such a file to write is
  `EACCES`.  A file another client holds without sharing writes is `EBUSY`.
- A removal marks the name for the server to remove: 0 says that the server
  took the mark.  A name another client holds open stays (a look says `EBUSY`)
  until it lets go, and one the server then fails to remove stays too; only a
  new list or look shows it.  A read-only file is `EACCES`, and nothing here
  takes the attribute off.  A folder with names in it is `ENOTEMPTY`.
- A link or a junction is removed or renamed itself.  Nothing is removed
  through a link: every folder on the way is looked at, from the top of the
  registration down, and a removal behind a link or a junction is `EACCES`.
  The registration's own folder may be a link.  A server that does not mark its
  links as reparse points is not seen through, and a folder that becomes a link
  between the look and the removal is taken as what it then is.  A link to a
  folder is listed as a folder, so removing it as a folder is `ENOTDIR`;
  removing it as a file removes the link only.
- A rename that replaces nothing is one step of the server, and a taken name is
  `EEXIST`.  A replacement refused with `STATUS_ACCESS_DENIED` (a target held
  open, also by our own handle) is asked again for up to 1 s; then what is at
  the two names gives the errno: a folder where a file would go `EISDIR`, a
  file where a folder would go `ENOTDIR`, a target that is there `EBUSY`
  (`EEXIST` for a name collision), else the refusal's.  In a folder that may not
  be changed a replacement of a name that is there is `EBUSY` too, since the
  server refuses both with one status.  A folder does not move into itself
  (`EINVAL`), and one with an open file inside does not move (`EACCES`).
  Whether a folder may replace an empty folder is the server's to say.  A
  replacement over a link to a file replaces the file the link leads to, and
  the link stays.  While a file is replaced, a server may answer once that its
  name is not there; the open or look that asks again hides it.
- A flush asks the server to put the file on its disk (`RF_CAN_FLUSH`).  A
  server set up not to wait for its disk (Samba with `strict sync = no`)
  answers success anyway, and nothing here can tell.
- A folder is made with its handle closed, and the close awaited, before the
  answer.
- The version of a written file is what its close told.  A close the server
  refuses or does not answer is its errno, and the file's facts are then not
  told (`RF_KIND_NONE`).  Until a flush or a close the server may report an old
  time for a written file, so another client's write of the same size is not
  seen until it flushes or closes.  A file that another client removed or
  replaced while it was open can still be written and closed with success; only
  looking for its name shows that.
- A read keeps up to 16 `READ`s of the server's size under way and gives the
  bytes in their order.  A piece made short, by the server or by a lack of
  credits, is asked again from where it stopped.  The file ends where the
  server says so; a range that starts past the size the open told ends at that
  size.
- Closing a file that was only read takes the attributes from the close when
  the request is sent, and succeeds also when it cannot be: the server closes
  the handle with the connection.  Closing the server frees the files still
  open.
- Space is that of the share: its size, and what this account may still use.
- A sign-in names the session of the connection this process closed last (the
  client's `previous_session`), so the server ends that session first and drops
  what was still on its way from a connection that was cut.  A connection that
  is still open is never named.  A sign-in that fails keeps the number for the
  next one.

**The list of a host's shares** (`smb-browse.c`, the backend's `browse`, for a
registration that names no share) connects the share `IPC$`, opens the pipe
`srvsvc`, binds the interface and calls NetrShareEnum at level 1, the bytes
made and read by the codec of `libsmbclient` (`smb-rpc.h`,
[smb-client.md](smb-client.md)).  The answer is collected whole, and the pipe
and `IPC$` are let go of, before the first share is told; only disk shares
that are not hidden are told, in the server's order, with their comments.  A
share connected after its caller gave up is let go of when the answer comes.
A server that refuses the pipe or the list gives that errno, `EACCES` as a
rule.

`tests/remote-smb-host-test.sh` checks the reading against the fake server,
under the several ways a server can sign, encrypt, limit and cut, and against a
Samba of its own where there is one; `tests/remote-smb-write-host-test.sh`
checks the changes the same way, with the results read from the share's
directory; `tests/remote-smb-browse-host-test.sh` checks the list of shares
against the fake server.

## Names

Names are strings of bytes and are carried as they are, UTF-8 or not; neither
their Unicode form nor their case is changed.  A part of a path is 1 to 255
bytes, not `.` or `..`, without `/`; a whole path is at most 4095 bytes
(`names.c`).  On a server where names differ only in case
(`RF_CAN_FOLD`), only the spelling a list gave exists; creating another
spelling says `EEXIST`, and renaming only the case is passed to the backend.
Case is folded by tables of the program's own for ASCII, Latin-1, Greek and
Cyrillic, not by the locale.

A server and a place in it can be written as a URL (`target.c`):
`sftp://[user@]host[:port][/path]` and
`smb://[[domain;]user@]host[:port][/share[/folder]]`, the host of an IPv6
address in brackets.  SFTP's path is absolute; with none, the folder is the
one the sign-in starts in.  A URL with a password is refused, so that one never
stays in a history or a file.

What programs see of the server's names is kept by `folder.c`.  A name the
server does not show as a file or a folder (a device, a socket), or one no
program could use (longer than the server allows, with `/`, `.` or `..`), is
left out of lists and answers `ENOENT`; the count of those left out is printed
once per list.  Of two equal names in a list the first is kept.  On a server
where names differ only in case, a name is found through its folder's list, so
that only the list's spelling exists.

## Lists and their age

A question to the server is about one name (a look) or one folder (a list),
and is asked once however many wait for it; each waiter is then answered from
the cache.  The cache holds each folder's list and the attributes told on their
own for a node; of the two the newer is used.  A name that a list still in date
does not have is `ENOENT` without asking.

- A list is good for attributes for 3 seconds, and for `ls` for 1 second, from
  when the call that told it began.  A call that took long adds 4 times (lists
  for attributes) or 2 times (for `ls`) that to the time, or a slow server's
  list would be old before it was read.  A change made by somebody else shows in
  `ls` within a second and in `stat` within three on a quick server.
- So `ls -l` after `ls` costs no further question.
- A list answered from the cache is made on a worker, so that a big one keeps no
  receiving thread.
- The attributes of one name are asked for when no list of its folder is in
  date; a look that answers `ENOENT` forgets the name and makes the folder's list
  old.  A list that says its folder is gone or no folder forgets the folder
  (`ESTALE`).
- While there is no connection nothing from the cache is shown.  A request
  waits for a reconnection as long as the grace allows, then answers
  `ENETUNREACH`.
- A request waits for at most 10 seconds (a look) or 25 seconds (a list), then
  answers `ETIMEDOUT`; while the server is silent, at once.  The call under way
  goes on and fills the cache.
- A list may have at most 1,000,000 names (`EFBIG`).  The names of a list get
  their numbers 4,096 at a time, so that others are served meanwhile.

## Links

A link is shown as what it leads to: a link to a folder is a directory and a
link to a file a file, with the target's attributes.  These are shown as a
file of size 0 and mode 0 (with the link's own times):

- a link that leads to nothing, to itself, or to what may not be seen;
- a link to a folder that is a folder above it (by the words of the link folded
  from its folder, or by the identity the server gives, when it gives one), so
  that a walk of the tree ends;
- a link to a folder that is already below four folders reached through links.

Following links has a budget: 2 seconds each and 5 seconds for all those of one
list.  A link past it is listed as a file and its attributes are asked for when
somebody wants them.  The next list within 60 seconds reuses the kind of a
link whose modification time did not change.  A program cannot make or read a
link: a target is a path on the server, not on this machine.

## The mount

One server is mounted read-only with userfs on `~/Servers/<name>` (`mount.c`).
`~/Servers` is a directory of the user's own with mode 0700, never a link; the
mount's directory is empty with mode 0500, and one with anything in it is left
alone (`EEXIST`).  A directory the daemon used before is taken over, also with
the mount an earlier daemon left.  The source of the mount is
`<scheme>:<host>`, cut to the 31 bytes the mount table holds.

Two threads take the kernel's requests (lookup, getattr, opendir, open, fetch,
release, and modify and sync on a mount that writes) and never wait for the
server: what is known is answered at once, the
rest later from a worker.  Files are read as "Reading" says; an open one's
attributes stay those of its open.  The space of the server is asked at the
mount and, at most once a minute, when a request comes, if the server tells it.
The kernel's node 1 is the top of the folders.  The mount is read-only unless
the one who mounts gives a directory for what is not sent (`edits`, see
"Writing"); the children give none yet, so the kernel refuses changes with
`EROFS`.  The owner of a mount is told from a thread of the mount of a change
that is not on the server and stuck, or no more (`troubled`, see "Writing").
`rf_mount_unsent_list` lists every change of this run that is not on the
server; `rf_mount_unsent` counts them, with those an earlier run left.  The
permissions of the server that anybody
has are the user's: a mode is `(m | m >> 3 | m >> 6) & 7` as the owner's bits and
the rest as told; without a mode, 0644 for a file and 0755 for a directory.
A time the server did not tell is the modification time's.

Closing goes in this order, so that every request is answered before the
channel is closed: the receiving threads, the waiting requests of the folders,
the open files and the changes (`ECANCELED`), the server, the workers, the open
files, the changes, their records, the folders, the copies, the session.  A mount taken away by
`umount` is reported once to its owner.  A user may have 12 userfs mounts.

## The node tree

Each mount keeps the names the kernel was told about as a tree of nodes
(`node.c`).  A node's number is `(boot seconds << 32) | sequence` and is not
used again while the mount lasts.  Nodes are found by number and by folder and
name.

- A renamed folder keeps the numbers of all below it; what had the new name
  leaves the tree and lives only while something holds it.
- The kernel says nothing when it forgets a name, so the tree keeps at most
  200,000 nodes and lets go of the least recently used ones that nothing holds
  and that have nothing below them in the tree.  A number let go of answers
  `ESTALE`, and the kernel looks the name up again.  When everything is held,
  the tree grows past the limit rather than refuse.
- The tree takes no lock of its own: the framework guards it with the same lock
  as the caches of lists and attributes.
- Nothing in it recurses, so a deep tree cannot use up a thread's stack.

## The connection

Each mount has one keeper of its connection (`server.c`).  A thread of its own,
the connector, is the only one that opens, checks, stops and closes the
backend server; every other call is made between `rf_server_enter` and
`rf_server_leave`, on the connection that stands then, and a drop waits for
those calls before it closes the server.  Each connection has a generation, so
that a file opened on an older one is known to be gone.

| Phase | When |
| --- | --- |
| connecting | the first try, or a connection that was lost less than 10 minutes ago |
| connected | the server answers |
| offline | the first try failed, or a lost connection could not be made again for 10 minutes; the tries go on |
| question | `open` answered `EAGAIN`: nobody was there to answer; waits for a retry |
| failed | `open` answered `EPERM`, `EPROTONOSUPPORT`, `ENOENT`, `ENOTDIR`, `EACCES`, `EINVAL`, `EOPNOTSUPP` or `ECANCELED` (the user gave up a question); waits for a retry |

A lost connection is tried again at once, then after 1, 2, 4, 8, 16 and then
every 30 seconds.  A retry (`rf_server_retry`, for a change of the network or
the user's word) tries at once and starts the waits over.

A connection ends when a call answers `ENOTCONN`, when the backend's `state`
says so (looked at at least every 15 seconds), when three calls in a row answer
`ETIMEDOUT`, or when a look at the top gets no answer.

- **Grace**: for 10 seconds after a loss, or after the start, a call waits for
  the connection instead of failing; after that it fails with `ENETUNREACH` at
  once.  What was cached is not shown while there is no connection.
- **Silence**: when a call has waited 5 seconds and nothing arrived, the server
  counts as silent, and questions about names answer `ETIMEDOUT` at once.  The
  calls under way are not given up: a disk that was asleep answers late, and
  its answer ends the silence.  A change that is slow (a patient call) is no
  silence.  When no call is left, the connector looks at the top (20 seconds);
  no answer drops the connection.
- **Sleep**: a jump of the wall clock against the monotonic one, or a watch
  that took far longer than asked, means the machine slept.  The next calls
  wait for a look at the top that may take 3 seconds; no answer drops the
  connection.  A retry on a standing connection does the same.

The lock order is the names' lock, then the keeper's lock or the lock of the
workers' queues; the last two are leaves, held around no call into another lock,
no backend function and no callback.  All waits use the monotonic clock.

The workers (`work.c`) that make the calls are started per mount; some of them
take only the short questions about one name, so that a large list or read never
keeps a name waiting.  Closing the workers runs what still waits.

## The copies on the disk

What was read is kept in a directory of the mount (`cache.c`, `cache-map.c`),
so that a file opened again in the same content is not fetched again.  The
cache knows nothing of the mount or the network.

- A copy is a file of the size of the remote one, with holes where nothing has
  come yet; `units.c` keeps one bit for each 64 KiB unit that is there.  Its
  number, `(start seconds << 20) | sequence`, names the file
  (`<16 hexadecimal digits>`).
- When a copy is given back with bytes in it, its record `<number>.map` is
  written as a new file and renamed into place: a header of text lines (the
  version, when the copy was made and last used, a mark of the machine's boot,
  whether it was flushed, the remote path with other bytes than printable ASCII
  as `%XX`) and the bits.  A record that lacks a line, has another length, does
  not agree with the size of the file or cannot be read deletes both files.
- A copy is used again for an open when its version is the same by the size and
  by every field both know (modification and change time, change count,
  identity), and the file had not changed within 2 seconds before the copy was
  made: a server's time has a grain, so a later change in the same grain would
  not show.  Without a modification time a copy is not used again.
- A path in use gets a second copy; the one given back last stays.
- A file that is changed moves out of the copies into the changes' directory
  (see "Writing"), and back when the server has it.
- A copy of 16 MiB or more is flushed to the disk with its record.  A smaller
  one is not, so after a restart of the machine it is deleted, as its bytes may
  be lost.
- Deleted when the cache opens: copies without a record, records without a
  copy, half written records, copies not used for 30 days.  At most 20,000
  copies are kept, the least recently used going first.  The cache opens only
  after the mount stands again, so that the kernel no longer uses the files of
  an earlier run; while the mount may still use a file (the daemon ending with
  files open), its bytes are not deleted.
- Room: the disk keeps `max(2 GiB, min(20 GiB, a tenth of it))` free.  Below
  that, copies nobody uses are deleted, 16 at a time, the least recently used
  first.  A disk too small to keep that much still reads while the bytes and
  64 MiB fit; else the read fails with `ENOSPC`.
- An empty file has no record; it is made anew at each open.

The cache has one lock, not held while a file is read, written or deleted.
Its functions wait for the disk, so the threads that receive the kernel's
requests do not call them.  `tests/remote-cache-host-test.sh` checks it.

## Reading

A file a program opens is served from a copy on the disk (`content.c`).  The
kernel is given a file of the copy at the open and reads it itself once the
units are there; it asks for the others with FETCH, and the daemon writes them
with `userfs_fill`.

- **Open**: what the server knows of the file is asked again when it is older
  than a second.  A folder is `EISDIR`, a file over 1 TiB `EFBIG`, a broken
  link `ENOENT`, truncating `EROFS`.  The copy of the same version is taken
  (see above); when every unit is there, the reply says so and the server is not
  asked at all.  Else the first MiB is brought at once.  An empty file is
  always all there; its copy is not kept, so a file of a server that tells 0 as
  the size of what is not empty shows nothing.
- **Fetch**: units the copy has from an earlier time are told to the kernel
  (`userfs_present`); the call waits for the others.  A waiting fetch is served
  before anything is read ahead.
- **Transfers**: at most 2 for a file and 4 for the mount at once; when the 4
  are taken, the file whose last one started the longest ago goes next.  One
  brings two seconds of the measured speed, from 256 KiB to 8 MiB, so that on a
  slow line every file goes on within the kernel's 60 seconds.  Each whole unit
  is given to the kernel as soon as it has come.
- **Read-ahead**: a fetch that starts within 1 MiB of where the last one ended
  is sequential; the window starts at 1 MiB and doubles, up to 4 seconds of the
  line and 32 MiB.  A jump drops it and gives up what nobody waits for.
- **A file that changes while open**: the programs read on from what the server
  has now, the name gets a new node, and a copy of a file whose open on a new
  connection differs, or that ended short, is not kept.  What is past a new end
  is `EIO`.
- **A lost connection**: what is there still reads; the rest waits for the new
  connection within the grace, else `ENETUNREACH`.  A server that sends nothing
  ends a read with `ETIMEDOUT` within 45 seconds.
- **Release**: the transfers of the file are given up, its copy is given back
  and the server's file closed, on a worker.  A file the daemon ends with while
  it is open keeps its bytes, which the programs still read.

`tests/remote-read-host-test.sh` checks it, and times a long file over a slow
server with and without the read-ahead.

## Writing

A mount that is given a directory for what is not sent takes changes of files
that are there (`content.c`, `change*.c`, `edit.c`).  Making, removing and
renaming are not done yet (`EOPNOTSUPP`).  No child gives that directory yet,
so every mount is read-only.

### A change and its record

A change keeps the whole file on the disk until the server has it.  Its record
(`<number>.edit` beside its bytes `<number>`) is text with a checksum, written
as a new file and renamed into place, and says `OPEN` while programs may still
change the bytes, `CLOSED` once they are whole on the disk, and `SENT` once the
server has all of them or nobody wants them.

- **MODIFY**: every unit of the open file is already there.  The units of the
  bytes are hashed in memory (64 KiB each, at most 10 seconds; an unknown one
  is sent; none is hashed when an earlier run left a change of the path with a
  part on the server), the record is written and flushed, the copy's file moves into the
  changes' directory, and only then is the request answered.  Any failure
  answers `ENOSPC` or `EIO` and changes nothing.  A server that only reads, or
  that tells neither a time nor a count of changes, refuses with `EROFS`.  A
  truncating open begins an empty change and does not touch the server.
- **What the server has** is known as hashes of each 64 KiB unit of its file,
  one for each 32 KiB piece begun (`edit-hash.h`).  A table in memory holds
  what the server is known to have.  The file `<number>.hash` beside the record
  says, for each unit, what the server held before the last write of it began
  and what that write sends, and in its header the size of the server's file
  and the size the writes under way leave it, so that what a cut send left can
  be told from another's ("After a send that was cut", below).  It is made and
  flushed before the record says that something is on the server, and made
  again for a round that begins with nothing there, so that no older content
  stays in it; its entries are written before each write without a flush, up
  to 256 in one write.  A file that cannot be made or kept true is taken away,
  and when that fails too nothing is written yet and it is tried again.  A
  header or entry that cannot be believed says nothing is known.  It goes with
  its change, before the record; one of no record and no bytes is removed when
  the changes are opened.
- **While a change is there**, the file is served from it: an open asks the
  server nothing, so it works while the connection is lost, and the name shows
  the change's size and times.  The name and the folders above it stay also
  when the server says that they are not there, though the folder's list no
  longer has the name; so a file that is opened again goes on in the same
  change.  Another node with a change of the same path is refused with
  `EBUSY`.
- **Release**: the bytes are flushed, the record says `CLOSED`, and one of two
  sender threads sends the file.
- **A file that stays open and grows** is also sent, every 10 seconds: only
  what it has past the server's end, up to its last whole 64 KiB unit.

The local bytes leave the directory in two cases only:

1. The server has the last release: the last round passed both checks of the
   version below, nothing was released or written while it ran, the bytes are
   not doubtful, and the record says `SENT` durably.  The bytes move back to
   the copies of the files read, as a copy of that version, and the name keeps
   the times the programs saw for as long as the server's version stays.
2. Nobody wants them: a truncating open that was never released as changed and
   sent nothing to the server (its fsyncs, if any wait, are answered `EIO`),
   or an older change that a newer truncating open replaced, once the newer one
   is `CLOSED`.

What a daemon leaves when it ends is kept; the next one counts it and does not
send it yet.  A record that cannot be read is counted and left.

### Which version is the change's own

The change knows the server's file by the version it last saw (`seen`: size,
times and the server's marks where it has them), whether it has sent anything
since (`sending`), and the least and the most length that its own writing can
have left (`size_low`, `size_high`):

| What happened | `size_low` | `size_high` |
| --- | --- | --- |
| the file was opened (length S) | S | S |
| a write up to E went well | max(low, E) | max(high, E) |
| a write up to E failed, was given up or ran out of time | unchanged | max(high, E) |
| a resize to N went well | N | N |
| a resize to N failed, was given up or ran out of time | min(low, N) | max(high, N) |
| a version of length Z was taken | Z | Z |

**The open file** (`look_file`, or what the close tells) is the only source of
a new version:

| What it tells | Then |
| --- | --- |
| nothing (the close did not say) | not taken: what was sent stays unknown, and if the file still is `seen`, what it has is read back and what differs is sent |
| something that is no file | not taken, `ESTALE` |
| nothing was written through it, and it is `seen` | taken (nothing changes) |
| nothing was written through it, and it differs | not taken, `ESTALE`: another wrote |
| something was written, and the length is from `size_low` to `size_high` | taken: `seen` becomes it |
| something was written, and the length is outside | not taken, `ESTALE`: another appended or cut |

**The name** is then looked at, and must show the version taken; another length
is `EIO`, tried again a few times, anything else that differs `ESTALE`.  The
name's version never becomes `seen`.

A version that is not taken leaves `seen` and `sending` as they were, so the
next round, or the next daemon reading the record, finds a server's file that
does not match, and compares it (below) before anything is written; it stops
when the file holds what another wrote.

### After a send that was cut

A connection lost in the middle of a send, or a close that did not tell, leaves
the server's file in a version the change never saw.  When something may be
there (`sending`), what was sent is not known to have arrived and the file
opened for the next round is not `seen`, it is read back and compared
(`change-reconcile.c`), all of it:

- Its size must be one the round could have left, which found it B bytes long
  and leaves it T long (the header of the marks): B or T when it is cut, from B
  to T when it grows.
- Each 32 KiB piece must be what the last write of it sent; or the local bytes
  at the same place; or what was there before that write, as far as it reached,
  followed only by local bytes or only by zeros.
- Before the reading, the grain of the server's times is waited out, and after
  it the open file must still show the version read.  A version that moved, or
  a short read, is compared once more, and then the round fails with `EIO` and
  is tried again.  A comparing that gives way or loses the connection goes on
  from the units it had while the version is the same; one that fails to read is
  tried again, and is not taken for another's.

A file that is all the change's own becomes `seen`, the hashes of what was read
are what the server has, the record says that a part is there, and the round
sends what differs (all of it while a flush is owed).  Anything else, marks that
are missing or unreadable, a piece with no hash and a file that may only be
written block the change with `ESTALE`, and nothing is written.

### One round

1. A file left to be closed is closed first, and its version taken.
2. The server's file is opened to read and write (to write only where the
   server does not let it be read) and must be `seen`, or, after a cut send, be
   found the change's own by comparing; with the file kept open, the name is
   looked at.
3. The units of its file up to the local length whose hashes are not known (a
   truncating open knows none, a MODIFY what it hashed) are read from it, so
   that only what differs is sent and what it had is kept.  It gives way as the
   sending does, and while an fsync waits no more is read after 10 seconds; a
   server that refuses leaves them unknown, and they are sent.
4. A longer file is cut first, so that each unit changes for one reason at a
   time.  Before a cut in the middle of a unit, the unit's head is read, which
   is what it holds after.
5. When the local file is longer than the server's, what is past the server's
   end is sent: without room for it, what was there is still as it was, and can
   be cut back.  The head of the unit the end is in is read first, and that
   unit's part is written up to each multiple of 32 KiB in turn.
6. The units whose hashes differ from what the server has are sent from the
   start, then the length is set when it still differs, after another look at
   the open file.
7. The server is asked to flush.
8. While a program still writes and the server flushes to its disk
   (`RF_CAN_FLUSH`), the open file is asked, its version taken, the record
   saved and the name looked at; the file stays open.
9. Else the open file is closed, its version taken, the record saved and the
   name looked at.  In the last round (nothing released since it began, and no
   program writing) the time the programs saw is first set on the open file
   (`RF_CAN_TIME`): on the open file, before the close, as nothing is written
   after it and a time set by name could land on another's file.

Before the first write, cut or setting of the time of a round, what the server
has is kept in the marks on this disk, and then the open file is asked once
more and must be `seen`, so that nothing another wrote while the file was read
or the marks were kept is written over; only the saving of the record, with its
flush, is between that check and the write.  Where the file cannot be asked,
nothing is written.  With a part already sent, the open file must be `seen` also
before the marks are kept, so that what another wrote while the file was read is
never kept as what was there before; a version that is not `seen` at either look
may be the change's own late write, so the round fails with `EIO` and the next
one compares.

A flush that fails (but not one that is only late), a close that fails, or a
write the server answers with an error of its own may leave bytes on the server
that it did not keep, though they can still be read.  From then until a flush
goes well nothing on the server is taken to be there because it reads back, and
everything is sent again (a comparing after a cut only tells whose the file is);
a change that a newer truncating open holds gives this on to it, and so does a
change an earlier run left with a part on the server, to the path's changes of
this run.

While something may not be flushed, what the server is known to have holds only
on the connection it was learned on: on a new one it is read back, so a server
that lost what it took (it lost its power) is found, and what differs is sent.

A round gives way, between two calls, to who wants the change and, when no
other sender is free, to another change's waiting fsync.

### When the server or the connection fails

A round that stops (it gave way, the server is silent, the time ran out, the
disk here is full or the server refused) writes no more through its open file:
the next thing done with it is its close, which is tried at once or later by a
sender, and the next round opens and compares again.  A close is not given up
for who wants the change, as what it tells is the version of the change's own
writing; a truncating open takes such a file over from the change before it,
and one thrown away unused gives it, or the version its close told, back.

A write is given 20 seconds without progress; a flush one second more for each
MiB written since a flush last went well, at most ten minutes, and so is a
close while something is unflushed.  A MODIFY or a truncating open waits at most
25 seconds for a sender to let go.  A lost connection is tried again after a
second and then less often, at most every 30 seconds; `EBUSY` waits longer;
`EIO` is tried three times.  Then, or for an error that would not go away
(`EACCES`, `ENOSPC`, `ENOENT`, a file that holds what another wrote), the
change is blocked until it is synced, or changed and released, once more.

A change that blocks with only what the file grew by sent has the server's
file cut back to its former size: the look at the open file, a resize, the
close, and the record saying that nothing is there.

| What fails | The server's file | Here | fsync | Then |
| --- | --- | --- | --- | --- |
| a save, a truncating open or another fsync during the send | partly new | kept | — | the open file is closed, its version taken, and the send goes on |
| another appends or cuts during the send | mixed, the other's in it | kept | `EIO` | blocked `ESTALE`, a part there |
| another renames a file over it, during the send or after the close | the other's | kept | `EIO` | blocked `ESTALE` |
| another writes the same size around the setting of the time | the other's when after the close; unknown before it | kept, or done | — | blocked, or done |
| the server is silent for a few seconds | partly new, whole later | kept | waits its time | closed and gone on; not read as another's |
| the connection is cut | maybe partly new | kept | waits once, then `ENETUNREACH` | the version matches, or the file compares as the change's own: what differs is sent (all after a failed close); else blocked `ESTALE` |
| the flush is slow | the new contents | kept | `ETIMEDOUT`, or 0 while the sending goes on | only the flush is asked again |
| a flush or a close fails | maybe not kept | kept | its errno | all of it sent again, nothing read back until a flush goes well |
| the server refuses a write | maybe not kept | kept | its errno | as above |
| the marks cannot be made and the old ones cannot be taken away | unchanged | kept | `ENOSPC` | tried again |
| no room for what the file grew by | the former contents (a new time) | kept | `ENOSPC` | blocked, no part there |
| an overwrite is refused | partly new | kept | its errno | blocked, a part there |
| the flush of the disk here fails | what was sent before | kept, doubtful | `EIO` from then on | blocked, doubtful; saving from empty repairs |
| the flush of the disk here fails for a while (`ENOMEM`, `EINTR`, `EBUSY`, `EAGAIN`) | unchanged | kept | waits | tried again |
| the close tells no version | the new contents | kept | `EIO` | as a cut connection |
| the file is removed on the server | none | kept; an open shows the bytes here | `ENOENT` | blocked `ENOENT` |
| it is removed and another makes a new one | the other's | kept | `EIO` | blocked `ESTALE` |

The owner of the mount is told when a change blocks, when its disk may have
lost bytes, and when it waits, after a failure or for a server that is gone,
with a part of it there (the reason, whether the server's file has a part, and
whether the disk is doubtful), once for each new state; and once that nothing
is the matter any more, when a round goes through while programs still have
the file (an ended change is told as ended).  A round that only gives way, or
a sending under way, is not told.

### When this disk fails

Before a byte is sent, the change's bytes are flushed through a descriptor that
has been open since the change began: the system tells a failed write-back once
to each open file, so only such a descriptor is sure to see it.  A failure that
passes (`ENOMEM`, `EINTR`, `EBUSY`, `EAGAIN`) loses nothing and is waited out.
Any other may have thrown bytes away: the change is doubtful, its record stays
`OPEN`, nothing of it is sent again, every fsync of it answers `EIO`, and it
stays blocked, whatever is released or synced, until the file is saved again
from empty (a truncating open); the new change, once durable, replaces it.  A
change that is already durable is not flushed again.

### What fsync promises

fsync flushes the bytes here, sends the file once and asks the server to
flush, then answers 0.  After 45 seconds it answers 0 also when the sending
went on in the last 15 seconds: the bytes are durable on this disk and are
still sent, but the server does not have them yet; a failure after that is told
and listed, not answered to that fsync.  Else it is `ETIMEDOUT`; while the
server is away, `ENETUNREACH`; a refusal, its errno.  A server without a flush
(`RF_CAN_FLUSH`) may lose what an fsync answered 0 for when it loses its power.

### What it cannot tell

SFTP and SMB have no locks over a change, so:

1. A change by another of the same size within the grain of the server's times
   (a second for SFTP) is not seen.
2. A write by another that keeps the length, made while this one sends, is not
   seen; so is a cut in the middle that this writing fills again (the gap is
   zeros), and an append within the range being grown.
3. Between the check of the version and the first write (the saving of the
   record on this disk, with its flush, and one call), and between the last
   write and the close, another's write of the same size is mixed with the
   change and gets the time of this save.
4. When a server has no room, what another appends within the part being sent,
   or between the look at the open file and the cut, is cut off with it; an
   append past that part is found, and nothing is cut.  Nothing is cut once
   something was written over what was there (a copy-on-write file system may
   then have no room for the overwrite), without a connection, by a later
   daemon after this one ended, or where the server says that it has no room
   only at the close: the server's file then holds a part, or all, of the new.
5. After a send that was cut, the server's file is read to tell the change's own
   writing from another's, and the change stops when that cannot be told: a
   file that may only be written; marks that are lost; pieces that mix what was
   there and what was sent more finely than 32 KiB (a server that lost its
   power); and, where the file was not all read before the send (an fsync
   waited 10 seconds for it, or it lies past the first 16 GiB), what was not
   read.  A file another put back to what was there before, or cut short while
   the send was growing it with only the change's own left, is taken as the
   change's own: neither holds anything that only the other has.
6. An fsync answers 0 after 45 seconds while the bytes are still being sent.
7. What a server without a flush holds after it loses its power.
8. A file written through two names (a link, names that differ only in case on
   a server that does not fold them for us, a hard link) has two changes.
9. While a server is long in a flush, other requests of the same connection may
   wait for it.
10. A server that tells neither a time nor a count of changes is only read.
11. After a failure of the disk here, nothing is sent until the file is saved
    again from empty.
12. While a change is sent, and while a send is cut or stopped, others on the
    server see a mix of the old and the new.
13. While a change is not sent, a file removed or replaced on the server is
    still shown in this mount with the bytes here: another's new contents are
    not seen, and a removed name is not in the folder's list.
14. With SFTP, a write or a resize left on a connection that was cut may still
    be carried out after the new connection is up, and mix with what is sent
    there.  With SMB the new sign-in ends the old session first, so it does not
    happen; only a daemon started again no longer knows the old session.

Also: a server that stops answering in the middle of a send, for longer than
the sender waits twice, while nothing else asks it, may leave the version of
what was written untold, and a truncating open given up while a sender is at
work on it, or on the change before it, gives nothing back.  Both leave the
change blocked, with its bytes here.

`tests/remote-write-host-test.sh` checks it with a fake server and kernel;
`tests/remote-change-host-test.sh` and `tests/remote-edit-host-test.sh` check
the sending and the records.

## The list of servers

The servers the user keeps are in `~/.config/keiland/remote-servers.json`
(`servers.c`), `{"version":1,"servers":[...]}`, at most 32 of them.  Each has
an `id` (16 hexadecimal digits, drawn at random when it is added), the `name`
of its directory, the parts of its place (`scheme`, `host`, `port`, `user`,
`domain`, `place` for the share, `folder`), a `key_file` of SSH and the three
choices `automatic`, `remember` and `guest`.  A registration never holds a
password; what a user enters is kept by the account's secret store.

- The file is written whole to a new file beside it (mode 0600) that replaces
  it only once it is on the disk; the directory is made with mode 0700 when it
  is missing.  A field that is not known is passed over.
- A file of another version, that is not JSON, that holds a registration that
  breaks the rules or two with one id or name, or that has more than 32 of them,
  leaves the list broken: none is used and nothing is written over the file.
- The rules: a host; every text UTF-8 without control characters; the scheme
  `sftp` or `smb`; a name that is one name of a directory, not hidden, at most
  240 bytes; no share, domain or guest for SFTP; a key file named from the root.
- A registration added without a name takes its host (SFTP) or its share (SMB,
  the host when there is none); a taken one takes ` 2`, ` 3` and so on.  A name
  the user wrote that another has, the case of ASCII letters aside, is refused.
- The secret of a password is kept under `remotefiles sftp://<user>@<host>:<port>`
  or `remotefiles smb://<domain>;<user>@<host>`, so registrations that reach the
  same server as the same user share it, and that of a key file's passphrase
  under `remotefiles key <file>`.

## Between the parent and a child

The parent and each child speak over a stream socket (`wire.c`).  A message is
a header of 16 bytes, little-endian (the magic `0x31574652`, version 1, the
operation, the length of the text up to 64 KiB and 0), and a JSON text.  A
wrong header ends the wire.  An answer to a question carries a password, so
every byte is wiped from the wire's buffers as soon as it is sent or taken.

`tests/remote-servers-host-test.sh` checks both.

## The parent and its children

The parent (`daemon.c`) is one for each user, held by a lock in
`~/.local/share/keiland/remote/`; a second one ends with 75.  It starts every
registration that connects at login, listens on `control.sock` there, and tells
all children when the network comes back or the wall clock jumped (the machine
slept).  Login here is the start of a desktop session, whose compositor starts
the parent while `held` is there; a login through ssh or on a console starts
nothing.  It keeps the file `held` while a registration is there.  With no
registration, no child and nobody on the socket for 30 seconds it removes
`held`, goes on answering for 2 seconds (a client or a new `held` takes the
ending back) and ends with 0.  On SIGTERM it tells the children, waits up to 9
seconds, kills what is left and leaves `held` as it is.  The boot mark, 32 random
digits in `$XDG_RUNTIME_DIR/keiland-remote-boot`, is new after each start of the
machine.

The parent's children (`children.c`) are started with `posix_spawn`, their
socket as descriptor 3 and `--serve <id>`, `--try` or `--forget` as their only
arguments; all else is in the first message, START, so that no argument or
environment carries a password.

- A serving child that ends with 0, or that was told to end, leaves its
  registration off.  One that fell is started again after 2, 5, 15 and then every
  60 seconds; a run of a minute starts the waits over, and a change of the network
  or a retry starts a waiting one at once.
- Before a serving child starts, a process that still holds the lock of its
  `<id>/pid.lock` (the child of an earlier parent) is sent SIGTERM once; the new
  child waits for the lock itself.
- At most 4 tests run at once.  A test's child belongs to no registration.
- A removed registration whose child runs is disconnected first, then forgotten.
- One disconnection waits at a time (a second is refused with `EALREADY`), but a
  "now" takes the place of an "ask", which is answered `canceled`.  A child told
  to disconnect now that has not ended after 10 seconds is killed.
- A serving child that answers a disconnection with no file open is ending.
  The parent shows it off at once and takes its questions back; a connection
  asked for meanwhile starts it again when it is gone, and another
  disconnection is answered as for one that does not run.
- A result that a child did not send is made up for it: success when it was told
  to disconnect now and ended with 0, else `lost`.  Every request gets one (a
  disconnection of a test only cancels it; the test's result answers that).
- A forgetting that cannot start or does not finish is told as a result with its
  own token.  At its next start the parent clears the folders of ids that the
  list no longer has, unless the list cannot be read, a child still holds the
  folder, or `<id>/edit/` holds anything (changes not sent): that one is kept and
  told of.

`tests/remote-daemon-host-test.sh` checks both with children of its own.

## The requests of the parent

`requests.c` answers the operations of the "remote" kind on `control.sock`
(`control.c`), each with a JSON object.  Every request and every answer of a
child is wiped before it is freed.

| Operation | What it does |
| --- | --- |
| `STATUS` | one account per registration: `id`, `phase`, `error`, `pending`, `blocked` |
| `MOUNTS` | for each registration, `account`, `service`, `name`, `path` (where it is or is to be mounted) and `mounted` |
| `LIST` `{"after"}` | at most 6 registrations after the one named (fewer when they do not fit in 64 KiB), each with `now` (what its child tells); `kept` (folders of removed servers that hold changes not sent), `more`, `broken` |
| `SAVE` `{"server"}` | adds or replaces a registration; a wrong or taken field is answered `{"error","field"}`; one that runs may only change `remember` and `automatic` (else `EBUSY`); `remember` turned off erases the saved password |
| `REMOVE` `{"id","unsent"}` | not while mounted or connected (`EBUSY`); with changes not sent it answers `{"error":ENOTEMPTY,"pending":N}` and removes nothing unless `unsent` is `"discard"`; the saved password goes only when no other registration uses it |
| `CONNECT` `{"id","guest"}` | starts the child or has it try again; `guest` is kept in the registration |
| `DISCONNECT` `{"id","how"}` | `"ask"` or `"now"`; answered with the child's result, `{"busy","pending"}` |
| `QUESTIONS` `{"answers","id"}` | says whether this client answers (for one registration, or `""` for all) and lists the questions it may see |
| `ANSWER` `{"number","action",...}` | hands the answer to the child that asked |
| `TEST` `{"server"}` | one connection of a registration that is not kept; answered `{"error","detail"}`, and for one that lists the shared folders `shares` (objects with `name` and `note`) and, when the server has more than are told, `more` |

`PROBLEMS`, `RESOLVE` and `BROWSE` answer `EOPNOTSUPP` until they are made.

- At most 16 clients answer.  A client that goes takes its part with it: each
  child is told ANSWERS when a registration gets or loses its last answerer,
  and a test it asked for is given up.
- A question is kept under a number of the parent's.  The question of a test
  belongs to the client that asked for the test: only it sees and answers it,
  with `id` `""`.  As a test has no row in the status, a change of its questions
  is told as a change of the store of the account `test`.
- A question nobody answers is only told by a notification, once per
  registration until it connects or is asked to connect again; so is a failure,
  in the words of its error (`words.c`).  A connection the user gave up
  (`canceled`) is not told.
- A notification's words are in the language the screen shows, read when it is
  made (`ui.language`, the catalog `remotefiles`), and the app is named by it;
  the two notices about folders, which hold paths, are in English.  A click on
  a notification starts `/usr/bin/remotefiles`, which shows the server that
  asks or failed (a second start hands over to the window that runs).
- Folders that could not be cleared, and folders of removed servers that are
  kept for their changes, are told by notifications; the second also in
  `kept` of `LIST`.

`control.c` wipes every byte of a request or of an answer before it lets the
buffer go, on both sides of the socket, and `ol_json_parse` wipes its own copy
of the text, so a password that passed through them does not stay on the heap.
A client wipes what it built itself.

## The window

`remotefiles` without arguments opens the window (`window.c`; App Home's
`Remote Files`), and a second start only brings it to the front.  It is a
client of the parent like the command: it asks by `client.c`, never touches
the network, the secret store or a path under a mount (a server that does not
answer must not stop it), and leaves the connections as they are when it
closes.

- Two panels apart, the list of servers (`view-list.c`) and the one chosen
  (`view-detail.c`, or the form of `form.c`); under 680 units wide one panel
  at a time.  The width of the list is the user's (`remotefiles.pane.servers`,
  "Panes whose widths the user chooses" in [keiland.md](keiland.md)).
- What a frame chooses is returned as a wish, carried out by `act.c`.  When the
  daemon did not start, the list and the detail say so, and the client looks
  again by itself.
- A question of a server is a card in its detail, a question of a test a card
  in the form (`ask.c`); the window is never covered by one.  A password typed
  is wiped once it was sent.
- The form's `Connect` tests the server, leaves an old connection, saves and
  connects (`apply.c`); a password typed once answers the test and the
  connection, and only for the host and registration it was typed for.  An SMB
  form without a shared folder shows the ones the test listed.
- The words are translated (`userland/desktop/locale/*/remotefiles.tr`; the
  reasons of `words.c` come from `remotefiles.keys`).  The command speaks
  English.

`tests/remotefiles-view-host-test.sh`, `-detail-`, `-form-`, `-apply-` and
`-window-` check the window with a fake client, and
`tests/remotefiles-pictures-host-test.sh` draws it in each language.

## The command

`remotefiles` (`command.c`, over the client's side of the protocol in
`client.c`) does from a terminal what the window does:

```
remotefiles add URL [--name NAME] [--key FILE] [--no-login] [--no-remember] [--no-connect] [--password-fd N]
remotefiles list
remotefiles connect NAME [--password-fd N]
remotefiles disconnect NAME [--force]
remotefiles remove NAME [--force] [--discard]
```

- `URL` is `sftp://[user@]host[:port][/path]` or
  `smb://[[domain;]user@]host[:port][/share[/folder]]`; one with a password in
  it is refused.  A name is matched without regard to capitals.
- `add` of an SMB URL without a share sends TEST first, answering only the
  test's own questions (`id` `""`), lists the shared folders and saves and
  connects the one whose number is typed.  A password typed (or given with
  `--password-fd`) for the test also answers the connection's first question,
  and is then wiped; a failed or given up test wipes it at once.  Without a
  terminal the list goes to standard output (name, tab, note) and nothing is
  saved; `--no-connect` needs a share in the URL.  Nothing is changed on the
  server: the folders are read-only.
- The exit status is 0, 1 when it could not be done, or 2 for a wrong call.
  `list` writes one line per server: name, phase, URL and path, split by tabs.
- The questions of the connection are asked on the controlling terminal
  (`/dev/tty`), a password or a passphrase with the echo off; the terminal is
  put back also when a signal ends the command.  `--password-fd` gives the
  first password on a descriptor instead.  A password is never taken from an
  argument or the environment.  Without a terminal and without that
  descriptor, a question ends the command with a note to run it in a terminal.
- A "no", or the end of input at a prompt, cancels the question, and any
  question that the same try asks after it.
- `connect` waits until the server is connected or has not taken the
  connection.  A server that cannot be reached is a failure of the command,
  though the parent keeps trying.
- `disconnect` and `remove` do not break open files or lose changes that were
  not sent: `--force` disconnects anyway, `--discard` removes anyway.

The client (`client.h`) is what a program links to talk to the parent without
waiting.  When the parent is not there it keeps `held` in place and opens the
watch again every 2 seconds, once more shortly before the 15th second, and
then counts the parent as absent and looks every 10 seconds.

`tests/remote-command-host-test.sh` runs the command against the real parent
and children on a host.

## The child

A child (`child.c`) is `remotefilesd` started by the parent with its socket as
descriptor 3; START says what it is for.

- **Serving** one registration: it makes
  `~/.local/share/keiland/remote/<id>/` (the id must be 16 hexadecimal digits),
  takes `pid.lock` there, waiting up to 70 seconds for a child before it to let
  go, writes its pid into it, removes what is left in `lists/`, connects
  (`rf_server_open`) and, at the first connection, mounts on `~/Servers/<name>`,
  taking over what an earlier child left.  The copies of the files read are in
  `<id>/cache/`; the mark of the boot START carries tells them apart from an
  earlier boot's (a serving START without a mark of 32 hexadecimal digits ends
  the child with 78).  While programs keep files open of the mount an earlier
  child left, the mount is busy: the child stays `connecting` without a limit,
  tries it again every 2 seconds (at once on a retry) and mounts when the files
  are closed.  Meanwhile what was already fetched reads and the rest answers
  `EIO`, as what a daemon that went had open is not taken over.  Another mount
  that cannot be made leaves the phase failed (`occupied`, `many` or `mount`)
  until a retry.  STATE is sent only when something changed; the space is asked
  after the mount and every 60 seconds.
- **A question** is first answered from the account's secret store (a password
  or a passphrase, once for each try).  Else QUESTION goes to the parent: with
  `answered` false when nobody answers (the try ends and the phase is
  `question`), else the child waits up to 5 minutes and sends QUESTION_GONE when
  nothing came.  The kinds are `password`, `passphrase`, `new-key` and
  `certificate`.  A secret the user let be kept is saved once the connection
  stands, and every copy is wiped then, at a failure and at the end.
- **Ending** (DISCONNECT, SIGTERM, the mount unmounted, or the parent gone for
  60 seconds): a waiting question is given up, the mount is closed, the server
  closed and the empty directory removed; a watchdog ends the process after 8
  seconds (status 76).  DISCONNECT "ask" answers with the number of open files
  when there are any, and stays.
- **A test** signs in, looks at the top and tells the word of what happened
  (`""` for success, `canceled` when nobody answered or it was given up); it
  keeps no secret.  A test of a registration without a place (an SMB URL with
  no share) on a backend that can browse lists the shared folders instead of
  looking: at most 256 of them and 32 KiB of names and notes as they are
  written (`more` when there are others), a note cut between characters at 127
  bytes, and no name with `/` or a control character or that is not UTF-8.
- **Forgetting** removes `<id>/` following no link and leaving anything on
  another file system, and erases the saved password; without a user in the
  registration the label of the local account is erased.

`tests/remote-child-host-test.sh` checks it over the wire and with the parent's
children.
