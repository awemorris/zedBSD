# The browser's IndexedDB storage

This document is for anyone about to change the storage layer of IndexedDB in
the browser engine: what it keeps through failures and power cuts, the records
it writes and in which order, what it does when a record cannot be read, which
file does what, and how to test it. All paths are relative to
`userland/desktop/libbrowser/`. Pages cannot use IndexedDB yet: the layer
below is complete, the script bindings are not.

## What is kept

- A transaction told complete is on the disk. It is still there after the
  program ends or the power goes.
- A transaction that failed is not seen again in the same run. After a restart
  it may be seen (its record may have reached the disk), as a whole or not at
  all, and only on the version it was made on.
- A database never holds a mix of states that was never true: no half of a
  commit, no value record missing, no log of one version applied to another.
- A database whose deletion was told complete never comes back. One whose
  deletion was not told may be whole, or damaged and set aside.
- A record that cannot be read never makes the engine remove another, and the
  trouble stays within its hash: the storage keys of other hashes go on.

## Records

The records live in storage space 4 (`space-4/`). Every record starts with a
32-byte header (magic, kind, version, body length, checksum over the whole
record). A read checks length and checksum, then the kind, then the version,
so a damaged version byte reads as damage and only a record really written by
a newer browser reads as newer.

`H` is the 64-bit hash of the storage key, `K` a random mark of one catalogue
(`storage/indexed-name.h`).

| Record | Name | Holds | Written |
| --- | --- | --- | --- |
| C, catalogue | `c-<H>-<n>` | the storage key, `K`, the databases, the ones set aside | creating, deleting or setting aside a database; size and day |
| M, manifest | `b-<H>-<K>-<db>` | storage key, name, version, stores, indexes, the leaves of every tree, live value numbers, where the log starts | checkpoint, change of version |
| D, leaf | `d-<H>-<K>-<db>-<n>` | items of one tree in key order; never rewritten | checkpoint, change of version |
| L, log | `a-<H>-<K>-<db>-<n>` | the changes of commits; chained by the checksum of the one before; a large commit in parts, the last marked | commit |
| V, value | `e-<H>-<K>-<db>-<n>-<part>` | a value larger than 32 KiB, in parts of 16 MiB | the put, before the L |

The hash is in every name so that sweeping and rebuilding stay within one
hash even when no catalogue can be read. Two storage keys may share a hash, so
the owner of a record is what C and M say, never the name. Database, leaf,
log and value numbers are not used again.

## The order of writes

Each arrow below means: the next step is queued only after every write of the
step before succeeded (the backend also flushes the directory of space 4 after
each write).

- **Commit**: all V, then L (the parts one by one). The last part of the L is
  the commit.
- **Checkpoint**: freeze the memory table, write the new D, then replace M
  (the switch), then remove what only the old M and the covered log named.
- **New database, change of version**: write D, replace M (the commit point),
  and for a new database then write C. The new M starts its log chain from a
  random value, so no log made before can follow it.
- **Delete**: remove M first, then write C, then remove the rest. A delete
  never goes back; when C cannot be written the records are removed first to
  make room and C is tried again.

Removes of what a previous state named wait until a later write succeeded
(a rename not yet flushed may be undone by a power cut). When a write of L or
M fails, it is read back: if it did not happen the records after it go at once;
if it may be on the disk, they stay until a later L took the number, or the old
M is written again (no checkpoint runs while that waits).

## Reading

A read gives one of three answers: **good**; **damaged** (read, but length or
checksum wrong, confirmed by a second read); **unknown** (the read failed, a
record known to be there is answered absent, or a newer version). The rule:
remove only what a good record shows unused; keep and set aside what is
damaged and in doubt; while something is unknown, remove nothing, write
nothing and stop.

- A record that stays unreadable is read again after 2, 10 and 30 seconds, then
  treated as damaged, except that nothing is removed on its account.
- A damaged or lost catalogue is rebuilt from the manifests of its hash.
- A damaged M or a missing leaf sets the database aside: it is taken out of the
  catalogue's list, its records are kept, and the next open gets an empty one.
- A damaged L ends the log there; the commits after it are dropped.
- A damaged V makes only that value unreadable.

## Limits and eviction

The first site of a store on disk (or the first estimate) decides the limits
for the life of the store: all sites together take at most a fifth of the free
space plus what they keep, at most 4 GiB, and never less than what they keep
(then the whole limit is "held down" and no site is removed). One storage key
takes at most a quarter of that, at most 1 GiB, or what it keeps already.
What a site not read keeps is told by its catalogue (the ledger). A write past
a limit is refused; a store in memory only has 64 MiB per site.

A database set aside stays 30 days (by the day its catalogue says), then its
records are removed after a later write; this happens when the limits are
decided and when a site is read. A clock that says today is 366 days or more
after the last day any site was used is not believed, and nothing is removed
for its age in that run.

`wb_idb_store_make_room` frees room, in this order, and stops when enough is
free:

1. On a full disk (asked with `UINT64_MAX`) first all that no count holds: set
   aside databases of unknown bytes, and the records of a `K` no catalogue
   lists with a manifest that reads damaged and none that cannot be read.
2. Set aside databases of known bytes, the oldest first.
3. Sites, the one used longest ago first, when the caller asks for it and the
   limit is not held down. Sites with no database open leave memory first; the
   caller's site is never taken. A site goes only when every catalogue of its
   hash reads right and one of them is of its key.

