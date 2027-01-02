# Cloud storage synchronization

## Scope

`cloudsync` synchronizes external cloud storage accounts (such as OneDrive and
Google Drive) and presents each account as a local directory in `~/Cloud` of the
user's home through userfs.  The pure building blocks under
`userland/desktop/cloudsync/` (`hash`, `names`, `ranges`, and `item`) have no
network, thread, or filesystem dependencies and use only C11, libc, and
`userland/desktop/libonline/json.h`.

## What is kept on the disk

Per-account persistent state is stored in `~/.local/share/keiland/cloud/<account>/`
using `ol_db`:

- **Remote items (`i/drive/<id>`)**: `struct cl_item` snapshots of the last
  known remote parent, name, kind, size, version, locally uploaded version
  (`ours`), ETag, URL, timestamps, read-only flag, and unsafe flag.  Database
  keys are capped at `OL_DB_KEY_MAX` (512 bytes); items whose identifier causes
  `ol_key` to fail with `EMSGSIZE` cannot be stored in the table and are
  counted in the page `skipped` count.
- **Cached local copies (`k/c/<object>`)**: `struct cl_copy` tracking backing
  file number, size, version, verified SHA-256 hex digest, and present 64 KiB
  `cl_ranges` intervals (`whole` is set only after verifying the full-file hash
  and serialized as `null`; partial range sets serialize at most the 256 longest
  runs).
- **In-flight edits (`k/w/<file>`)**: `struct cl_write` keyed by backing file
  number, recording the object id, boot identifier, starting version and
  SHA-256, parent and name, replacement target, modified time, and start time.
  At most one `k/w` record exists per object; additional writers receive
  `EEXIST` until assigned a separate object identifier.
- **Start epoch (`k/start`)**: monotonically incremented 32-bit epoch committed
  at `cl_store_open` above `k/start`, `cache/` and `edit/` filenames, and
  `k/w/` high halves so backing file numbers `(start << 32) | seq` are never
  reused across restarts or database damage.  When `ol_db` reports damage,
  `cl_store_open` deletes all `k/c/` records in 1,000-entry batches before
  returning so stale records cannot expose edited files as clean copies.
- **Pending changes (`q/`)**: `struct cl_edit` patches (`CL_MAKE`,
  `CL_CONTENT`, `CL_MOVE`, `CL_REMOVE`) with up to `CL_SENT_MAX` (8) uncertain
  prior upload attempts.

## Where the bytes are

File contents reside in sibling directories by role (`0700` directories, `0600`
files named by 16-digit lowercase hex file number, opened with `O_CLOEXEC` and
`O_NOFOLLOW`, created with `O_EXCL`): `cache/<number>` for clean copies of
remote files, `edit/<number>` for modified or newly created local contents,
`payload/<uuid>` hard links queued for upload, and the external rescue
directory (`~/Documents/<service> から戻したファイル/`) where `cl_store_rescue`
copies unreferenced `edit/` strays (temp file, `fsync`, byte-for-byte re-read,
a free name) before unlinking them from `edit/`.  That directory is shared by
the accounts of one service, whose file numbers are often the same, and with
the user: a copy takes the first free of `<number>`, `<number> (2)`, ... with a
call that refuses a taken name (`link`, or `renameat2` with `RENAME_NOREPLACE`
where there are no hard links), so nothing there is ever replaced, and a copy
that cannot get a name leaves the stray in `edit/`.  No files in `cache/` or `edit/`
are deleted before `cl_store_recover` completes, and `cl_store_make_room`
evicts only unheld, unshared (`st_nlink == 1`), non-writing `cache/` files
ordered by the last-opened timestamp stamped via `futimens` when available space
drops below `max(2 GiB, min(20 GiB, 10% of total)) + bytes`.

## Writing a file

Edits move the backing file from `cache/` to `edit/` after recording `k/w/`,
compute QuickXorHash and SHA-256 in a single read pass on close, and keep the
write record until the upload queue entry and updated copy record are committed.

The writing side of the mount is `mount-write.c`.

**The life of a write.**  An OPEN that empties a file records `k/w` and hands a
new empty file; CREATE records `k/w` for a `new-` thing before it answers;
MODIFY records `k/w` (with the version and SHA-256 the bytes started from)
before it answers, once every byte is in the file.  The kernel then writes into
the `edit/` file by itself, also while no daemon runs.  At RELEASE the time is
put into the record and one thread settles the file (`cl_mount_settle`): bytes
equal to the ones started from are dropped, else they are linked into
`payload/` and queued.  A settle that fails (no room, an I/O error) keeps the
record and runs again every five minutes and when room is made.  While a record
is not settled, the file shows the size and time of its `edit/` file, open or
not.

**Names.**  A name that a removal or a replacement took away leaves its open
content *gone*: later writes go nowhere and the name never comes back from
them.  A program that begins to write after the service's content changed (its
node number is older than the name's), or while another content writes the same
thing, writes a new thing under a conflict name, so both keep their bytes.
A settle that gives the bytes to another object keeps the number the program
saw on the name.  A new thing made with no answer may be listed under a number
of its own before it is known to be ours; once it is known, the name goes back to
the number a program's content is on, so one file is never given to two
contents.

**Removals** queue a REMOVE with the version that was seen, so a file another
machine changed since stays.  A thing that was only being made is discarded from
the queue, or, when an earlier try may have arrived, removed after it
(`mount_unmake`).  A removal of a file that stands for another one (`replaces`)
removes that one too, or it would show again.

**Renames** change the queue's MOVE and the record together.  A file renamed
onto another takes over its name, and every step leaves the name with the old
bytes or the new: a write that was only a record says it replaces the target; a
thing being made gives the target its last bytes as content, becomes the target
in the store and the tree, and its making stops; a thing at the service is one
MOVE that replaces the target (a target that only waits to be made is discarded
after a plain MOVE, when it can be).  A write that only replaces a thing moves
that thing too when it is renamed, so a new file under the old name is not sent
while the name is still taken.  A folder renamed onto an empty folder removes
the empty one and then moves.

