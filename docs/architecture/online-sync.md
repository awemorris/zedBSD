# Online service synchronization

This document records the architecture of `userland/desktop/libonline/`, the
internal shared library used by the per-kind synchronization daemons and
desktop applications to keep offline copies of external online accounts.
`libonline` is not installed as a public system library; its source lists are
included directly by the programs that use it.

## Speaking to a service

Network-facing daemons talk to external providers over HTTPS/1.1 through
`ol_tls` (`userland/desktop/libonline/tls.[ch]`) and `ol_http`
(`userland/desktop/libonline/http.[ch]`).  Both live in `LIBONLINE_NET_SOURCES`
in `userland/desktop/libonline/sources.mk` so non-network callers (applications,
Settings and the compositor) link only `LIBONLINE_CORE_SOURCES`.

### Verified TLS and cancellation

- **Strict verification**: every connection requires TLS 1.2 or newer and
  verifies both the certificate chain and the server's DNS host name (with SNI)
  or literal IP address against a CA file (`/etc/ssl/cert.pem` when `ca_file`
  is `NULL`).  There is no API flag, callback or environment override to weaken
  certificate verification.
- **Process-wide `SSL_CTX` cache**: `tls.c` caches verified client `SSL_CTX`
  instances per CA file path under a mutex so repeated connections avoid
  re-parsing PEM roots.  Each lookup compares the CA file's `stat` metadata
  (mtime, size, device and inode) and rebuilds the context when the bundle
  changes; each live `SSL` holds its own reference to its context.
- **Timeouts and cancellation**: sockets are non-blocking and `FD_CLOEXEC`,
  each resolved address has a 10-second connect cap within the caller's
  deadline, and every waiting `poll` watches an optional `ol_cancel` pipe so
  another thread can abort connecting, handshaking, writing or reading with
  `ECANCELED`.

### Bounded HTTPS/1.1 exchanges

- **URLs, methods and headers**: only `https://` URLs without userinfo,
  fragments, whitespace, controls or non-ASCII bytes are accepted (capped at
  16 KiB).  Allowed methods are `GET`, `POST`, `PUT`, `PATCH`, `DELETE`,
  `PROPFIND` and `REPORT` (`HEAD` is unused).  Outgoing requests always send
  `Accept-Encoding: identity` (no compression decompression-bomb surface), cap
  custom headers at 32 entries and 64 KiB total, and reject caller overrides of
  `Host`, `Content-Length`, `Connection`, `Authorization`, `Accept-Encoding`,
  `Range` and `If-Range`.
- **Credential allowlists and redirects**: every authenticated request
  (`OL_AUTH_BEARER` or `OL_AUTH_BASIC`) must match `ol_http_host_allowed`
  against the caller's host list (case-insensitive exact match or `.suffix`
  preceded by at least one DNS label, never matching IP literals, default port
  443); otherwise the request fails immediately with `EINVAL` without sending a
  byte.  Only `GET` follows `301`/`302`/`303`/`307`/`308` redirects (at most 5
  hops, `https://` only, preserving `Range` and `If-Range`).  If any redirect
  leaves the host allowlist, `Authorization` is stripped permanently and never
  re-attached even if a later redirect returns to an allowed host.  A request
  with `stay` set follows none: the redirect is its answer, also for `GET`
  (`accountd` asks this, so a token is never carried to another server).
- **Framing, limits and `sent`**: incoming responses skip up to 8 non-`101`
  `1xx` interim blocks, cap headers at 64 KiB and 100 lines, reject `Content-Length`
  combined with `Transfer-Encoding` or conflicting `Content-Length` values, and
  treat mid-body disconnects or close-delimited responses lacking TLS
  `close_notify` as `EPROTO`.  Such a body also sets `reply->cut`, so a caller
  can tell a lost connection from a malformed answer.  Two `Content-Length`
  headers that say the same length are accepted unless the request sets
  `one_length`.  `reply->sent` is set immediately before the
  first `SSL_write` and preserved (along with `reply->status` when already
  parsed) on every error return so callers can distinguish unsent failures from
  ambiguous writes.  All request, credential, header and response working
  buffers are wiped with `OPENSSL_cleanse` before release.
- **Streaming files and Range**: large uploads stream from `body_file` via
  64 KiB `pread` chunks (truncation mid-upload closes the connection and returns
  `EIO` with `sent == 1`).  Downloads with `output >= 0` write only `2xx`
  bodies via `pwrite` after checking `Content-Length` against `output_max`;
  non-`2xx` bodies never touch `output` and are captured in memory up to 64 KiB
  with any excess discarded.  On a `Range` request, a `200` reply closes the
  connection without reading the body and returns `ESPIPE` so the caller can
  restart cleanly, and a `206` reply with a missing or mismatched
  `Content-Range` start fails with `EPROTO`.
- **Keep-alive pooling**: each per-thread `ol_http` holds at most 8 idle
  keep-alive connections (1 per `host:port`, oldest evicted, dropped after 60
  seconds idle).  Only `GET`, `PROPFIND` and `REPORT` reuse a pooled connection
  when `ol_tls_idle` reports it open and unread, retrying at most once on a
  fresh connection if it closes before any response byte arrives.  `POST`,
  `PUT`, `PATCH` and `DELETE` always open a new connection and never retry,
  though their clean keep-alive connections may remain in the pool for later
  reads.

### Account cache and service sessions (`accounts.[ch]` and `session.[ch]`)

`ol_accounts` (`userland/desktop/libonline/accounts.[ch]`) holds one process-wide
connection to `accountd` over `kl_online_accounts_*`.  A single dedicated
worker thread runs `kl_online_accounts_wait` and `kl_online_accounts_take`
and dispatches replies to callers waiting on a `CLOCK_MONOTONIC` condition
variable:

