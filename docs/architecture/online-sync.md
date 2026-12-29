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
  assembled into one contiguous frame buffer, written with `pwrite`, and made
  durable with `fsync` before the in-memory index changes or `0` is returned.
  A failed `pwrite` reverts the file length with `ftruncate` so the handle
  remains usable.  A failed `fsync` or `ftruncate` marks the handle permanently
  broken (`EIO`) until reopened.  There is no un-flushed commit mode because the
  pending-change queue relies on `0` meaning durable on disk, and power loss
  can then only ever affect the final unacknowledged frame.
- **In-memory index**: keys are kept in a sorted array storing each key and its
  value's file offset and length; values are never held in memory and are read
  with `pread` without re-verifying CRC on lookup.  Opening loads all records
  and sorts once; each commit merges the sorted batch with the existing array
  in one linear pass.
- **Compaction**: after a commit, when dead bytes exceed half the file size and
  the file exceeds 4 MiB, live entries are rewritten in sorted key order in
  roughly 1 MiB frames into `<path>.new` with a fresh nonce and continuing
  serial numbers, followed by `fsync`, atomic `rename`, and directory `fsync`.
  On failure before rename, `<path>.new` is removed, the current file continues
  in use, and compaction is not retried until the file grows by another 4 MiB.

### Truncation versus damage, and concurrent readers

Only the sync daemon opens a database with `OL_DB_WRITE`.  On open it removes
any leftover `<path>.new` and scans frames sequentially:

- **Truncated or partially written tail**: if bytes remain after the last valid
  frame (shorter than the declared length, all zeroes, or a corrupted final
  frame) and a byte-by-byte scan finds no valid frame with matching nonce,
  CRC, record layout and strictly larger serial after it, the tail belongs to
  an uncommitted transaction.  The file is truncated to the end of the last
  valid frame and opened cleanly (`*damaged == 0`).
- **Mid-file or header damage**: if a valid frame exists past corrupt bytes, or
  the two 16-byte header copies disagree, the original file is copied (never
  renamed, so `ENOSPC` leaves the original untouched and fails the open) to
  `<path>.bad-<seconds>`, keeping at most the three newest backups.  When the
  header copies disagree, any copy starting with `OLDB0001` has its nonce tried
  against the frames; if neither matches, recovery starts empty.  Recoverable
  frames are rewritten cleanly via `<path>.new` and `*damaged` is set to `1` so
  callers discard sync marks and treat queued changes as uncertain.

Applications open the same file read-only without ever writing or truncating,
stopping at the first incomplete or invalid frame with `*damaged == 0`.
`ol_db_refresh` reopens from scratch if the path's inode changed (after
compaction or repair) or continues from the previous offset on the same inode.
If the path disappears because the account directory was moved, `ol_db_refresh`
returns `ENOENT` while the already-open file descriptor stays readable.  A
reader-writer lock on each handle allows concurrent access across threads.

### JSON helper

`userland/desktop/libonline/json.[ch]` wraps `userland/desktop/mediastorage/json.[ch]`
(`mj_read` and `mj_write`) using `fmemopen` and `open_memstream` without
modifying the underlying parser:

- `ol_json_parse` skips one leading UTF-8 BOM and runs a single non-recursive
  validation pass before parsing, rejecting documents over 16 MiB, nesting
  deeper than 32, more than 200,000 values, any NUL byte, invalid UTF-8
  (overlong forms, surrogates, or code points past `U+10FFFF`), or trailing
  bytes.
- Typed getters return `NULL` or `ENOENT`/`EINVAL`/`ERANGE` on absence or type
  mismatch.  `ol_json_integer` accepts either a JSON number or a decimal digit
  string (rejecting decimals and exponents) so 64-bit service identifiers past
  `2^53` survive without floating-point loss.
- `ol_json_time` parses RFC 3339 timestamps with `Z` or a numeric offset into
  UTC seconds and nanoseconds, truncating fractional seconds past 9 digits,
  clamping leap second `:60` to `59`, and rejecting timestamps without an
  offset.