**After the daemon stops.**  The next one mounts first; the mount succeeds only
when the writes of the old one are over.  Then `cl_store_recover` looks at
every record: on the same boot it is settled as it is.  On another boot (the
machine went down) a half-written change of an existing file cannot be trusted
as its new content, so it goes on as a new file, `name (Restored date
time).ext` (the word in the screen's language), beside the unchanged one
(`cl_mount_restored`); a new file goes as itself, and
an emptied file with nothing written is dropped.  Node numbers are not kept
across daemons: a number from before answers `ESTALE` and is never given to
another thing.

## The tree a user sees

The visible hierarchy overlays pending `q/` edits and active `k/w/` writes on
top of `i/` metadata through `tree.[ch]`, which tracks stable runtime 64-bit
node numbers (`(start << 32) | seq`, with node `1` reserved for the top root),
resolves temporary `new-` identifiers through `cl_tree_became` without erasing
persistent conflict branches (`cl_tree_forked`), breaks local move cycles by
suppressing the highest-sequence local `CL_MOVE`, hides service-only rings and
locally removed subtrees while promoting reachable local content edits to the
root (a folder shown there keeps what lies under it), hides replacement targets
while a `replaces` edit or write is active, and
lazily builds and caches disambiguated per-folder name tables.  `names.[ch]`
validates service naming restrictions (`CL_NAMES_ANY`, `CL_NAMES_ONEDRIVE`),
suggests acceptable uploads, sanitizes control characters and broken UTF-8 for
local presentation, appends FNV-1a 64-bit `cl_id_mark` tags when truncating
overlong names or disambiguating collisions, appends `.url` to non-file link
items, and formats sibling recovery and conflict names (`cl_name_beside`) while
preserving extensions under 17 bytes and cutting only on UTF-8 character
boundaries.

An account can hold hundreds of thousands of items, so the tree's objects and
their texts (id, name, version, URL and shown name) are packed into pieces of
one mebibyte by `arena.[ch]`, not allocated one by one.  A piece is mapped
anonymous memory and never moves, so the pointers a caller gets stay good as long
as before.  A record is named by a number from 1 and a text by a number that
holds the piece and an 8-byte unit; 0 is NULL and 1 is the empty text.  What is
given back is used again for the next of the same size and returns to the system
only when the tree is freed.  The shown name shares the stored name's text while
they are the same bytes, and the shown name keeps that text when the service
renames the item.  The URL is kept only for documents and shortcuts, which are
the only links whose page is read.

What the service has is indexed through the objects themselves, by their numbers
in the arena.  Each folder heads a list of its service children, and one table of
heads chains the objects by folder and stored name; the name is compared with
ASCII letters folded, and no folded copy is kept.  The table is widened as it
fills; when there is no memory for a wider one, the chains only grow longer.
Neither list has an order, and a walk through one holds only while the tree does
not change.

## Sending changes

Queued operations are structured so retries are idempotent.  `order.[ch]`
indexes unsettled changes by sequence number, object, resolved `(parent,
folded name)`, replacement target, and uncertain prior `sent` names against the
service-only view exposed by `tree.[ch]`: `cl_order_waits` orders parent folder
creations, slot-vacating removals or moves (across both service holders and
queued creations, skipping permanently blocked `held == 2` holders), folder
removals against inside operations, and replacement targets; `cl_order_early`
guards coalescing against intervening dependencies; and `cl_order_join` merges
compatible queued edits (including blocked edits when `CL_JOIN_STUCK` is set
while preserving up to `CL_SENT_MAX` prior `sent` snapshots under
`CL_JOIN_SENT`).  A later content that names a parent or a name brings the thing
there.

An object hides one replacement target at a time, so a target must not depend
on a change that is joined, replaced or dropped later: before `cl_engine_add`
queues a move, a removal, or anything that replaces a thing, it queues a
`CL_REMOVE` (with the version the replacement was to accept) for every target
that the waiting changes of the object, and of the thing it replaces, still
name. When the thing replaced has waiting changes itself, its own `CL_REMOVE`
follows the change, and its waiting changes are never discarded.

`cl_quickxor` implements the 160-bit QuickXorHash algorithm; because 160-byte
strides fold onto identical bit positions, `cl_quickxor` is used strictly as
proof of inequality, and local byte-equality checks always use SHA-256.

`remote.h` defines the service adapter table (`struct cl_remote`, `struct
cl_send`, `struct cl_line`).  `account.[ch]` serializes tree and order updates
under a single `cl_account_lock` that drains `ol_db_watch_take` in strict
`a/` -> `q/` -> touched object order (rebuilding from `a/`, `q/`, and `i/drive/`
when `all` is set), renumbers open remotely modified files when no active `k/w`
write exists, and forgets stale unheld `k/c` copies.  The queue is read before
the items, so a change is first indexed without a place at the service;
`cl_order_look` indexes the waiting changes of an object again each time its
item is put into the tree, at the start and when the service moves it.  `engine.[ch]` drives
`ol_sync_run` with a single `engine_took` ingestion filter (preserving `ours`
and dropping stale `k/c` copies when size or timestamp changes under an
identical QuickXorHash) and a 500,000-item `crowded` limit, queues edits through
`cl_engine_add` with 2-second idle / 10-second maximum upload coalescing, and
implements `OL_HOW_REPEAT | OL_HOW_JOINS` execution, `engine_child` ownership
checks, `ol_stall_*` progress monitoring, and `cl_order_waits`/`cl_order_join`
integration.

## Reading from OneDrive

The bytes come from a pre-authenticated address, with a `Range` and never with
the access token.  The address is the item's `@microsoft.graph.downloadUrl`; the
service may leave that out of a selection, and then `GET .../content` is asked
without following its 302, whose `Location` is the address.  A download that
fails writes the step, the kind and the HTTP status to the system log.

## Writing to OneDrive

`onedrive-write.c` implements `make`, `content`, `change` and `bin` of the
OneDrive adapter; `upload.[ch]` keeps a resumable upload session and is not tied
to one service.

- A folder is created with `POST .../children` and conflict behavior `fail`.
- A file is sent through an upload session in fragments of 8,192,000 bytes; a
  file of no bytes is sent with one `PUT .../content`.  A new file is opened
  with `fail`, a replacement with `replace` and `If-Match` on the entity tag the
  engine looked at.  A 400 that may come from `fileSystemInfo` is tried once
  more without it.
- The session is saved before the first fragment (URL, expiry, confirmed offset,
  and what it was opened for: target, entity tag, sent version, size, time and
  the identity of the payload file) and again every 32 MiB.  A state saved for
  anything else is never resumed, so the bytes of two uploads are not joined.
  The session URL is never logged and is removed from error text.
- Before the last fragment the remote item is checked again; a change made
  meanwhile ends the session and is a conflict.  `If-Match` covers the time
  after the check.
- After a lost reply the session is asked where it stands.  When the session is
  gone at the last fragment, a new file is looked up by name (the engine then
  compares it) and a replacement by fingerprint and size, only if the
  fingerprint differs from the one replaced; otherwise the bytes are sent again.
- After the last fragment the item is read back.  When its fingerprint differs
  from the one in the reply to the write, someone wrote in between, and the
  reply's state is kept so that the other version arrives as a change.
- A rename or move is a `PATCH` of only the changed fields, without `If-Match`.
  Deleting a file carries `If-Match`; when only the tag moved (same version and
  size) it is tried once more.  `permanentDelete` is never used.  Deleting a
  folder moves it and its contents to the recycle bin, so something added after
  the engine found it empty can be restored from there.
- A name the service cannot hold is refused as `name`, 413 as `large`, 423 as
  `locked`, 403 `accessDenied` as `read_only`, 507 as `full`, other refusals as
  `refused`.

## Conflicts

Conflicts are resolved automatically without blocking for user prompts:

- **`CL_MAKE` collisions**: If the service already holds an identical file or
  an unclaimed folder at the target `(parent, name)`, the pending creation
  adopts that service identifier through `cl_account_became`.  Otherwise (a
  differing file, mismatched kind, or an entry owned by another local change or
  write), the local creation is renamed to a sibling conflict name and retried.
- **`CL_CONTENT` conflicts**: If the file is missing on the service, `engine_fork`
  splits the local bytes onto a new `new-<uuid>` `CL_MAKE` under the change's
  parent and name (falling back to the last known `i/` snapshot).  If the
  remote file changed outside this account, `engine_fork` splits the local
  bytes onto a conflict sibling name while leaving any replacement target `x`
  untouched and updating `i/` to the remote state.
- **Deterministic splitting (`engine_fork`)**: Under `cl_account_lock`,
  `engine_uuid` derives a deterministic UUID via two FNV-1a passes over the
  change's `(uuid, touched)` pair, hard-links the payload and `fsync`s
  `payload/`, queues the forked `CL_MAKE`, copies every subsequent queued
  change for that object in `seq` order under a UUID derived from its own and
  the copy's, moves cached copies and active `k/w` writes via
  `cl_store_forked`, and discards the original queue entries only once the copy
  holds them all.  It then moves open tree node numbers and mount handles via
  `cl_tree_forked` and `hooks.moved`, and settles the superseded change.
  Because `touched` advances whenever a new save coalesces onto a change,
  retries after a crash or `ENOSPC` never deduplicate away newer edits, while
  identical retries remain idempotent.  A retry goes on with the copy the
  stopped fork made, unless the user has worked on that copy meanwhile; what is
  still on the object then goes to another copy, whose UUID is derived from the
  first one's.
- **Conflict naming**: Sibling names use `name (Conflict <host> YYYY-MM-DD HH.MM).ext`
  with `<host>` truncated at the first `.` and sanitized via `cl_name_suggest`.
  `Conflict` is written in the language the screen shows (domain `cloudsync`;
  English when the setting cannot be read).  An existing trailing qualifier
  whose first word is the conflict's in any of those languages (or the Japanese
  used before) is replaced rather than nested; this only keeps the names short
  and nothing else is decided from a name.  Collisions against the local tree
  or service append ` 2` through ` 99` inside the qualifier.