- **Last-known-good snapshot**: `known` remains `0` until at least one `LIST`
  completes with `KL_ONLINE_OK`.  Across `LOST` and failed `LIST` replies, the
  prior account snapshot is retained rather than cleared to empty, and
  `LOST` wakes every in-flight `ol_accounts_token` waiter immediately with
  `KL_ONLINE_FAILED`.  The caller's `changed` callback runs outside internal
  locks only when the snapshot actually differs.
- **Bounded token waits**: `ol_accounts_token` waits up to 40 seconds and
  invokes `kl_online_accounts_cancel` if the caller's `ol_cancel` or the
  deadline fires.

`ol_session` (`userland/desktop/libonline/session.[ch]`) coordinates all
requests for one account and one use across threads:

- **FIFO gating and leaky budget**: callers enter in FIFO arrival order,
  waiting on the session's shared `wait_until` deadline, `parallel` active
  request limit, and a 60-second per-minute `budget` bucket capped at `budget
  / 6` at any instant.  Requests whose `cost` exceeds the bucket capacity pass
  once the bucket is full so they never starve indefinitely.
- **Credentials and 401 refresh**: non-`OL_CALL_PLAIN` calls check
  `ol_http_host_allowed` before requesting credentials or sending bytes,
  failing immediately with `OL_BROKEN` if the URL leaves the allowlist.
  Bearer tokens are cached in memory while more than 60 seconds remain and
  wiped on `ol_session_stop`, `CHANGED`, disabled use, or `401`.  Passwords
  (`password == 1`) are never cached (`until == 0`), are fetched per call, and
  select either the `user` string (`OL_NAME_USER`) or full account address
  (`OL_NAME_ADDRESS`) for HTTP Basic.  An authenticated `401` refreshes once
  with the rejected `serial` and retries the request; a second `401` returns
  `OL_SERVER` and delays the session for 5 minutes.
- **Outcome classification and backoff**: `OL_CALL_WRITE` failures after
  `sent == 1` (including `0`, `5xx` other than `503`, and truncated `2xx`
  bodies) map to `OL_UNKNOWN` and are never retried inside the session.
  `OL_WAIT`, `OL_SERVER` and `OL_OFFLINE` extend the shared `wait_until` with
  0 to 20 percent jitter (`423` Locked returns `OL_REFUSED` with `word`
  `"locked"` without delaying the session); read calls retry internally up to
  twice when the wait is 60 seconds or less.
- **Sanitized details and logging**: error codes and `error.message` are
  extracted from JSON (`error.innerError.code`, `error.code`,
  `error.errors[0].reason`, `error.status`, or string `error`) or XML
  (`valid-sync-token`), scrubbed with `ol_detail_clean` against the sent
  secret, URL and query string, and never logged.  `ol_log_call()` emits one
  line containing only service kind, method, status, classification, sanitized
  word, elapsed milliseconds and byte count.

## The store

Each account stores its offline state in one file (`data.db`, mode `0600` in a
`0700` directory) managed by `ol_db` (`userland/desktop/libonline/db.[ch]`).
SQLite is not in the base system, and synchronization only needs ordered prefix
scans and single-key reads and writes; search and sorting live in each
application's memory.  Large bodies (mail bodies, attachments and file data)
live in separate sibling files while `data.db` holds metadata, sync marks,
pending change queues and file names.

### File format and integrity

All multi-byte integers are little-endian and encoded byte by byte.

- **Header (32 bytes)**: two identical 16-byte copies, each holding the ASCII
  magic `OLDB0001` followed by an 8-byte random per-file nonce.
- **Frame header (24 bytes)**: magic `0x4d52464f` (`u32`), payload byte length
  (`u32`), strictly increasing serial number (`u64`), IEEE CRC-32 (`u32`) and a
  zero reserved word (`u32`).  The CRC-32 covers the file's 8-byte nonce, the
  encoded payload length, the encoded serial and the payload bytes.  Including
  the per-file nonce prevents stale blocks from another database or raw frame
  bytes stored inside a value from being accepted as valid frames during
  recovery.
- **Payload**: a sequence of records, each carrying an operation (`1` put, `2`
  delete), a zero byte, key length (`u16`), value length (`u32`), key bytes and
  value bytes.

Hard ceilings protect memory and disk usage: keys are 1 to 512 bytes of valid
UTF-8 without NUL or control characters, values are at most 1 MiB, a single
transaction payload is at most 16 MiB, a table holds at most 1,000,000 live
entries, and a file is at most 2 GiB.  An empty batch writes nothing and
returns `0`.

### Durability, indexing and compaction

- **Commits**: a batch is deduplicated so later writes to the same key win,
  assembled into one contiguous frame buffer, checked against `fstat` so a
  mismatched on-disk file length marks the handle broken (`EIO`) without
  writing, written with `pwrite`, and made durable with `fsync` before the
  in-memory index and any open watchers change or `0` is returned.  A failed
  `pwrite` reverts the file length with `ftruncate` so the handle remains
  usable.  A failed `fsync` or `ftruncate` marks the handle permanently broken
  (`EIO`) until reopened.  There is no un-flushed commit mode because the
  pending-change queue relies on `0` meaning durable on disk, and power loss
  can then only ever affect the final unacknowledged frame.
- **In-memory index**: a sorted array holds one 16-byte entry per live key: the
  value's file offset and length, and the position of the key in one buffer
  that holds all the keys (two bytes of length, the key, a NUL), so no key is
  allocated on its own.  Values are never held in memory and are read with
  `pread` without re-verifying CRC on lookup.  Opening loads all records and
  sorts once; each commit merges the sorted batch with the existing array in one
  linear pass.  The buffer grows by an eighth or by what is needed, and its
  positions are 32 bits.  Bytes of keys that no entry names any more (deleted,
  or shadowed by a later record at load) stay until they are more than half of
  the buffer and more than 64 KB; then the live keys are copied into a new
  buffer.  All the memory a commit needs, the room for new keys included, is
  taken before anything is written, so `ENOMEM` leaves the file and the index as
  they were; a pack that cannot get its memory changes nothing and is tried
  again by a later commit.
