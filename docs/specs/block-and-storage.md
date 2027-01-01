# Block administration and storage commands

Status: specification

This document covers how a privileged program takes exclusive ownership of a
disk or partition, the machine-readable output of the storage commands, the
formatters, and the no-replace publication of files. The kernel interface is
[`<uapi/block.h>`](../../include/uapi/block.h); the programs are
[`diskpart`](../../userland/base/diskpart), [`blkid`](../../userland/base/blkid),
[`mkfs`](../../userland/base/mkfs), [`mkswap`](../../userland/base/mkswap),
`df`, `stat`, `sync` and `mv`.

## 1. Exclusive block administration

Three ioctls operate on a block device:

| Request | Meaning |
| --- | --- |
| `BLKGETINFO` | Returns `struct kern_block_info`: `version`, `struct_size`, the live registration number (`device`), `parent_device`, `flags`, `sector_size`, `sector_count`, `parent_offset`, `name` and reserved words. |
| `BLKRESERVE` | Takes an exclusive reservation of a whole physical disk or a direct partition. The argument is the record `BLKGETINFO` returned. Superuser only. |
| `BLKREREADPART` | The reservation's owner replaces the partition devices from the on-disk table. Whole-disk owners only. |

Flags: `KERN_BLOCK_READ_ONLY` (1), `KERN_BLOCK_REMOVABLE` (2),
`KERN_BLOCK_PARTITION` (4), `KERN_BLOCK_FILE_BACKED` (8). Sector and parent
offsets count logical sectors. The registration number identifies a live
registration. It is not an on-disk GUID and must not be saved as a boot
selector. A caller sets `version` and `struct_size` and zeroes the reserved
words.

### Reservation

To administer a disk destructively, open the physical disk `O_RDWR`, read and
review its `BLKGETINFO` record, then pass that exact record to `BLKRESERVE`.
The kernel refuses a stale identity or geometry, read-only media, file-backed
loops, competing opens, mounted children (read-only and private mounts
included), backing claims, in-flight I/O, cache users and referenced
children. The admitted disk stays the same object if the hardware goes away;
later I/O fails rather than switching to a newly registered disk.

- The reservation belongs to the open file description. `dup` and `fork`
  share it. It is released by the final close, including process exit. There
  is no force mode and no explicit unlock. A second reservation on the same
  description returns `EBUSY`.
- A failed reservation may drop clean cache copies; it never initializes or
  formats media. Dirty or busy cache lines make acquisition fail.
- While reserved, new opens and any foreign cache or physical I/O overlapping
  the range are excluded. The owner's reads are direct I/O; its writes first
  invalidate overlapping cache lines and then go through an explicit claim.
- A partition reservation compares physical sector ranges. A parent whole
  disk and overlapping aliases are excluded, non-overlapping siblings stay
  usable, and two disjoint partitions may be reserved separately. Nested
  partitions and file-backed disks are unsupported. `BLKREREADPART` on a
  partition returns `EINVAL`.
- A disk publishes at most 16 partitions. A GPT with more publishes the first
  16 used entries of its table, and the kernel log says how many there are;
  the others have no device, and `diskpart show` still lists them all.
- After writing a table, the owner checks every returned byte count, calls
  `fsync`, then `BLKREREADPART` on the same description. The reservation
  survives the reload. A reload error does not restore the old metadata, and
  the API gives no crash atomicity or rollback: a writer reports partial
  state after any attempted write.

## 2. diskpart

Every mutating command shows the target, its registration and the proposed
table while holding one reservation, and then requires an exact phrase typed
on input. A wrong phrase or end of file cancels before any metadata is
written. There is no force option and no machine-mode mutation. An installer
may send the phrase only after its own explicit confirmation, using the
registration it reviewed, so that a changed device is not accepted silently.

```text
diskpart init DISK DISKUUID [START COUNT TYPE PARTUUID NAME]...
diskpart add DISK SLOT START COUNT TYPE [PARTUUID [NAME]]
diskpart delete DISK SLOT
diskpart batch DISK OPERATION...
diskpart repair DISK [from primary|backup]
diskpart --machine list
diskpart --machine show DISK
```