- **`CL_MOVE` and `CL_REMOVE` conflicts**: Missing `CL_MOVE` targets settle as
  done and remove the local `i/` entry; `CL_MOVE` (or ours-version `CL_CONTENT`)
  collisions drop any stale `x` target or rename to a conflict sibling and retry;
  and rejected `CL_REMOVE` entries settle as done and restore the current `i/`
  item in the visible tree.
- **Obsolete `CL_MAKE` cleanup (`engine_unwanted`)**: Blocked `CL_MAKE` entries
  (except `"returned"`) followed by `CL_REMOVE` or referenced by `replaces` are
  discarded immediately when `unsure == 0`, or verified via `engine_child` and
  moved to the service trash (`bin`) before discarding when `unsure == 1`.
- **Dual-writer `cl_account_became`**: If both `from` and `to` hold active `k/w`
  writes when `a/<from>` resolves, `from`'s write is first forked to a fresh
  `new-` identifier under a conflict sibling name via `cl_store_forked` and
  `cl_tree_forked` so at most one `k/w` exists per object.

## Fetching

The reading side of the mount (`mount-read.c`) and the transfers of one account
(`fetch.c`) bring bytes into the files userfs hands to programs.  What a program
sees is always the bytes of one version, or an error.

**OPEN** chooses a local file without waiting for the network: the `edit/` file
of an unsettled write, else the store's copy when it is of the version the tree
shows, else a new file of the full size with holes.  A copy shared with a queued
payload is never handed over: the program gets a new file, and the payload's
descriptor stays open as the `source` of its bytes.  A document or shortcut
opens as a small `[InternetShortcut]` file whose URL must be `https://`.  The
file of the content the kernel has is changed only through `userfs_fill`.
While the account is held, writing requests answer `EROFS`.

**Transfers.**  Three threads take one chunk of one content at a time (at most 8
MiB on 64 KiB units); a content has at most one transfer at once.  The first
thread works only for programs that wait; the other two also bring whole files
the user asked for (`cl_fetch_whole`) and read ahead.  A request that goes on
from the last request, or from the end of the last chunk, gets the following
chunk read ahead.  Chunks of a `source` content come from the payload, with no
network.  Other chunks look the item up (at most once a minute) and fail when
its version is no longer the one opened.  A chunk may take as long as its bytes
keep coming (`cl_line.progress`); only a minute without one ends it.  The
kernel gives a program's read up after a minute in which no part came, so a
chunk a program waits for is no larger than what came in 20 seconds lately
(64 KiB to 8 MiB; 1 MiB before the speed is known).  A whole file no program
has open is fetched 8 MiB at a time.

**Files asked for.**  DOWNLOAD leaves out the files already here whole (same
size and version).  A folder, a file asked while eight or more are being
fetched, and a file of a paused account go into a queue in the fetcher
(`cl_fetch_ask`); one file asked alone otherwise starts at once, so that an
error to start it is answered.  A thread of the fetcher takes the next queued
file while fewer than eight are jobs, so that only a few files are open however
many were asked; a file already queued is not queued twice.  Nothing starts
when their bytes are more than the free space and the unused copies give above
what stays free (`cl_store_room`; `ENOSPC`).  A fetch that runs short on the
way does not touch what stays free: it ends with `ENOSPC`, the rest of the
queue is dropped, and each file that had begun (one to eight) is a failed row
`disk`.  STATUS then says `"no_room":1` in the account's `work` until the next
DOWNLOAD that fits, or a FREE that lets something go.  A paused account starts
nothing from the queue (what is under way finishes) and goes on after RESUME.
Without a network a file from the queue waits there and is tried again half a
minute later, while one file asked alone gives up.  The queue is only in the
daemon's memory: when the daemon restarts, the queued fetches are lost (the
files stay absent; ask again).