- **Compaction**: after a commit, when dead bytes exceed half the file size and
  the file exceeds 4 MiB, compaction first re-verifies every existing frame from
  the header to `file_size` with `db_read_valid_frame` so silent on-disk
  corruption is never re-signed with a fresh CRC; a verification mismatch leaves
  the file untouched and marks the handle broken (`EIO`) so the next open
  handles it as damage (allocation failure during verification is treated like
  any other pre-rename compaction failure).  Otherwise live entries are
  rewritten in sorted key order in roughly 1 MiB frames into `<path>.new` with
  a fresh nonce and continuing serial numbers, refusing to rename and failing
  with `ENOSPC` if the rewritten file would exceed the 2 GiB ceiling, followed
  by `fsync`, atomic `rename`, and directory `fsync`.  On failure before rename,
  `<path>.new` is removed, the current file continues in use, and compaction is
  not retried until the file grows by another 4 MiB.  Open-time damage repair
  skips the pre-compaction full-file re-verification because it rewrites only
  the already validated surviving frames.

### Open order, version safety, truncation versus damage, and concurrent readers

Only the sync daemon opens a database with `OL_DB_WRITE`.  Open follows a strict
order before mutating any state:

- **Newer format versions**: before deleting `<path>.new`, creating markers, or
  truncating anything, both writer and reader opens inspect the header (the
  first 8 bytes for 8..31 byte files, or both 16-byte copies for files of 32
  bytes or more).  If neither copy starts with `OLDB0001` and at least one
  starts with `OLDB` followed by four ASCII digits, open returns `ENOTSUP`
  without writing, unlinking, or truncating anything.  On a reader handle, an
  `ol_db_refresh` reopen that hits `ENOTSUP` returns `ENOTSUP` while leaving the
  previous open descriptor readable.
- **Unfinished creation**: after removing any leftover `<path>.new` and checking
  for `<path>.damaged` with `lstat`, an empty file, a partial header prefix
  shorter than 32 bytes, or a 32-byte all-zero file is initialized with a fresh
  header, flushed, and opened cleanly (unless `<path>.damaged` was already
  present).
- **Clean open durability**: even when no tail truncation is needed, a clean
  writer open always runs `fsync(file)` followed by directory `fsync` before
  returning.  This guarantees that any frame written by a previous process that
  died between `pwrite` and `fsync` (and any un-synced file creation or
  compaction rename) is durable on disk before the new process relies on it and
  deletes upstream `incoming/` entries.  A failure here refuses the open with
  that errno and creates no `.bad-` copy.
- **Truncated or partially written tail**: if bytes remain after the last valid
  frame and a byte-by-byte scan finds no valid frame with matching nonce, CRC,
  record layout and strictly larger serial after it, open inspects the first
  corrupted frame's 24-byte header.  If that header is intact (valid magic, zero
  reserved word, serial equal to `last_serial + 1`, bounded length) and its
  declared end lies strictly before `file_size`, further frames existed past it,
  so the file is treated as damaged (`*damaged == 1`).  When the declared end
  equals or exceeds `file_size`, or the header itself is corrupted, the tail is
  truncated to the end of the last valid frame and opened cleanly
  (`*damaged == 0`); losing two or more trailing frames whose first frame header
  was itself destroyed cannot be distinguished from an uncommitted final write
  and is a known limit of the format.
- **Mid-file, multi-tail, or header damage and persistent `.damaged` marker**:
  before copying or renaming anything, writer open creates an empty
  `<path>.damaged` marker (mode `0600`, `O_CREAT | O_NOFOLLOW | O_CLOEXEC`,
  preserving an existing marker), flushes the marker file and its directory,
  copies (never renames) the original file to `<path>.bad-<seconds>`, and
  rewrites recoverable frames via `<path>.new` (`fsync`, `rename`, directory
  `fsync`).  Pruning retains the newly created `.bad-` file plus the two newest
  other backups so a backwards system clock never deletes the backup just
  written.  Because `<path>.damaged` is durable before `rename`, subsequent
  writer opens keep reporting `*damaged == 1` (without creating extra `.bad-`
  backups) even after a crash or power loss during or after repair, until the
  caller saves all resulting state resets and calls `ol_db_damage_done` (which
  unlinks `<path>.damaged` and flushes the directory without taking the table
  lock).  If `<path>.damaged` cannot be created (for example `ENOSPC`), open
  fails with that errno and leaves the original file untouched.

Applications open the same file read-only without ever writing, truncating, or
inspecting `<path>.damaged` (`*damaged == 0`).  `ol_db_refresh` reopens from
scratch if the path's inode changed (after compaction or repair) or continues
from the previous offset on the same inode; reopening a file whose header is
unreadable both before and after reports `*changed == 0`, while every other
reopen reports `*changed == 1`.  If the path disappears because the account
directory was moved, `ol_db_refresh` returns `ENOENT` while the already-open
file descriptor stays readable.  A reader-writer lock on each handle allows
concurrent access across threads.

### Watchers (`ol_db_watch`)

In-daemon components that maintain an in-memory mirror of a table (such as a
cloud filesystem tree) consume committed key names via `ol_db_watch_*` on the
writer handle instead of callbacks.  Avoiding callbacks preserves a single
strict lock order (`kind -> queue -> ol_db -> ol_db_watch`), because
`ol_db_commit` may be called while holding the queue lock and calling back into
a kind's lock would invert the lock order and deadlock.

- **Delivery and atomicity**: after `fsync`, under the same `ol_db` write lock
  that updates the sorted index, every open watcher receives every put and
  deleted key of the committed batch in O(1) amortized time per key via a hash
  table (zero overhead when no watcher is open; empty batches, failed commits
  and compactions emit nothing).  Every commit that returns `0` is therefore
  visible to a subsequent `ol_db_watch_take`, and one commit is never split
  across two takes.