**init.** Replaces a whole physical disk's table with GPT, with zero to
sixteen partitions numbered in argument order. START and COUNT are decimal
logical sectors, TYPE and PARTUUID are GUIDs, DISKUUID is a non-zero GPT disk
GUID, NAME is one argument. Bounds, overlaps and names are checked before the
prompt, which wants `ERASE NAME:REGISTRATION`. Both GPT copies and the
protective MBR are written, flushed and read back, and the partition devices
are reloaded. Data sectors are not wiped and no filesystem is made.

**add and delete.** Change one entry of an existing GPT or primary MBR. SLOT
counts from one. A GPT TYPE is a GUID, an MBR TYPE a hexadecimal primary type.
No entry is moved or resized and data sectors are not wiped.

**batch.** Applies up to 32 operations to a GPT in memory, in order, and writes
once after one confirmation:

| Operation | Effect |
| --- | --- |
| `add SLOT START COUNT TYPE PARTUUID NAME` | a new entry in an unused slot |
| `delete SLOT` | the entry is cleared |
| `delete-exact SLOT START COUNT PARTUUID` | the entry of SLOT is cleared only when its first sector, size and PARTUUID (in either case) are these; otherwise, or for an unused slot, the operation is refused |
| `set SLOT TYPE PARTUUID NAME ATTRIBUTES` | replaces type, PARTUUID, name and attribute bits (decimal); the range is kept |

All numbers and GUIDs are checked before the disk is opened. A refused
operation is reported by position (`batch operation N refused`) and nothing is
written. The result has at most 16 active entries; entries not named are kept
byte for byte. A batch on an MBR disk fails with `EOPNOTSUPP`.

Just before the write a batch reserves the disk (`BLKRESERVE`) and keeps it
until it closes it, after the reload: a partition that is open or mounted
refuses the reservation, and none is opened or mounted while the table is
written. A disk that cannot be reserved (`EOPNOTSUPP`, a file-backed one) is
written without it; any other refusal writes nothing. A reload refused with
`EBUSY` is tried again for under 3 seconds (nothing is written again) before
the exit status 3.

GPT edits need 128-byte entries, a 92-byte header, the backup header at the
last LBA, consistent copies, no hybrid MBR and at most 16 active entries,
otherwise `EOPNOTSUPP`. Logical sectors of 512 and 4096 bytes are supported.
The confirmation phrase of `add`, `delete` and `batch` is
`WRITE NAME:REGISTRATION`. A mounted partition of the disk blocks the reload:
`delete` and `batch` check this before writing, `add` may write and then
report it.

**repair.** Looks at the two copies of a GPT, the primary at sector 1 and the
backup at the last sector, each on its own and never where a header says.
Without `from` the disk is opened for reading only: nothing is written or
reserved, and a disk in use can be looked at. It prints each copy's state
(`valid`, `damaged header`, `damaged entries`, `invalid entries`, `cannot be
read`), the disk GUID and partitions of a valid one, and, for two valid copies
that differ, the slots that differ. `from primary` or `from backup` names the
copy that is **kept**; `from` is required even when only one copy is valid.
With it the disk is reserved before it is read and until it is closed (a disk
that cannot be reserved, in use, file-backed or read-only, is not written),
the sectors to be written are shown, and the phrase `WRITE NAME:REGISTRATION`
is required. Then the other copy is written, its entries before its header,
flushed and read back, the whole table is loaded again, and the kernel
rereads it. The kept copy, the protective MBR and partition data are never
written, so a power loss at any point leaves the kept copy valid and the
repair can be run again.

| Refused | errno |
| --- | --- |
| not a GPT disk (no `0xEE` record) | `EOPNOTSUPP` |
| a damaged protective MBR (no signature, a malformed or doubled `0xEE` record) | `EINVAL` |
| a hybrid protective MBR, or one that does not say the disk's size (the largest value is taken) | `EOPNOTSUPP` |
| a copy made for a disk of another size: a valid one that names another place for the other copy, or a header with a good signature and checksum naming sectors past the disk's end | `EOPNOTSUPP` |
| a header that is not 92 bytes, entries that are not 128 bytes, an array that is not a whole number of sectors or would not fit in the other copy's place | `EOPNOTSUPP` |
| an entry array that is not at sector 2 (primary) or just below the last sector (backup): boot code may sit there | `EOPNOTSUPP` |
| a copy that cannot be read | `EIO` |
| no valid copy | `EINVAL` |
| `from` naming a copy that is not valid | `EINVAL` |
| a disk in use, file-backed or read-only, with `from` | the reservation's errno |