Only these four paths remove what a site kept: one set aside database, a whole
site, an ownerless `K`, the 30 days. Their order keeps every cut safe:

- A database set aside: its manifest first, then the rest. Its pair stays in
  the catalogue until a read of the site finds no record of it.
- A site: its catalogue is first written with no database and nothing set
  aside (the switch; when that write fails it is read back, and nothing is
  removed unless the new record is surely there). Then the manifests, then
  the rest. The empty catalogue stays, so that a rebuild cannot bring back half
  of the site. A cut leaves the whole site or an empty one.

A removed site is told with a note (`WB_IDB_NOTE_EVICTED`). A pointer to a
site stays good while the site holds a database, and otherwise until the next
call into the store.

## Files

| File | Does |
| --- | --- |
| `storage/indexed-key.c`, `indexed-value.c` | the bytes of keys and values |
| `storage/indexed-disk.c`, `indexed-bytes.c`, `indexed-name.c` | record header, leaf and value records, names |
| `storage/indexed-catalogue.c`, `indexed-manifest.c`, `indexed-log.c` | the bytes of C, M and L |
| `storage/indexed-io.c` | the batches to the storage queue, the table of names, the removes that wait, the reads |
| `storage/indexed-table.c`, `indexed-back.c`, `indexed-tree.c` | memory tables, index keys of a record, trees read over leaves |
| `storage/indexed-transaction.c`, `indexed-commit.c` | transactions and commits |
| `storage/indexed-database.c`, `indexed-checkpoint.c`, `indexed-upgrade.c` | opening, checkpoints, changes of version |
| `storage/indexed-site.c`, `indexed-repair.c` | storage keys and their catalogues, sweep and rebuild, making room |
| `storage/indexed-room.c`, `indexed-ledger.c` | the limits and the counts against them; what the sites not read keep, and the 30 days |
| `storage/indexed-message.c`, `indexed-engine.c` | requests and answers, and the engine's thread that takes them |
| `storage/indexed-door.c` | the order of the opens and deletes of each database; opening at its version, closing, deleting and listing databases |
| `storage/indexed-door-change.c` | the wait of a change of version or a delete for the connections, and the change of version of an open |
| `storage/indexed-session.c`, `indexed-request.c`, `indexed-read.c` | the transactions of the connections and their requests |

## The engine's doors

The engine's thread keeps one door for each database that is being opened,
deleted or used: a name of a storage key, in the disk's store or in the
memory clients' store (the two never share a door). The opens and deletes of
a door are carried out first come first, one at a time, so two windows that
delete and open the same name never race. A connection keeps one use of its
database until it is closed and has no transaction. A door is freed at the end
of a round once it holds no request, connection or transaction.

A database found damaged (by a request, a commit or a checkpoint) is forced
shut: its transactions not asked to commit are aborted, it is set aside, and
each connection is closed once its last transaction has ended and then told
`CLOSED`. The next open gets an empty database; the records stay. A put
refused for the limit of all sites together is done once more after room was
made, which may remove whole sites not open; a commit that finds the disk full
ends as quota exceeded, and the first time in a run of the engine all that no
page can see is removed, so that later transactions can go through. A closing
engine does neither. What the store tells of (a database set aside, a storage
key removed) is a `NOTE` answer to the window whose request is carried out,
otherwise to one of the storage key it names; a window of another storage key
is told neither that key nor the database's name, so that no page learns of
another site. The program's own note gets both.

One process writes a storage directory: the files backend takes a lock on it
(`storage/files.c`, the file `lock` beside the records' directories), so a
second browser on the same directory keeps nothing on the disk.

An open at a higher version, or a delete, of a database that has connections
waits at the head of its door. The connections that are not closing are told
(`VERSION_CHANGE`) and each answers (`TOLD`, or closes); if one is still open
then, the request that waits is told once that it is blocked (`BLOCKED`); it
goes on when the last connection has closed and its transactions have ended.
The change of version is one transaction of the new connection over every
store, which reads the shape it is changing; no other transaction of the
database starts while it runs. A database made for it is listed (C is written)
before its end is told, so a change told complete is there. A change that
fails or is aborted leaves the earlier version, or no database, and the open
ends as aborted with its connection closed. A request whose client leaves
gives the door to the next.

`databases()` does not wait at a door: it copies the names of the storage
key's catalogue and reads the version of one database a round, so that a page
with many databases does not hold up the others. A database that cannot be
read now is left out.

## Testing

Each layer has a host test, `tests/browser-indexed-*-host-test.sh`, over the
crash store (`tests/browser-storage-crash.[ch]`), an in-memory backend that
fails, places-and-fails and cuts the power, keeping any part of the changes no
flush covered.

`tests/browser-indexed-power-host-test.sh [SCRIPTS] [FIRST_SEED]` tries the
whole engine: random scripts over three storage keys (two with the same hash)
cut at every write and remove, with failures, restarts and two more cuts; the
named orders that are easy to get wrong; records made damaged, unreadable,
newer or absent; and 100,000 operations compared with a simple table. A
violation prints the operations, the records and a `--replay` line that runs
it again with every change.

When a rule above is changed or added, remove it in a copy of the source and
check that a test fails; a rule no test misses is not tested yet.