- **Full-rescan fallback (`all == 1`)**: the initial take after
  `ol_db_watch_open`, accumulation past 20,000 distinct keys or 4 MiB of key
  bytes, or any memory allocation failure while recording discards queued keys
  and sets `all = 1` (`keys == NULL`, `count == 0`).  Commits never block, fail,
  or silently drop keys.  Subsequent takes return to per-key tracking.
- **Allocation-free take and lifecycle**: `ol_db_watch_take`, `ol_db_watch_wait`
  and `ol_db_watch_stop` take only the watcher's inner mutex (never `ol_db`'s
  lock), and `ol_db_watch_take` transfers ownership of the queued key array
  without allocating; if a caller fails to apply a returned set of changes, it
  is the caller's responsibility to rescan the full table next time.  Multiple
  watchers may be open simultaneously.  Shutdown calls `ol_db_watch_stop`,
  joins consumer threads, calls `ol_db_watch_close`, and finally calls
  `ol_db_close`.

### JSON helper

`userland/desktop/libonline/json.[ch]` wraps `userland/desktop/mediastorage/json.[ch]`
(`mj_read` and `mj_write`) using `fmemopen` and `open_memstream` without
modifying the underlying parser:

- `ol_json_parse` skips one leading UTF-8 BOM and runs a single non-recursive
  validation pass before parsing, rejecting documents over 16 MiB, nesting
  deeper than 32, more than 200,000 values, any raw NUL byte, invalid UTF-8
  (overlong forms, raw surrogate bytes, or code points past `U+10FFFF`), or
  trailing bytes.  Escaped lone UTF-16 surrogates (an unpaired high or low
  `\uXXXX` escape, including the first high half of `\ud83d\ud83d\ude00`) and
  `\u0000` in both keys and string values are replaced with `\ufffd` (decoded
  as `U+FFFD`) in a private copy only when present, leaving the caller's input
  bytes, valid surrogate pairs and escaped backslashes (`\\ud83d`) untouched.
- `ol_json_write` runs the same bounded pre-check (16 MiB, depth 32, 200,000
  values, UTF-8, NUL) on the serialized output and frees the buffer on failure,
  guaranteeing that a `0` return can always be parsed back by `ol_json_parse`.
- `ol_json_set_text` validates both key and text with the same UTF-8 checker
  used by `ol_json_parse`, returning `EINVAL` without modifying the object on
  non-UTF-8 input.
- Typed getters return `NULL` or `ENOENT`/`EINVAL`/`ERANGE` on absence or type
  mismatch.  `ol_json_integer` accepts either a JSON number or a decimal digit
  string (rejecting decimals and exponents) so 64-bit service identifiers past
  `2^53` survive without floating-point loss.
- `ol_json_time` parses RFC 3339 timestamps with `Z` or a numeric offset into
  UTC seconds and nanoseconds, truncating fractional seconds past 9 digits,
  clamping leap second `:60` to `59`, and rejecting timestamps without an
  offset.

## Marks and pages

Incremental synchronization (`sync.h`, `sync-core.c`, `sync.c`) keeps an
opaque per-stream mark under `m/<stream>` and individual items under
`i/<stream>/<id>` (percent-encoded for `%`, `/` and control bytes via
`ol_key`, capped at 512 bytes).  Every stored item begins with a 12-byte
header (`L` or `X`, 10-digit decimal generation, and `\n`).

- **Atomic page commits**: each fetched page is committed in a single database
  transaction alongside `m/<stream>` and optional `page.extra` keys under the
  queue lock.  Empty pages with a `next` token continue; duplicate consecutive
  `next` tokens, missing both `next` and `done`, or exceeding 10,000 pages
  report `OL_BROKEN` without advancing the saved mark.  If a `next` cursor is
  older than 24 hours, it is discarded back to `done` (or triggers a full sync
  when no `done` exists).
- **Full resync and sweep**: scope changes, missing marks, or `OL_MARK_GONE`
  increment the stream generation strictly above both `m/<stream>` and all
  existing `i/<stream>/` headers, keep prior items readable while paging in
  `FULL` phase, and then delete stale-generation items in 1,000-item `SWEEP`
  batches.  Items touched by waiting queue changes are preserved as `'X'`
  placeholders until those changes settle or are discarded.  More than three
  `OL_MARK_GONE` resets within 24 hours pause that stream for 6 hours.
- **Page-versus-queue overlap**: if a page contains an item settled in the
  queue after the page request began and its content differs from the store,
  the page is discarded and refetched with the same mark up to three times; on
  the fourth overlap the page is committed and `*again` is set to 1.  While
  any queue change is in flight, committed/deleted page item keys are tracked
  in memory so queue completion skips overwriting newer service state.

## Waiting changes

Local mutations (`queue.h`, `queue.c`, `queue-run.c`) live under `q/<seq>`
(20-digit zero-padded sequence) with monotonic sequence numbers tracked in
`n/last`, outcome deduplication in `u/<uuid>` (retained for 30 days after all
older queued changes finish; `ol_queue_record` reads what became of a change),
created-object ID mappings in
`a/<temporary name>`, and kind-owned multi-step send checkpoints in
`k/send/<uuid>`.

- **Temporary names**: an object the service has not made yet is named
  `new-...` (Mail, Files: `new-<uuid>`) or `i/<stream>/new-<uuid>` (Calendar:
  a 16-character stream and a UUID in lower case, nothing after it); any other
  name, such as a CalDAV `new-party.ics` under a stream, is the service's
  (`ol_object_is_new`).  When the change that makes the object is done, its
  key is written under `a/`, and later changes, discarding, and what an
  application reads (`ol_pending_read`) follow it
  (`ol_queue_resolve_object`).

- **Application spool (`incoming/`)**: applications write optional `.data`
  then `.json` atomically (`temp -> fsync -> rename -> dir fsync`, strictly
  increasing nanosecond prefixes even across backward clock jumps) and
  re-`stat` via the account path before reporting success.  The daemon links
  `.data` into `payload/<uuid>`, commits `q/` + `u/` = `"queued"` + `n/last`
  atomically, and only then unlinks the `incoming/` files; corrupt or missing
  spool files become `blocked` (`unreadable`).