Its exit status is 0 when the copies agree or the repair is done, 1 for a
refusal or a failure, 2 for a wrong command line, 3 when the copy was written
and verified but the kernel did not reread the table, and 4 when a repairable
difference was found and nothing was written.

**Exit status.** 0: every step, including closing, succeeded. 1: refusal or
operation failure. 2: invalid syntax. 3: the table was written and verified but
the kernel did not reload it (the new entries need a restart). An error after
writing can leave changed metadata; neither `init` nor a rollback is crash
atomic.

**GPT types.** `diskpart show` names the partition types it knows, including
`zedBSD-unassigned` (`7EF6A3E2-F243-445D-B77A-C37CA9605418`,
[`<uapi/gpt-type.h>`](../../include/uapi/gpt-type.h)): a partition made for
zedBSD that is not yet a root or swap. The installer makes none of these: it
creates its ESP, swap partition and root with their own types.
The UFS and swap types are listed in
[UFS and swap partitions](ufs-and-swap-partitions.md).

## 3. Machine-readable output

### diskpart --machine

Records are lines of tab-separated fields. The mode is read-only; combined
with an editing or reload verb it is rejected. `list` prints one `device`
record per whole device and partition (the human `list` shows whole disks
only):

```text
device  NAME  REGISTRATION  PARENT  FLAGS  SECTOR_SIZE  SECTOR_COUNT  PARENT_OFFSET
```

REGISTRATION and PARENT are live kernel numbers, not persistent identities.
Counts and offsets are logical sectors; FLAGS are the `BLKGETINFO` values.

`show DISK` reads the on-disk table and prints:

```text
device ...
table      FORMAT  RESTRICTIONS  ACTIVE_COUNT
range      BYTE_OFFSET  BYTE_LENGTH
partition  SLOT  START  COUNT  TYPE  UUID  ATTRIBUTES
```

FORMAT is `gpt` or `mbr`; RESTRICTIONS are the table parser's degraded and
unsupported bits. `range` records cover the whole logical sector holding the
MBR and, for each available GPT copy, its header sector and padded entry
array, so a caller can hash the real metadata, names and GUIDs included.
`partition` records carry fixed numeric and GUID fields and omit the label. A
caller must compare the on-disk table with the live registrations itself.

### blkid

`blkid -o export [-s TAG]... [--] DEVICE...` prints `KEY=value` lines for
TYPE, UUID, PARTUUID, LABEL and PARTLABEL (all of those available when no `-s`
is given). Each device begins with `DEVNAME` and ends with an empty line.
Values escape whitespace, control and non-ASCII bytes, backslash, equals and
double quote as `\xhh`. `-o full` is the human format. Exit 2: no requested
identity, an unsupported query or a usage error; 1: I/O failure; 0: success.
Results of several devices are ORed (so 3 is possible). `TYPE=vfat` does not
distinguish FAT16 from FAT32. When a partition's contents cannot be
identified, blkid says so on standard error and still prints its PARTUUID and
PARTLABEL.

#### BLKGETIDENTITY

blkid reads `struct block_identity` from
[`<uapi/blkid.h>`](../../include/uapi/blkid.h) with the `BLKGETIDENTITY`
ioctl on the device. `flags` says which fields are present:

| Flag | Field | Source |
| --- | --- | --- |
| `KERN_BLKID_TYPE` (0x01) | `type` | filesystem or swap header |
| `KERN_BLKID_UUID` (0x02) | `uuid` | filesystem or swap header |
| `KERN_BLKID_LABEL` (0x04) | `label` | filesystem or swap header |
| `KERN_BLKID_PARTUUID` (0x08) | `partuuid` | partition table |
| `KERN_BLKID_PARTLABEL` (0x10) | `partlabel` | partition table |
| `KERN_BLKID_CONTENT_ERROR` (0x20) | none | the contents could not be identified |

