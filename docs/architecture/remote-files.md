# Remote Files

Status: design

This document describes how Remote Files shows a place on a server (SFTP, SMB
and later others) as a folder of the home, and where each part of that work
belongs.

## Purpose

A user registers a server and a place on it; the place appears as
`~/Remote/<name>` and every program uses it as it uses any folder.  One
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
- `close_file` lets go of the file whatever it answers.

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
writes and holes, renames, long and Japanese names, calls from many threads,
giving a call up, deadlines, a cut connection and a stopped one.  It knows only
`backend.h`, so every protocol passes the same source.  A fake backend that
keeps its server in memory (`tests/remote-backend-fake.c`) runs it on the host
and can cut a connection before or after a change, delay or fail any operation,
and change files as another client would.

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