- **Three states and pre-send checks**: only `waiting`, `sending` and
  `blocked` are persisted.  Entering `sending` commits `tried = 1` and
  `first_sent` (when `unsure == 0`), clearing `restart` and `twice` on disk.
  Uncertain outcomes (`OL_UNKNOWN`, 2xx `OL_BROKEN`, `sending` at open, or
  `damaged`) set `unsure = 1`, cleared only by `OL_PROBE_NOT_DONE`.  Before
  sending, `OL_HOW_PROBE` (and `OL_HOW_KEYED` when `restart == 1` or
  `first_sent` is absent, future, or over 1 hour old) runs `probe`; `restart
  == 1` runs `now` -> `same` before re-sending.  `twice == 1` is honored only
  for `blocked` (`unknown`) user retries and cleared on `sending`, `blocked`,
  or damaged reopens.
- **Dependencies, joining and isolation**: same-object changes run strictly
  in sequence order; `after[]` waits on `u/` (`"needs"` if discarded); and
  `waits` handles dynamic dependencies without cycles (`"failing"` after five
  invalid answers).  `join` merges eligible trailing edits (`waiting` with
  `tried == 0`), stuck `blocked` items (U8), and failing sends with waiting
  followers (U11), respecting `OL_HOW_JOINS` when `unsure == 1`.  `OL_FULL`
  pauses only payload-bearing changes for 30 minutes, `outcome->apart != 0`
  pauses only that `op`, and `ENOSPC` result commits stay save-pending in
  memory without resending over the network.
- **Waits of the whole queue**: an outcome of `OL_WAIT`, `OL_SERVER` or
  `OL_OFFLINE` without `apart` holds back every change until `retry_at`,
  which the session grows by its own backoff, or for one minute when no time
  was named; `ol_queue_run` then goes on by itself.  `OL_SIGN_IN` and
  `OL_DENIED` hold the queue until `ol_queue_wake`, because the user has to
  act.
- **Known limits**: (1) if the database is lost completely and the system wall
  clock also moved backward, newly generated sequence numbers cannot be
  guaranteed to exceed previously reported `n/last` values; (2) if the wall
  clock moves backward while the daemon is stopped, elapsed time against
  `first_sent` may appear shorter than 1 hour; (3) on a damaged database
  where `q/` deletion frames were lost, resurrected `OL_HOW_REPEAT` changes
  re-apply their stored value (and if later edits were lost, an older value
  can win).

## When a change cannot be saved

When a local change cannot be applied at the service, one stuck item must not
block unrelated items or hide why it stopped.  Three pure, clockless and
I/O-free core modules handle reason classification, stall detection and
sanitized technical details across mail, calendar and cloud storage:

### Reason vocabulary (`words.[ch]`)

`userland/desktop/libonline/words.[ch]` maps fixed machine-readable reason
words to a handling class and short English message keys suitable for `kl_tr`:

- `OL_WORD_USER`: waits for user action or a newer change to the object
  (`name`, `long`, `large`, `read_only`, `gone`, `source`, `conflict`,
  `needs`, `returned`, `unknown`, `unreadable`, `damaged`, `address`,
  `crossing`, `rule`, `not_invited`, `refused`).
- `OL_WORD_AUTO`: retried automatically every 30 minutes while remaining
  visible as blocked until it succeeds (`stalled`, `failing`, `busy`,
  `locked`).
- `OL_WORD_ACCOUNT`: account-wide trouble shown on the account rather than
  blocking every queued object (`full`, `sign_in`, `denied`, `offline`,
  `newer`, `service`; `full` may also tag a refused upload).

`ol_word_find` never returns `NULL`; unknown, empty or `NULL` words fall back
to `"refused"`.  The word `gone` is reserved for file changes whose destination
folder disappeared at the service; deleted calendar events or messages use
`conflict` instead.

### Progress watchdog (`stall.[ch]`)

`userland/desktop/libonline/stall.[ch]` detects transfers that stop making
progress without consulting the system clock, filesystem or threads; callers
supply monotonic timestamps in milliseconds:

- A transfer becomes `"stalled"` once counted active time without progress
  reaches 5 minutes (`300,000` ms), or `"failing"` after 5 consecutive failed
  attempts, whichever occurs first.
- Time while `running == 0` (offline, sync turned off, service `Retry-After`
  waits, or waiting in queue) is not counted.  Any single step longer than
  60 seconds is capped at 60 seconds so host sleep jumps are not charged
  against the 5-minute budget; callers invoke `ol_stall_run` at most every
  30 seconds while a transfer is active.
- Forward progress is defined as the highest confirmed byte offset (`most` —
  bytes accepted by the service for uploads, or written to disk for downloads)
  strictly increasing, which clears `still`, `failures` and `restarts`.
  Starting over does not clear `most`, preventing an endless loop of cutoffs
  at the same byte offset.
- For the first restart after `most` last grew (including after a user or
  30-minute automatic `ol_stall_retry`), advancing the attempt position
  `now_at` clears `still` so a multi-gigabyte upload whose session expired can
  take more than 5 minutes to reach its previous high-water mark.  Subsequent
  restarts require `most` itself to grow.
- Callers call `ol_stall_retry` at the start of every 30-minute automatic retry
  as well as user retries so `still` and `failures` reset while `most` stays.
  `most` and `failures` are plain integers suitable for persisting in a queued
  change's JSON across daemon restarts.

### Sanitized error details (`detail.[ch]`)

`userland/desktop/libonline/detail.[ch]` stores and formats only the fixed
structured fields of `struct ol_detail` (`time`, `status`, `code`, `text`,
`request`, `done`, `total`, `attempts`) with no extension hook for arbitrary
caller text:

