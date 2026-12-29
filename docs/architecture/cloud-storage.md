# Cloud storage synchronization

## Scope

`cloudsync` synchronizes external cloud storage accounts (such as OneDrive and
Google Drive) and presents each account as a local directory under the user's
home directory through userfs.  The pure building blocks under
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
- **Pending changes (`q/`)**: `struct cl_edit` patches (`CL_MAKE`,
  `CL_CONTENT`, `CL_MOVE`, `CL_REMOVE`) with up to `CL_SENT_MAX` (8) uncertain
  prior upload attempts.

## Where the bytes are

File contents reside in sibling directories by role: `cache/<number>` for
clean copies of remote files, `edit/<number>` for modified or newly created
local contents, and `payload/<uuid>` hard links queued for upload.

## Writing a file

Edits move the backing file from `cache/` to `edit/` after recording `k/w/`,
compute QuickXorHash and SHA-256 in a single read pass on close, and keep the
write record until the upload queue entry and updated copy record are committed.

## The tree a user sees

The visible hierarchy overlays pending `q/` edits and active `k/w/` writes on
top of `i/` metadata.  `names.[ch]` validates service naming restrictions
(`CL_NAMES_ANY`, `CL_NAMES_ONEDRIVE`), suggests acceptable uploads, sanitizes
control characters and broken UTF-8 for local presentation, appends FNV-1a
64-bit `cl_id_mark` tags when truncating overlong names or disambiguating
collisions, appends `.url` to non-file link items, and formats sibling recovery
and conflict names (`cl_name_beside`) while preserving extensions under 17 bytes
and cutting only on UTF-8 character boundaries.

## Sending changes

Queued operations are structured so retries are idempotent.  `cl_quickxor`
implements the 160-bit QuickXorHash algorithm; because 160-byte strides fold
onto identical bit positions, `cl_quickxor` is used strictly as proof of
inequality, and local byte-equality checks always use SHA-256.

## Conflicts

When the remote version no longer matches the edit's base or any recorded
`cl_sent` attempt, local edits are preserved alongside the remote file under a
disambiguated sibling name.

## Fetching

Downloads track present 64 KiB units in `cl_ranges`, querying gaps with
`cl_ranges_missing` and verifying the full-file hash before marking `whole`.

## What each service is like

- **OneDrive (`CL_NAMES_ONEDRIVE`)**: disallows `" * : < > ? / \ |`, control
  characters, leading or trailing spaces, `_vti_` substrings, `~$` prefixes,
  `.lock`, `desktop.ini`, and Windows device names (`CON`, `PRN`, `AUX`, `NUL`,
  `COM0`-`COM9`, `LPT0`-`LPT9`, with or without extensions).
- **Google Drive (`CL_NAMES_ANY`)**: accepts arbitrary UTF-8 names other than
  empty, `.`, `..`, `/`, or names exceeding 255 bytes.

## What can be lost

QuickXorHash collisions between different contents of the same size and timestamp
cannot be detected from the hash alone; local comparisons therefore rely on
SHA-256 whenever full contents are present.

## The daemon's commands

Control commands expose sync status, marks, mounts, trash, rename, local move,
download, free, retry, and discard operations over the daemon's command channel.

## Tests

- `tests/cloud-parts-host-test.{c,sh}` and
  `tests/cloud-parts-host-test-mutations.sh`: test QuickXorHash vectors, chunk
  splitting, slow-reference equivalence, and same-QuickXorHash/different-SHA-256
  twin pairs; filename validation, suggestion, UTF-8 sanitization, and random
  fuzzing; range-set modeling, 256-run capping, and invalid JSON rejection; and
  item/copy/write/edit serialization, validation limits, and truncation safety.