**Verification.**  The last chunk a file still lacks is not handed over until
the whole file (the parts present and that chunk) has the version's hash
(QuickXorHash or SHA-256); a version without a hash is looked up once more
instead.  The bytes present from the start are hashed between chunks, so that
the last check is short.  When the bytes do not match, or the service sends more
or fewer bytes than asked, every later FETCH of that content answers `EIO` and
the store's copy is forgotten at its RELEASE (not before: the file the kernel
has keeps its links until then).  The present parts are recorded every 64 MiB,
when the file is whole, and at RELEASE.

**Content lifetime.**  A file the user asked for that no program has open is a
*job*: a content the kernel does not know (content 0), written with `pwrite`.
An OPEN of it cancels its transfer and takes the job over; a RELEASE of a
content the user still waits for turns it into a job.  `mount->choosing` is held
while a file is chosen, so that two contents never use one file.  The lock order
is `choosing`, the account's lock, the store's, then `mount->lock`; nothing
holds `mount->lock` or the account's lock over the network, a hash,
`userfs_fill` or an answer.  The kernel installs a content only after the OPEN
answer, so a `userfs_fill` that finds no content is retried until the content is
let go.  A RELEASE of a content still reading from a payload completes the file
from the payload before the next OPEN may use it, so that a half-read pending
file is not left partial.

**Failures** answer `ENETUNREACH` (offline; not recorded), `EACCES` (signed out,
denied, or bytes the service does not hand over), `ENOSPC` (no room after
evicting copies), `ETIMEDOUT` (no byte for a minute; the transfer is
cancelled) and `EIO` otherwise, and are kept in the account's list of failed
downloads.

## Reading without a copy

A program that wants some bytes of a file that is not on this computer, and no
copy of it (a player of a long video), asks the daemon directly on
`stream.sock` in the kind's directory (`~/.local/share/keiland/cloud/`).  The
daemon fetches the range from the service and hands it over in memory.  A
program that reads the file as any file still gets it through the mount, and a
copy as always.  The messages are in `cloudsync/stream-wire.h`; `stream.c` is
the thread that listens, `stream-serve.c` the thread of one connection.

One connection is one file.  Its first request is `OPEN` with an absolute path.
The answer is `LOCAL` (read it through the file system), `REMOTE` (the size,
the time and a mark of the version; `READ` follows) or an `errno` value; after
anything but `REMOTE` the daemon closes.  `READ` takes a range inside the size,
of 1 byte to 4 MiB.  `LOOK` brings no bytes: it asks the service at once
whether the file is still the one opened (a file read to the end in less than a
minute is otherwise never checked again), and answers 0 or `ESTALE`.  A new
`READ` or `LOOK`, a `CANCEL` or the end of the connection cancels the call
under way, and the reading before is answered `ECANCELED`.

**`LOCAL`** is the answer for a file the user has bytes of or that has nothing
to fetch: a file being written, one with a change not yet sent, one
the service does not have yet, one whose whole copy of the version the tree
shows is here (answered without the network), an empty file, a document or a
shortcut, and a file without a version to check.  So what the user wrote is
always what is read.  A folder is `EISDIR`.

**One version.**  A file has no hash to check a range against, so:

- `OPEN` asks the service for the item once, and its version and size are the
  connection's.  A tree that is behind gets a round woken (a paused account
  reads all the same).
- Every `READ` looks at the tree: the object is still there, nothing waits to be
  sent, and its version is the one of the `OPEN` or the service's.
- A `READ` a minute or more after the last look asks the service for the item
  again; a `LOOK` asks it whatever the time, and the minute counts from it.
- The service's `Content-Range` must name the size.

Otherwise the answer is `ESTALE`, and stays so on that connection; a new `OPEN`
reads the file as it is then.  A change of the same size can go unseen for up to
a minute, and the ranges read in that time can be of two versions.

**Two at a time.**  At most two connections use the service at once, whatever
the account, so that the sends and the rounds are not held up; the others wait
in the order they came.  A turn is taken before the account is held and given
back before the answer is written, so a program that takes its bytes slowly
keeps none.  A `CANCEL`, a new request or the end of the connection ends the
wait for a turn.

**A limit.**  From its turn on, an `OPEN`, `READ` or `LOOK` has 30 seconds, the
wait of the session's gate (after a failure it holds calls for seconds to half
an hour, or as long as the service asked) within them.  Then the call is
cancelled and answered `ETIMEDOUT`.  A cancelled call is not counted as a
failure, so the waits of the sends and the rounds stay as they were.

- A request with `CL_STREAM_AGAIN` (the user pressed "try again") first ends a
  wait for the network (`ol_session_network_changed`) and tries once at once.
  It counts at most once in 5 seconds on a connection.  A wait the service asked
  for (a limit of calls, `Retry-After`, a 5xx) is not broken.
- When the service asks to wait, the request is answered `EBUSY`, and so is
  every later one of the connection until that time, at once and without
  asking the service, with `CL_STREAM_AGAIN` too.

**An account that ends** must not wait for a program.  The connection holds the
account only during one call (`cl_run_stream_begin`), and the account's end
cancels the calls before it waits for its users.  An account whose fetches are
closed (it is being taken away), or that is removed or rebuilt, answers
`ENETDOWN`, also to a call its end cancelled that the program did not ask to
cancel.  `ENETDOWN` is not kept: when the
removal is given up, the next `READ` fetches.

**Nothing is written** to the disk or the table: no copy, no row, no file of
`cache/`, `edit/` or `payload/`.  The bytes are in memory only while one answer
is made and written.

**Who may ask.**  The daemon uses the account's token for the caller, so one
rule holds: what can be read here is what the same process could read by
`open` and `read` through the mount, or less.  No token, address or object id is
in an answer.

- Only processes of the daemon's effective user: the directory is 0700, the
  socket 0600, and `getpeereid` is asked at `accept`; another's connection is
  closed before a byte of it is read.  Another user and root cannot read the
  mount either.  A sandboxed process has no `socket`, `connect` or `open`.  No
  other machine reaches a local socket.
- Programs of the same user are not told apart, as the mount does not.

**What may be asked.**

- An absolute path only; no object id, URL or address of the service.
- Only under the mount of an account the daemon has mounted, followed in the
  tree name by name.  The tree holds only the names the user sees, so `..`, `.`
  and anything outside are not found (`ENOENT`).  No symbolic link is followed,
  and the daemon opens no local file for this socket.  Only `$HOME`'s real path
  is taken once, so that a path without links names the same file.
- The bytes of a regular file only: no listing, trash, sharing or other
  versions.  What the service does not hand over (`unsafe`) is `EACCES`.
- A `READ` is held to the size of the `OPEN`, the sum checked for overflow.
- No request writes, removes, renames or sets anything.

