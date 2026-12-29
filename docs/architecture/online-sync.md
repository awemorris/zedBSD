# Online service synchronization

This document records the architecture of `userland/desktop/libonline/`, the
internal shared library used by the per-kind synchronization daemons and
desktop applications to keep offline copies of external online accounts.
`libonline` is not installed as a public system library; its source lists are
included directly by the programs that use it.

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
- **In-memory index**: keys are kept in a sorted array storing each key and its
  value's file offset and length; values are never held in memory and are read
  with `pread` without re-verifying CRC on lookup.  Opening loads all records
  and sorts once; each commit merges the sorted batch with the existing array
  in one linear pass.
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