- `ol_detail_code` accepts at most 64 ASCII alphanumerics plus `.`, `_` and
  `-`, truncating at the first disallowed byte.
- `ol_detail_clean` inspects the complete raw input for credentials **before**
  stripping URLs or truncating: if any supplied secret appears verbatim,
  percent-encoded (single, double or form `+`), base64-encoded,
  base64url-encoded or inside HTTP `Basic` credentials, or if the input
  contains an `eyJ` token of 20 or more characters or anything after
  `Bearer `, the entire output string is cleared to empty.  Clean messages then
  have `user:pass@`, `?query` and `#fragment` stripped from `http://` and
  `https://` URLs, invalid UTF-8 bytes replaced with `U+FFFD`, ASCII spaces,
  control characters, newlines and Unicode bidirectional control characters
  collapsed to single ASCII spaces, and output truncated to at most 500 bytes
  on a UTF-8 character boundary.
- `ol_detail_store` and `ol_detail_read` serialize and restore `struct ol_detail`
  as JSON through `ol_json_*`, re-applying field sanitization in both
  directions.
- `ol_detail_lines` formats populated fields into up to four lines (local
  `HH:MM` / HTTP status / code, quoted message text, decimal byte progress and
  attempt count, and request ID), omitting empty lines so on-screen display and
  clipboard copy produce the exact same text.

## The daemons

Each service kind (`mail`, `calendar`, `cloud`) runs as its own synchronization
daemon driven by a single `struct ol_daemon_kind` descriptor passed to
`ol_daemon_main` (`userland/desktop/libonline/daemon.[ch]`), paired with the
UNIX control socket protocol in `userland/desktop/libonline/control.[ch]`:

- **Control socket (`control.[ch]`, CORE)**: binds `$HOME/.local/share/keiland/<kind>/control.sock`
  (`0600`, peer UID verified via `getpeereid`, rejecting paths past
  `sockaddr_un.sun_path` with `ENAMETOOLONG`), caps concurrent clients at 16
  and per-client output buffers at 256 KiB (closing stalled readers), frames
  every message with a 16-byte little-endian header (`0x31434c4f`, version 1,
  op, JSON length up to 64 KiB, request ID), and coalesces `WATCH` status
  and store-changed notifications to at most once every 200 ms.  `ol_watch`
  follows multiple kinds on a single background thread with 1..30 s
  reconnect backoff, retaining prior `accounts` with `running == 0` while
  disconnected and expiring unattached requests after 5 s with `ENOTCONN`.
- **Single-instance startup and shutdown**: sets `umask(077)`, disables core
  dumps (`RLIMIT_CORE = 0`), ignores `SIGPIPE`, acquires an exclusive
  `flock(LOCK_EX | LOCK_NB)` on `<kind>/lock` (exiting `75` if already held),
  and routes `SIGTERM`/`SIGINT` through a self-pipe on the main thread (exiting
  `76` within 3 seconds).  Clean exit `0` occurs only when `known == 1`, no
  accountd target, `extra` account, or account directory exists, and
  `kind->background` is not `1` for 60 seconds.
- **A kind's commands**: an operation from `256` up that `urgent` passes on runs
  `kind->command` on a second thread of the account, one at a time in order, so a
  round waiting for the service does not hold it; that thread ends before the last `end`.
- **Account lifecycle and adoption**: keeps `<kind>/held` on disk whenever at
  least one account directory exists.  While `known == 0`, `extra` accounts
  sync normally and existing accountd directories remain readable on the
  control socket in `waiting` without adding, adopting or removing entries.
  When an account appears, existing inactive/`missing` directories matching the
  same ID or `(service, address)` are adopted before creating a new directory
  (`ol_db_open` -> `ol_queue_open` -> `ol_queue_hold("returned")` ->
  `ol_sync_reset` on all streams -> `account.json` -> close -> `rename`), and
  disappearances enter `missing` after 60 seconds without deleting data.
- **Extra reloads, damage, `ENOTSUP` and `EIO`**: reloads `kind->extra` on
  `SYNC`, `ol_daemon_accounts_changed` and every 60 seconds (preserving prior
  accounts if `extra` fails with `errno != 0`), restarting only workers whose
  account fields or `settings` text changed (`end` completes before the new
  `begin`, deferring incoming control requests during restart).  Damaged
  tables reset all streams and clear `ol_db_damage_done` only after `begin`
  returns `0`, `n/begin` preserves `ol_worker_damaged` across missing-`n/last`
  restarts, `OLDB0002` (`ENOTSUP`) leaves files untouched with `broken`/`newer`,
  and runtime `EIO` triggers `end` -> reopen -> `begin`.  A kind says why its
  `begin` or `round` is about to fail with `ol_worker_reason` (a word of
  `words.c`), which the status then carries with `broken` until the next `begin`.
- **Pause persistence and isolation**: `PAUSE`/`RESUME` persist atomically
  via `control.json` (`temp -> fsync -> rename`), stopping automatic `round`
  and `ol_queue_run` while still collecting `incoming/` via `TAKE` and
  running user `urgent`/`command` calls.  `outcome->apart != 0` surfaces
  the op's error word without altering `phase`, polling intervals or `round`.
- **Compositor supervision and status (`online-daemons.c`, `online-bar.c`,
  `online-zedbsd.c`)**: inside an unlocked/active user session, the compositor
  watches account lists from `accountd` and manages `mailsync`,
  `calendarsync`, `cloudsync` and `remotefilesd` (held only: no account starts
  it) lifecycles (restarting after idle exit `0`
  or lock contention `75` in 60 seconds, backing off crash loops from 2
  seconds to 10 minutes after four failures in 60 seconds, and avoiding tight
  respawns for missing executables). When at least one readable Storage
  account and an executable `cloudsync` exist and the session is unlocked, the
  compositor lazily opens `kl_backend_online_status_open`, displays the Cloud
  Storage icon with 2-second start / 1-second linger busy hysteresis, and
  exposes a 1-line status row and pause switch in the status panel.