**Limits.**  Eight connections; a ninth is answered `EMFILE`.  One request of
one connection at a time, of 4 MiB at most, so the daemon holds some 64 MiB at
most.  Every call goes through the account's session (the calls at once, the
requests a minute, the waits after a failure), so a `READ` can wait as the
account's other calls do, until the program cancels it.  A connection is closed
when no `OPEN` comes in 10 seconds, when a request stops half-way for 10 seconds
or an answer for 30, and after 5 minutes without a request.

Only programs that ask this way are spared a copy; two windows of one file fetch
it twice.

## What each service is like

| Service | Name rules | Hash (`cl_remote.hash`) | `same_folded` | Duplicate names in one folder |
| --- | --- | --- | --- | --- |
| OneDrive | `CL_NAMES_ONEDRIVE` | `'q'` (QuickXorHash) | `1` (ASCII case-folded) | Disallowed (`OL_CONFLICT` `exists`) |
| Google Drive | `CL_NAMES_ANY` | `'s'` (SHA-256) | `0` (case-exact) | Allowed |

- **OneDrive (`CL_NAMES_ONEDRIVE`)**: disallows `" * : < > ? / \ |`, control
  characters, leading or trailing spaces, `_vti_` substrings, `~$` prefixes,
  `.lock`, `desktop.ini`, and Windows device names (`CON`, `PRN`, `AUX`, `NUL`,
  `COM0`-`COM9`, `LPT0`-`LPT9`, with or without extensions).
- **Google Drive (`CL_NAMES_ANY`)**: accepts arbitrary UTF-8 names other than
  empty, `.`, `..`, `/`, or names exceeding 255 bytes.

## Sending to Google Drive

`gdrive.[ch]` implements the four writing calls of `struct cl_remote` on Drive
v3.  Each may be repeated after an answer was lost.

- **A new thing has its id first.**  An id is taken from
  `files/generateIds` (100 at a time) and committed to `k/send/<uuid>` before
  the first request that makes something under it.  A later try reads that id:
  the same content there is done, another content means the thing changed
  after it was made (the id is dropped and the name reported as taken, so both
  stay), and nothing there means the request is made again.  A `409` is judged
  the same way.
- **The folder is looked at first.**  The service accepts things into a
  trashed folder and deletes them with it later, so a trashed or missing parent
  is refused as `gone` before a make or a move.  A name already used in the
  parent is reported as `exists` before a make; a rename or a move onto a used
  name is sent as asked, because the service allows both.
- **Bytes go through a resumable session** (`uploadType=resumable`) in 8 MiB
  pieces.  The session URL is accepted only on the account's hosts, is
  committed before a byte is sent, and takes no credential.  The next piece
  starts where the service's `Range` says, never where the client stopped
  sending.  A saved session is continued only for the same bytes, size, time
  and destination; a forgotten one (`404`, `410`) is replaced after looking
  whether the file arrived.
- **An existing file is checked again before the last piece.**  The engine's
  version check runs then; a change at the service fails the upload as a
  conflict and the local bytes go beside it.  A change that lands while the
  last piece is being taken cannot be seen: the service keeps the replaced
  content as a revision.
- **Removal is `trashed: true`.**  No request deletes a file for good.
- A refusal for missing permission is shown as `read_only`; a full quota waits.
  A change waiting for room, on either service, is not blocked, but the list of
  what could not be sent shows it as failed (`full`, with `retry`).

## What can be lost

QuickXorHash collisions between different contents of the same size and
timestamp (including two machines independently creating colliding contents at
the same name and timestamp before syncing, or colliding edits while a file is
open or queued on OneDrive) cannot be detected from the hash alone; SHA-256
services do not have this gap.  Local comparisons therefore rely on SHA-256
whenever full contents are present, and prior remote contents remain in the
service's version history.

Writing through the mount keeps every byte a program was told was written,
with the limits of a local file system.  Bytes not yet on the disk at a power
cut are lost, as anywhere; a program that moves a file in without `fsync` and
loses power has what an ordinary move would leave.  Two programs writing one
file at once see one file, and the last write wins.  A content changed at the
service while this machine wrote it is kept beside the local one as a conflict
copy.  A write the machine went down on arrives as a restored copy, which can
be a mix of the old and new bytes.

## The daemon

`cloudsync` is the libonline daemon of the kind `cloud`
(`userland/desktop/cloudsync/main.c`); `run.c` puts the parts of one account
together when the daemon begins it: the service (OneDrive or Google Drive, from
the table of `services.c`), the account and the mount's state, then the mount
point, then the userfs session, and only then the store.  A mount that cannot
be made (an earlier daemon's file still held open) leaves the store and the
table as they were, and libonline tries again later.  The store opens, recovers
what a daemon before left, the account is attached to the queue, the transfers
start and the writes not finished are settled; only then is the account ready.

The mount point is `~/Cloud/OneDrive` or `~/Cloud/Google Drive`; when that name
is taken by something that is not an empty directory of the user's, ` 2` to
` 99` is added, and the name chosen is kept in the table.  The services share
`~/Cloud` so that no company's name stands directly in the home; the name is not
translated, and a user who wants a folder directly in the home makes a symbolic
link to it.  `~/Cloud` is made with mode 0700 at the first mount and an existing
directory is used with the mode it has.  When `~/Cloud` is not a directory of
its own (a symbolic link is refused), cannot be made or cannot be written, the
mount fails like any other mount that cannot be made: what is there is left, and
nothing is mounted directly in the home.  A kept name outside `~/Cloud` is not
used.

`run_place_reason` tells libonline why there is no place (`ol_worker_reason`),
and the status carries the word with the phase `broken`: `cloud_folder`
(`~/Cloud` is a link or a file), `cloud_access` (it cannot be made or written),
`disk` (no room) or `mount` (anything else).  Settings and the bar's list say
the word's sentence (`userland/desktop/libonline/words.c`).  libonline begins the
account again every five minutes, so it mounts by itself once the folder can be
used.  The files window has no row for an account that is not mounted.

The kernel keeps a program's working directory in the mount as the number of the
folder, so the numbers it was told of folders are written, before they are
told, into `$XDG_RUNTIME_DIR/cloudsync-nodes-<account>` (`numbers.c`), and the
next daemon gives each folder still shown its number again before it serves.
The table holds only for the same start of the machine, which the mounts do not
outlive; it is not synced to the disk, and one that cannot be read or written is
given up, the folders then answering `ESTALE` as they did without it.

Each account has a thread that watches the table, three that send the queue
(the changes wait while the account is paused), one that keeps the account and
four that serve the mount; the daemon's own thread for the account runs the
rounds that read the service's changes, and sends what waits around them.  The
queue gives a change to one thread only, so a large file does not hold up the
small ones.  Every thread that calls the service has its own connection and
cancel: three fetches, three senders and the round.  The account's session
admits nine calls at once: these seven, and two for "Reading without a copy",
whose connections have threads of their own and take turns, two at a time.

When the mount answers `EBUSY` (a program still holds an earlier mount), the
account begins anyway and is shown as `waiting`: nothing is read from the
service, the store is not opened, and the mount is tried again every two
seconds, every thirty once it has been busy for ten minutes.  A table found
damaged is kept so in `k/damaged` until the store has recovered from it, so a
daemon killed while it waits does not forget it.

The keeping thread tells the daemon the bytes of the uploads under way and how
many of them the service has, every second (the status's `total` and `done`;
both start over once none waits), lets go of copies no program uses when the
disk is short (every ten minutes, and before each fetch; written and waiting
bytes are never let go), and tries again to rescue what it could not every five
minutes and when the disk has much more room.  Each file rescued gets a
`restored` row among the recent.

A file a daemon before left without a record is copied into
`~/Documents/<service> Recovered Files`, named in the screen's language (domain
`cloudsync`); the name is kept in the table (`k/rescue`), so a later change of
language uses the same folder, and nothing is made while there is nothing to
restore.