The partition table's fields do not depend on the contents. When the
contents cannot be identified (a damaged or partly overwritten filesystem or
swap header, for example a FAT that claims more sectors than the partition
has, or both a filesystem and a swap header), the ioctl still succeeds with
the table's fields and `KERN_BLKID_CONTENT_ERROR`, and without TYPE, UUID and
LABEL. A device without table fields fails with the probe's error instead
(`EINVAL`, `EEXIST`); one with neither fails with `ENOENT`. A failure to read
the device (`EIO`) is reported as it is. A caller that needs the contents
checks `KERN_BLKID_TYPE`, never that the ioctl succeeded.

The kernel caches the identity and reads the headers again after any write
to the physical device, through any of its partitions, the whole disk, the
buffer cache or a mounted filesystem, so blkid shows a new `mkfs` or `mkswap`
in the same boot. A file-backed loop disk keeps the identity it had when it
was attached.

### stat, df

`stat -c FORMAT [--] FILE...` uses `lstat` and supports `%d` device, `%i`
inode, `%f` full mode in hexadecimal, `%s` size, `%a` octal permissions, `%u`,
`%g`, `%n` and `%%`; an unknown field or a trailing `%` is rejected before
any output. `%d:%i:%f:%s:%a:%u:%g` gives an identity record.

`df [-kP] [--] [FILE...]` prints a header and one row per operand (`/` when
there is none). `-k` selects 1024-byte units instead of 512 and `-P` the
portable single-line layout. Columns: the operand, total, used and available
units, the capacity percentage (`ceil(100 * used / (used + available))`, 0
for an empty denominator) and the operand. The first and last columns are the
paths given, not resolved mounts. An error on one operand does not stop the
others but makes the exit status non-zero; usage errors return 2 and
observation or output errors 1. A successful `df` reserves nothing: a later
allocation may still fail.