## Leaving an account

Removing an account or turning off a use follows a fail-closed, two-phase
sequence split between `keep.[ch]` (CORE), `leave.[ch]` (NET) and `daemon.[ch]`:

- **Local copy staging (`keep.[ch]`, CORE)**: writes exported unsent items and
  out-of-queue drafts under `<parent>/.part-<hex>/`, deduplicates directory
  names (`<name>`, `<name> (2)`, ...), verifies per-file written bytes and
  rejects `ENOSPC` / `EIO` / cancellation without leaving partial exports,
  streams files in 64 KiB chunks while re-checking cancel hooks and verifying
  exported file sizes and contents before `fsync`-ing each file and
  atomically renaming `.part-<hex>/` to the final export directory.
- **Control operations (ops `13..18`)**:
  - `UNSENT` (op `13`): drains `incoming/`, counts copyable vs non-copyable
    unsent items and out-of-queue work via `kind->unsent`, returns `through`,
    total `bytes`, `lost` count, `stay` token, `keep` directory status
    (`keep_dir`, `keep_name`, `keep_mark`) and item breakdown.
  - `HOLD` (op `14`, optional `use` `0`/`1`): pauses worker round/queue
    execution cleanly (`kind->hold(worker, 1)` on hold-capable kinds, returning
    `EBUSY` if an in-progress write exists) and binds the hold to the calling
    client ID; disconnecting or daemon restart releases the hold cleanly.
  - `KEEP` (op `15`): runs `kind->keep` to stage an external copy, caches
    `k/keep` (`through`, `mark`, `parent`, `name`) so repeated calls with
    unchanged state reuse the existing export, and reports updated `lost`.
  - `FORGET` (op `16`): verifies `through` via `ol_queue_beyond`, verifies
    `stay` against `<id>/stay.json` (returning `ECANCELED` on mismatch),
    persists `<id>/forget.json` (`use`, `through`, `stay`, `time`), and calls
    `kind->forget` (removing `forget.json` if it rejects with `EAGAIN`/`EBUSY`).
  - `UNFORGET` (op `17`) and `RELEASE` (op `18`): remove `forget.json` and
    release the hold (`kind->hold(worker, 0)`), resuming sync.
- **Evaluation and two-phase purge (`leave.[ch]`, NET)**: deletes an account
  directory only when all four conditions hold on freshly re-read disk state:
  (1) `forget.json` is valid and `stay` still matches `stay.json` (or both
  absent), (2) `known == 1` and the account or marked `use` is absent from
  the account list (otherwise waiting for client disconnect + 60 s grace
  before calling `ol_queue_hold(..., "returned")` and removing `forget.json`),
  (3) `ol_queue_beyond` shows no changes past `through`, and (4) after
  `kind->end` (with store kept open), `kind->forget` returns `0` (`EBUSY`
  keeps `<id>/` in `held` and retries at 1 s then 30 s).  Purge then closes
  DB/queue handles, renames `<id>/` to `purge-<id>/` and `fsync`s, re-checks
  `incoming/` and `stay.json` (rolling back `purge-<id>/` to `<id>/` and
  holding `returned` if anything appeared), atomically renames to
  `gone-<id>-<16hex>/` as the commit point, and recursively removes contents
  without following symlinks or crossing mount boundaries (`account.json`
  last).  Startup `ol_leave_startup_cleanup` completes leftover `gone-*`
  deletions and restores interrupted `purge-<id>/` directories before
  reconciliation and adoption run.

## Settings' Cloud page

Settings follows the daemons with `ol_watch` while its Cloud page is open
(`userland/desktop/settings/cloud.c`), only those whose program is installed.
Under an account's switches, each use turned on has one line, the first of
these that holds (`se_cloud_sync_line`): none for an account that waits for a
sign-in (the card asks for it); a daemon that does not run; a removal under
way (`held`, `keeping`); syncing stopped, with the changes kept; changes the
service did not take, naming the app that shows them; a refused or full
account; a damaged, newer or unwritable record; a cloud folder that cannot be
made; offline; a synchronization under way or changes being sent; never
synced; and the last synchronization, today's by the time and another day's by
the date.

The card's **Sync Now** sends `SYNC` to the running daemons of the uses turned
on; **Stop Syncing** and **Start Syncing** send `PAUSE` and `RESUME` to every
running daemon, so a use turned on later starts the same way.  A request
refused is said on the card for five seconds.  The Welcome's Accounts step
shows neither lines nor buttons.

### Removing with the copies (`cloud-leave.c`)

On zedBSD, removing an account, turning off a use and erasing a copy left
behind go through one state machine over a popup.  Only the daemons whose
directory has a record of the account are asked, and Settings never removes a
copy itself.  The steps are: `UNSENT` to each (90 s); a question when something
has not reached the service (copy it, or go without, or cancel); `HOLD` (retried
while busy); `UNSENT` again, asked once more if more would be lost than shown;
`KEEP` when a copy is wanted; `FORGET` to every one; only then `remove` or
`set_uses` at the account service.  A failure or a lost connection is taken
back with `UNFORGET` and `RELEASE`, and the account service is asked nothing it
was not already asked.  A connection lost while the account service works is
settled by reading the list again.

Enter decides nothing when something would be lost: the answers are chosen by
a button (Tab and Space, or a press).  When a daemon does not answer, the
account may be removed leaving the copies: a new `stay.json` is written into
every directory of the account (synced) before the account service is asked,
and nothing is asked if one cannot be written.

The page shows a card for a copy whose account is not in the list (**Erase the
Copy**), and, under a use that is off, the copy kept with the same button.

### Files that could not be synced (`cloud-files.c`, `page-cloud-files.c`)