Ending an account (the daemon stops, the account is removed or broken) first
takes it from the queue's and the commands' reach, cancels its calls, stops the
threads and the transfers, and only then frees the mount, the session, the
account and the store.  Removing an account that still has something only on
this computer goes through the steps of "Taking an account away".

## Moving to this computer, giving up and renaming

What cannot be sent is dealt with from its row (`local.c`, and
`control_rename_one` in `control.c`).  The queue names a thing of the service by
its item's key and the tree and the store name it by its id
(`cl_account_encode_object`, `cl_account_decode_item_key`); a key of a row (`q:`
or `w:`) is turned into the id first.

**Moving** (`cl_local_move`) puts the newest content of the row, a write not
finished or else the last change's bytes, into
`~/Documents/Files Moved from <service>` in the shape of its folders, and then
gives the changes up.  The folder's name is in the screen's language (domain
`cloudsync`) and kept in the table (`k/moved`).  A folder the service has not
stands for everything waiting inside it.  A thing the service has that was moved
into such a folder goes back to where the service has it; only its new content
is put in the home.  Bytes whose record was lost are called `Unnamed File <n>`,
`n` being the row's number.

The order keeps every content in at least one place:

1. Under the account's lock the content is found and marked (the changes' count
   and last number, the write, the file's inode, size and time).
2. Without the lock it is copied to a hidden file in the folder, synced, read
   back against its hash, and given a name that is free (`name (2)` and on);
   nothing there is ever replaced.  A file there with the same bytes is taken as
   this one, so that a move cut short and asked for again leaves one copy.  Each
   folder made is synced into the one above it.
3. With `choosing` held and then the account's lock, everything is found again.
   When the marks differ, the copy is taken back and the move starts over, three
   times; then it answers `EBUSY`.
4. When they are the same the changes are discarded from the last to the first,
   and the write last.

`choosing` is held over the third and fourth steps because an OPEN that empties
a file does so before it takes the account's lock: without it a program's save
that is just beginning would be given up with the old content.  An OPEN that no
program used leaves an emptied file; it is settled first
(`cl_mount_settle_unused`), and is never what is moved.

Only what this move put in the home is ever taken back: the same file with the
size and time it was given.  One the user changed or replaced meanwhile stays,
and so does every copy once the giving up has begun, also when that fails half
way (a change being sent answers `EBUSY`): there may then be a copy too many,
never one too few.

With no room for a copy the store's file is given a second name in the home
instead, after it was synced, and the store's own names all go: the payload's
and the write's with their records, and the kept copy's with `cl_store_forget`,
so that nothing the store does later reaches the user's file.  Killed between
the two, the file has both names; asked again, the move finds its own bytes
there and finishes.

**Giving up** (`cl_local_drop`) does the fourth step alone, for a row of any
kind but a download, and the service's version shows again.  It is on the
daemon's main thread and waits at most half a second for `choosing`.

**Renaming** is offered for the words `name`, `long` and `conflict`.  It is an
ordinary rename in the mount (`cl_mount_rename`, never over another file), after
which the blocked changes of the object wait again.

## Taking an account away

The daemon core asks a kind four things when an account is removed or stops
being used for storage (`leave.c`): what is only here (`unsent`), to stop
(`hold`), to copy it (`keep`) and whether the account may go (`forget`).  What
is only here is the queue's changes, the writes not finished, the files in
`edit/` without a record and the files in `payload/` no change names.

**Counting** (`cl_leave_unsent`) is without the network.  Every change and
write of one thing is one item:

| What is found | Word | Copied |
| --- | --- | --- |
| a new thing, or a write of one; bytes without a record; a lost record's payload | `new` | yes |
| a thing of the service with new content or a write | `changed` | yes |
| only its place changed | `moved` | no |
| only its name changed | `renamed` | no |
| only its time | `changed` | no |
| removed | `removed` | no |

The bytes counted are those of what is copied.  The core adds `damaged` for the
entries it cannot read; such an entry that names a payload is also counted and
copied here.

The count keeps in the table (`k/counted`) a mark of what it saw outside the
queue: each write's file, each file without a record and each payload no change
names, by name, size and time.  The mark does not depend on the order, and it
is 0 only when there is nothing outside the queue.

**Holding** (`cl_leave_hold`) keeps the account mounted and served but still:

1. While files are being moved into the home it answers `EBUSY`; from then on a
   move is refused.
2. No request of the kernel's is half done when the writing stops
   (`cl_mount_hold`): every writing request, and a removal or rename asked over
   the control socket, answers `EROFS`, and the mount settles no write on its
   own.
3. Every write a program closed is settled, waiting at most a minute, and a
   moment for one just closed to be let go.  A file still open for writing
   answers `EBUSY`; no room answers `ENOSPC`.  The account then goes on as
   before.
4. The sending threads finish or cancel what they do and take nothing more, the
   keeper neither counts nor rescues, and the fetches are closed.  What is on
   this computer can still be read.

Releasing the hold undoes all of it.  The daemon core cancels the account's
calls when a hold takes longer than it waits; once the hold has succeeded it
takes the cancel back, so that the copy after it is not refused.