All of these only observe. Their output is not a held descriptor or a claim
across the whole sequence. Which disks the running system started from is in
[kernel boot parameters](kernel-boot-parameters.md#10-retained-boot-source-identity).

## 4. Formatters

`mkfs` and `mkswap` format an existing regular file or an explicit block
device. Neither partitions a disk or activates a filesystem or swap. The
maintained filesystem name is `ufs` (one 64-bit implementation); `ufs1` and
`ufs2` are rejected.

### Regular files

```sh
mkfs -t ufs [--profile=journal-snapshot] [--journal-size=MIB] FILE
mkswap FILE
```

The command takes the kernel's exclusive file-format reservation, checks the
identity and size, writes deterministic metadata, flushes, reopens and verifies
before it reports success (`initialized`). A mounted or otherwise claimed file
cannot be formatted. Unused UFS data and swap slots are not erased, so start
from a zero-filled file when an exactly pristine image is required.

- UFS image size: fragment-aligned, 4,194,304 to 2,147,482,624 bytes. The
  `journal-snapshot` profile reserves its records inside that size.
  `--journal-size=` takes whole MiB from 0 to 1024.
- Swap: `ZEDSWAP2`, 4096-byte aligned, at least two pages, at most `INT32_MAX`
  bytes; the header occupies the first page.
- Exit 0 on success, 1 on an object, I/O or content error, 2 on unsupported
  arguments. A name starting with `-` is written `./-name`.

**Read-only verification.**

```sh
mkfs -t ufs [--profile=journal-snapshot] --verify-pristine FILE
mkswap --verify-pristine FILE
```

Checks that the file holds exactly the initial bytes, including all unused
data and trailing bytes (swap: the canonical header and every unused slot
byte). It is not a consistency check and does not accept a healthy but used
filesystem. The file is opened without following a final symbolic link;
special files and multiply linked files are rejected; identity and size are
checked before and after reading. Nothing is written, reserved or flushed.
It prints `pristine`. It is not a lock against a concurrent writer, so a
caller must revalidate at the moment it publishes.

### Block devices

The [installer](installer.md) uses these destructive modes on the partitions
it has just created:

```sh
mkfs -t fat32 DEVICE
mkfs -t ufs --profile=native DEVICE
mkswap /dev/PARTITION
```

`DEVICE` is a canonical block device name, optionally with `/dev/`; `mkswap`
needs a direct partition and the `/dev/` prefix. The command gets the
geometry and exclusive administration ownership, shows the identity and size,
and requires `FORMAT NAME:REGISTRATION`. It writes and verifies the
filesystem metadata (swap: the header page, read back through the kernel's
parser). A failure after the start may leave a partly formatted volume; this
is not secure erasure, and no root tree or loader is installed. Logical sectors
of 512 or 4096 bytes are accepted (others return `EOPNOTSUPP`); native UFS
then uses 4 KiB fragments on a 4096-byte device. The FAT32 volume serial comes
from the kernel's random source and is never zero, because the loader and
the kernel find the boot volume by it (`boot0=UUID=`). A swap partition is a
multiple of 4096 bytes, at least two pages, with a slot count that fits in 32
bits; only the header page is written.

Capacity queries open no device:

```sh
mkfs -t fat32 [--sector-size=512|4096] --check-size BYTES
mkfs -t ufs --profile=native [--sector-size=512|4096] --check-size BYTES
```

Each prints one tab-separated record: `format`, the version (1), the profile
(`fat32` or `ufs-native`), the sector size, the requested bytes, the
allocatable bytes, the free inodes (0 for FAT) and the allocation unit. BYTES
must be a whole number of sectors; the default sector size is 512.
`--verify-pristine` does not check an installed native filesystem.

## 5. No-replace publication

A staging file is published without replacing an existing name:

```sh
sync -- /destination/stage
mv -T --update=none-fail -- /destination/stage /destination/final
sync -- /destination
```

The steps run in order. `mv -T` treats the destination as an exact path, even
if a directory occupies it. `--update=none-fail` refuses an existing object
with a non-zero status; `mv -n` also keeps the object but reports success, so
it cannot tell the caller whether the file was published. The check happens
inside the filesystem's namespace transaction, not as a lookup followed by a
rename. FAT also refuses a case alias of an existing name. Different mounts
return `EXDEV`; this `mv` does not copy and delete.

A successful rename changes the visible namespace. If the final directory
`sync` then fails, the file is already published and its durability is
unconfirmed; do not delete it as if it were unpublished. The commands do not
freeze the source across separate processes, so the caller must own its
staging directory.

**Interfaces.** `renameat2(olddirfd, oldpath, newdirfd, newpath, flags)` is
system call 163 ([`<uapi/rename.h>`](../../include/uapi/rename.h)). Flags 0
behave as `renameat`; `RENAME_NOREPLACE` (1) fails with `EEXIST` if the
destination exists, also when it is the same inode under another name; other
bits fail with `EINVAL`. It follows the Linux `renameat2` interface and is not
a POSIX requirement. `sync [--] [file...]` is in `/bin`: with operands it
opens each file or directory, calls `fsync` and keeps open, `fsync` and close
errors (FAT directory `fsync` drains pending metadata and the disk barrier);
with none it calls the synchronous mount flush and reports errors through
`errno`. No other `sync` option exists.

## 6. USB storage: when a disk can be written

The driver decides once, before it publishes a USB disk, how a write of that
disk is made permanent. A disk for which it finds no way is published
read-only, so that `fsync` never reports as kept what may be lost. The first
of these that holds is used, and the log names it (`flush=`).

| `flush=` | The device | A flush |
|---|---|---|
| `write-through` | Reports its write cache as off | Does nothing: a write is permanent when it completes |
| `sync-cache` | Accepts SYNCHRONIZE CACHE | Sends that command |
| `write-through` | Refuses SYNCHRONIZE CACHE as an invalid command, and a cache it reports is off | Does nothing |
| `fua` | Refuses the command, and reports a cache with forced unit access | Every write carries the FUA bit |
| `assumed-write-through` | Refuses the command, and tells nothing of a write cache | Does nothing: the device is taken to have no cache |
| `unsafe/unknown` | Anything else, as a cache that is on with no way to flush it | The disk is read-only |

`assumed-write-through` is for inexpensive memory sticks, which have neither a
caching page nor the command. What it gives up: a stick that keeps a volatile
cache and does not say so can lose its last writes at a power cut or when it
is pulled out, and `fsync` and `umount` cannot tell. Linux treats such a device
the same way. A device that answers either question never takes this path.

The write protection comes from the header of the same mode reply. A device
that refuses the caching page alone is asked once for all pages, so that a
protected medium is still published read-only.