When the cloud daemon tells of files it could not sync, the accounts' page has
a card that counts them; its **Show** opens a view of the page (`settings
cloud files` opens it directly).  The list is `FILES` `{"section":"failed"}`,
all pages of it (`after` the last key) up to 10,000 rows while the view is
shown and the first page for the card, asked only while the page is shown, at
most once a second after the daemon's status or store changes; the old rows
stay until the new list is whole.  Rows are known by account and key, so the
open row, the keyboard and the scroll survive a renewal and every request
names the row it was drawn for.  Only the rows in the pane are drawn.

The user's rows come first ("Needs your attention"), then those tried again by
themselves (the automatic words, `busy`, `offline`, `service` and failed
downloads).  A row opens to what helps, the buttons of its `can` (`AGAIN`,
`RENAME`, `MOVE_LOCAL`, `DROP`) and the service's details with **Copy**, which
copies the sanitized detail lines only.  Renaming and discarding ask in a
popup; Enter keeps the file.  A daemon that does not run fades the rows and
takes their buttons.  No file name is logged.  On a desktop without the
daemons `cloud-files-none.c` is linked and the list is empty.

## Tests

Host test suites validate `libonline` under AddressSanitizer,
UndefinedBehaviorSanitizer and ThreadSanitizer using local `127.0.0.1`
loopback servers and `tests/accountd-fake.c`:

- `tests/online-fake/server.py` and `tests/online-fake/sample.py` (sourced via
  `tests/online-fake.sh`) provide a modular TLS 1.2+ fake service with a
  plain HTTP control port (`/plan`, `/tokens`, `/change`, `/stats`, `/data`)
  for fault injection (`status`, `retry_after`, `reason`, `delay_ms`,
  `cut_before`, `cut_after`, `cut_body`, `bad_json`, `expire_mark`,
  `wrong_host_next`) without logging or recording tokens, bodies or queries.
- `tests/online-session-host-test.sh` exercises the classification table,
  `401` refresh and `serial` handling, shared `Retry-After` gating across
  threads, `parallel` and `budget` bounds, `cut_after` non-retry semantics,
  `accountd` loss/restart recovery, `wrong_host_next` and `EINVAL` handling,
  Basic `OL_NAME_USER`/`OL_NAME_ADDRESS` switching, per-call password fetching,
  200 ms cancellation/stop bounds, secret/query scrubbing in `outcome.text`,
  and log confidentiality.
- `tests/online-sync-host-test.sh` exercises incremental page fetches, empty
  and 10,000-page bounds, `extra` atomic commits, `OL_MARK_GONE` 6-hour
  throttling, `SWEEP` and `'X'` preservation, overlap retries, and `ol_key`
  encoding under ASan+UBSan.
- `tests/wayland-online-status-host-test.sh` and
  `tests/wayland-online-daemons-host-test.sh` and
  `tests/wayland-online-bar-host-test.sh` verify the backend `ol_watch` wrapper
  (under ASan+UBSan and TSan), compositor daemon supervision/backoff/missing
  binary handling, and Cloud Storage bar icon, hysteresis, pause rollback, and
  status-panel row rendering.
- `tests/online-queue-host-test.sh` verifies CORE-only linking (no TLS or
  OpenSSL dependencies), all transition/crash rows (`T`, `S`, `R`, `O`, `U`,
  `A`, `W`, `J`, `C`), `OL_HOW_JOINS`, `apart` isolation, 2,000 randomized
  scenarios, and concurrent `ol_db_watch` operation under ASan+UBSan and
  TSan.
- `tests/online-daemon-host-test.sh` exercises `online-sample-daemon.c`,
  `control.[ch]` and `daemon.[ch]` end-to-end under ASan+UBSan: lock exit 75,
  `SIGTERM` exit 76 within 3 s, `known == 0` persistence vs idle exit 0,
  `background` key, `WATCH` coalescing/backoff/`ENOTCONN`, `FRONT`, `urgent`
  during slow rounds, `PAUSE`/`RESUME` persistence, `extra` reload/restart
  ordering, `apart` isolation, adoption and `returned` gating, damaged-DB
  and `EIO` recovery, and `OLDB0002` (`ENOTSUP`) non-destructive handling.
- `tests/online-keep-host-test.sh` validates `keep.[ch]` under CORE-only linking
  and full ASan+UBSan (`10,000` files, deep directory trees, 1 GiB sparse
  file preservation, `ENOSPC` fault injection across every phase, readback
  corruption detection, duplicate `" (2)"` naming, and crash `.part-`
  recovery).
- `tests/online-leave-host-test.sh` validates `leave.[ch]`, `daemon.[ch]`,
  and `online-sample-daemon.c` end-to-end under ASan+UBSan across hold/disconnect
  races, `KEEP` and `FORGET` rejection/recovery, two-phase `purge-`/`gone-`
  crash recovery, `stay.json` races, `OLDB0002` (`ENOTSUP`), symlinks/non-crossed
  mounts, hold-capable write gating (`EBUSY`/`EROFS`), 500 randomized trials,
  and log confidentiality.
- `tests/online-cross-check.sh` cross-compiles all `libonline/*.c` files with
  `mailer`'s flags for `x86_64`, `rpi5` and `vf2` with zero warnings.
- `tests/settings-cloud-status-host-test.sh` checks every sentence of the
  Cloud page's sync lines, and the page against stand-in daemons: opening,
  losing and finding them, the buttons' and the keyboard's requests, a refusal
  and its passing, and narrow and wide windows in each language.
- `tests/settings-cloud-leave-host-test.sh` removes accounts, turns uses off
  and erases copies on stand-in daemons: each answer of the popup, the steps in
  order, each failure and what it takes back, leaving the copies of a daemon
  that does not answer, the cards of copies left, and the popup in narrow and
  wide windows in each language.
- `tests/settings-cloud-files-host-test.sh` runs the files view against a
  stand-in cloud daemon: 0, 1, 33 and 10,000 rows, rows that go and move
  while fetched, every operation and refusal, both discard popups, the keyboard
  alone, a daemon that stops, broken answers, no file name in the log, and
  each language at three sizes.