**Keeping** (`cl_leave_keep`) notes in the table (`k/keeping`) that a copy is
under way, then writes each item with content into
`~/Documents/<service> Not Synced <date>` (the screen's language), in the shape
of its folders from the top, with the newest content each has; a file whose
name is lost is `Unnamed File <n>`.  The folder is built hidden and gets its
name only when whole, so a failure or a full disk leaves no part of it, and
nothing of the account's is touched.  The note goes once the folder is there.

**Forgetting** (`cl_leave_forget`) refuses with `EAGAIN` while a copy is noted
as under way, or when what is outside the queue differs from the mark of the
last count; with `EBUSY` while a program still uses a mount left behind.  A new
count takes back the note, so that after a copy that failed the user can still
choose to give the files up.  The queue's own changes are guarded by the core
(the last number counted).

An account that is not mounted (gone from the accounts, or never mounted) is
counted, copied and forgotten by opening only its table and store, with no
network and no mount; while a program still uses its mount that answers
`EBUSY`.

## The daemon's commands

The kind's operations of the control socket, from `256` (`control.c`).  They
are answered on the daemon's main thread and never wait for the network: what
takes long goes to one of the account's sending threads or to the transfers.
DOWNLOAD, which may look at many files, FREE, which may let many go, and
MOVE_LOCAL, which copies them, are done by a thread an account has for its
commands, one at a time; a request that names no account goes to any account
that runs.

| Op | Request | Answer |
| --- | --- | --- |
| `256` FILES | `{"section":"failed"\|"moving"\|"recent","after":key}` | `{"files":[…],"total","more"}`, at most 32 rows |
| `257` MARKS | `{"path":folder}` | `{"moving":[names],"failed":[names]}` of the folder's children, at most 512 each |
| `258` MOUNTS | `{}` | `{"mounts":[{"account","service","path"}]}` |
| `259` TRASH | `{"paths":[…]}`, at most 64 | `{"done":[…],"refused":[{"path","error"}]}` |
| `260` RENAME | `{"account","key","name"}` | `0`, `EEXIST` when the name is in use, or `EINVAL` with `{"word"}` for a name the service does not take |
| `261` MOVE_LOCAL | `{"account","key"}` | `{"path","count"}`: the folder in the home and how many files went there |
| `262` DOWNLOAD | `{"path"}` | `0` once the fetching has begun or waits its turn; `ENOSPC` when the files cannot fit, `EBUSY` while the account is taken away |
| `263` FREE | `{"path"}` | `{"count","busy"}`: the local copies let go and the files of a folder kept; `EBUSY` for one file that is kept, and for a folder while the account is taken away |
| `264` AGAIN | `{"account","key"}`, no key for every row that can | `0` |
| `265` DROP | `{"account","key"}` | `0` |

A row of FILES has `account`, `key`, `name`, `place` (the folder from the top,
`""` for the top), `folder` (that folder's path under the mount, left out when
it is not shown), `word`, `detail`, `trying`, `can`, `size`, `old` (the time of
the service's version, `0` for none), `dir`, `up`, `count`, `holding`,
`behind`, and for the recent ones `kind` (`up`, `down`, `removed`,
`restored`) and `time`.

| `key` | Row | `word` | `can` |
| --- | --- | --- | --- |
| `q:<seq>` | a blocked change, or one waiting for room at a full service | the change's (`full` when waiting for room) | `retry`; `rename` for `name`, `long` and `conflict`; `move` when it has bytes or makes a folder; `discard` unless it is being written |
| `q:<seq>`, no object | bytes whose record was lost, or a record that cannot be read; `name` is empty | `damaged`, `unreadable` | `move` when it has bytes, `discard` |
| `w:<file>` | a write that could not be finished, one open more than 10 minutes, or bytes left without a record | `disk`, `source`, `busy` | `retry`, `move` and `discard` when closed |
| `f:<node>` | a download that failed three times in a row, or one asked for that found no room | why | `retry` |

Changes come first, newest first, then the writes, then the downloads; `after`
is a place in that order, so a row gone meanwhile loses nothing.  What is
inside a folder the service would not make is one row of the folder, `count`
saying how many.  A change waiting more than 30 seconds behind another names
the first one in `behind`.  A row that is gone answers `ENOENT`, an open write
`EBUSY`, a row without an object `EINVAL`.

TRASH answers `EINVAL` for the top and paths outside the mounts, `EPERM` for
documents, shortcuts and read-only things, `ENOTEMPTY` when something inside is
only on this computer and `EBUSY` while a program writes it.  FREE lets go only
copies the service has, with nothing waiting, written or open.

**Freeing a folder.**  The numbers of its files are collected under the account
lock.  Then nothing more is brought for them: they leave the fetcher's queue,
the one being begun is waited for (`cl_fetch_settle`) and their jobs are
stopped; a file a program holds open is no job and goes on.  The copies then go
64 files at a time.  `choosing` and the account lock are held for one batch
only, with a short rest between two, so that an OPEN or the removal of the
account gets in, and each file is looked at afresh, so that one opened or
written meanwhile stays.  `busy` counts the files kept because they are open,
written or waiting.  The removal of the account ends the freeing with `EBUSY`.

Control commands expose sync status, marks, mounts, trash, rename, local move,
download, free, retry, and discard operations over the daemon's command channel.
Files routes Trash inside cloud folders to op `259` in batches bounded by `64`
items and `32 KiB` of path bytes without creating `.Trash-<uid>`, falls back
to copy-to-home-trash on `ENOTEMPTY`/`EBUSY`/disconnected daemon, preserves
source `.url` links if `unlink` returns `EPERM` on a move out of cloud,
provides context actions for download (`262`), free space (`263`), and sync
details, and opens `http:`/`https:` `.url` files directly via `browser`.

## Tests

- `tests/cloud-leave-host-test.{c,sh}`: taking an account away through the
  daemon with a fake kernel: the counts' words; the refusals of a hold and of
  writing while held; the copy, again, with no room, and killed at each of its
  steps; a move under way; reading while held; an account not listed any more,
  never mounted, or with a damaged table; a hold longer than the daemon waits.
- `tests/cloud-stream-host-test.{c,sh}`: reading without a copy against both
  fakes: the ranges' bytes and nothing kept on the disk; every `LOCAL` case; the
  refusals of another user, of paths outside and of requests out of order;
  changes before and after the `OPEN`; a slow download ended by `CANCEL`, a new
  `READ` or the end of the connection; an account removed or held while read.
  With `CLOUD_RUN_SANITIZE=thread` it runs under ThreadSanitizer.
- `tests/cloud-parts-host-test.{c,sh}` and
  `tests/cloud-parts-host-test-mutations.sh`: test QuickXorHash vectors, chunk
  splitting, slow-reference equivalence, and same-QuickXorHash/different-SHA-256
  twin pairs; filename validation, suggestion, UTF-8 sanitization, and random
  fuzzing; range-set modeling, 256-run capping, and invalid JSON rejection; and
  item/copy/write/edit serialization, validation limits, and truncation safety.
- `tests/cloud-gdrive-host-test.{c,sh}` with `tests/online-fake/gdrive.py`:
  Google Drive against a local fake over TLS, under ASan+UBSan and TSan.
  Listing, changes and downloads; then the writes: every change with its
  answer lost, resumed and restarted uploads (100 MiB), partial `308` answers,
  forgotten sessions, changes made at the service first, refusals, two
  machines making one folder, and 200 seeds of two machines working at random,
  after which both trees show the service and every saved content that was not
  replaced before it was sent is at the service.
- `tests/cloud-arena-host-test.{c,sh}`: the tree's arena alone, plainly and
  under ASan+UBSan with given-back places poisoned: numbers, reuse, every text
  length up to 600 and the longest one a piece holds, refused pieces, and 200,000
  random takes, gives, stores and drops against a plain list; the poisoned build
  also stops a text or a record given back twice.
- `tests/cloud-tree-host-test.{c,sh}` and
  `tests/cloud-tree-host-test-mutations.sh`: test tree visibility rules,
  collision disambiguation, `cl_tree_became`, `cl_tree_forked`, cycle and
  service-ring handling, 200-seed randomized equivalence against a slow
  rebuild-from-scratch model, `cl_order_join` truth-table and `sent` eviction
  rules, `cl_order_waits` and `cl_order_early` edge cases, 3-wide parallel queue
  simulation against a conflict-checking fake service, and 300,000-item /
  100,000-change scale performance; the names shared with the shown names, each
  new piece of the arena refused in turn, and the reuse of places; the service's
  lists of a folder and of a name against a plain model, with five thousand
  objects of one name, and again with the table of name chains never widened.
  Each run is made plainly and under ASan+UBSan with given-back places poisoned.
- `tests/cloud-store-host-test.{c,sh}` and
  `tests/cloud-store-host-test-mutations.sh`: test `store.[ch]` against real
  `ol_db` and `ol_queue` across all transition and recovery rows with `SIGKILL`
  restarts under matching and differing boot identifiers, `ENOSPC`/`EIO`
  injection at every I/O and commit step, same-QuickXorHash/different-SHA-256
  twins, concurrent writers and `hold` replacement ordering, power-loss
  restoration of `replaces` writes, deleted remote items during editing,
  damaged-database recovery and `rescue` retries, 300-seed × 1,000-step
  randomized durability and eviction checks, mid-hash cancellation/races,
  10 GiB sparse recovery latency, and two-thread TSan concurrency.
- `tests/cloud-onedrive-host-test.{c,sh}`: the OneDrive adapter with the
  engine against the fake Graph service in `tests/online-fake`: reading, and
  writing with replies lost after each kind of write, changes and deletions at
  the service before, during and after an upload, refusals, interrupted
  uploads, a rewriting service, secrets in error messages and two machines
  replacing one file.
- `tests/cloud-engine-host-test.{c,sh}` and `tests/cloud-remote-model.[ch]`:
  test `remote.h`, `account.[ch]`, and `engine.[ch]` under ASan+UBSan and TSan
  against a configurable fake service (`'q'`/`'s'`/`'e'` hashes, pagination,
  trash, version history, byte rewrites, and per-call cuts), covering the op ×
  state matrix, `sent_twice_is_one`, QuickXorHash twin pairs, service byte
  rewrites, `became_while_open`, `everything_again` rebuilds,
  `made_removed_made_again`, offline restart, 2-wide parallel uploads, stalled
  uploads vs progress, `WAIT`/`FULL`/`SIGN_IN` recovery, and the 10-second
  coalescing cap.  The conflict groups cover a change that stayed stuck and was changed again
  (every refusal word, state and follow-up), removals at one side met by
  changes at the other, a kill at each step of a split, and a creation whose
  reply was lost before it was removed or replaced, and a file that took over
  another's name and is then moved over a third one, renamed, removed or
  replaced itself before it was sent.
- The two-machine runs of the same test (2,000 seeds of 200 steps, half with
  the QuickXorHash service and half with the SHA-256 one): two engines create,
  save, rename, move, move over, remove and trash at random while calls fail,
  replies are lost, a split is stopped, machines go offline, pause and die, and
  binned items are restored.  After both settle, every content a user saved is
  at the service (live, binned or a version) unless that machine replaced or
  removed it before it was sent, both trees show the service's tree, extra
  copies of the same bytes and conflict copies with one writing machine are no
  more than lost replies explain, and no change is left waiting.
- `tests/cloud-read-host-test.{c,sh}`: the mount and the transfers against a
  stand-in kernel (`tests/cloud-kernel-fake.[ch]`) that fails the run when a
  userfs rule is broken, and a model service with injected faults: listing,
  attributes and link files (50,000 names), digests, the queue questions the
  store asks, reading in several orders, faults, changes and wrong bytes while
  fetching, reading a file not sent yet, reading ahead, whole files asked for,
  and reading 1 GiB in bounded memory.
- `tests/cloud-write-host-test.{c,sh}`: the writing side with the same
  stand-in kernel and service: a daemon killed at every step of the store and of
  a rename over a file, on the same boot and another; saving by rename in every
  state of both files; writers crossing a change at the service; moving files
  in and out; the order of an unpacking program while
  the bytes are still being stored; and two hundred seeds of two programs working
  at random while the daemon dies and the machine goes down.
- `tests/cloud-run-host-test.{c,sh}`: the whole daemon over the stand-in
  kernel, a stand-in accounts service and both fake services: reading, writing
  and removing, writing while the service is away and restarting, twenty kills
  while writing, a refused mount, a pause and a taken mount point, removing an
  account, two accounts, what `~/Cloud` may and may not be, and folders'
  numbers after a kill.
- `tests/cloud-numbers-host-test.{c,sh}`: the table of folder numbers alone:
  every broken shape of it, which line wins, four threads noting, and a disk
  or a directory that takes nothing.
- `tests/cloud-control-host-test.{c,sh}`: the daemon's commands with the same
  daemon and stand-ins (`tests/cloud-daemon-driver.{c,h}`): every kind of
  failed row and its retry, pages while rows go, a folder that cannot be made,
  marks, the service's trash and its refusals, downloading and freeing, every
  operation within 200 ms during a 100 MB upload, and operations while the
  account and the daemon end.
- `tests/cloud-local-host-test.{c,sh}`: files moved to the home, given up and
  renamed, with the same daemon and stand-ins: every kind of row of both
  services, saves before, during and in the middle of a move, bytes and records
  that were lost, a full disk, a kill at each step of a move and of a giving up,
  a file of the user's at the same name or changed meanwhile, a change being
  sent, folders with files of the service in them, and names.
