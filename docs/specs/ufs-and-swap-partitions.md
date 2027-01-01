# UFS and swap partitions

Status: specification

This document describes how zedBSD's two storage partitions, the UFS file
system and the swap area, look on a disk: what is in them, how the system
finds them, which GPT partition type GUID labels them, how to make them, and
how to keep Windows from claiming them when both systems share a disk.

The short version:

- A **UFS partition** holds a zedBSD file system (usually the root). A **swap
  partition** holds a zedBSD swap area (`ZEDSWAP2`).
- The system finds them by the selectors in its configuration (`PARTUUID=`,
  `PARTLABEL=` or a device path). It does not look at the GPT partition type
  to find them, so the type is a label for people and other systems.
- The label is still worth setting, because other systems read it. The values
  are the ones FreeBSD uses:

| Partition | GPT partition type GUID |
| --- | --- |
| zedBSD UFS | `516E7CB6-6ECF-11D6-8FF8-00022D09712B` |
| zedBSD swap | `516E7CB5-6ECF-11D6-8FF8-00022D09712B` |

The values are defined in [`<uapi/gpt-type.h>`](../../include/uapi/gpt-type.h),
which is authoritative. The commands are specified in
[block administration and storage](block-and-storage.md), the boot
parameters in [kernel boot parameters](kernel-boot-parameters.md), and the
installer's layout in [installer](installer.md).

## 1. The two partitions

**UFS partition.** A partition formatted with `mkfs -t ufs --profile=native`.
The file system is the maintained 64-bit UFS in native (little-endian) byte
order, with its superblock 65536 bytes from the start of the partition and the
UFS magic number `0x19540119` in it. `blkid` reports its `TYPE` as `ufs`. The
UEFI loader reads the kernel from such a partition when `kernel=` starts with
`rootpart:` ([boot parameters, section 9](kernel-boot-parameters.md#9-loader-configuration-and-handoff)).
Formatting makes an empty file system; it installs no files.

**Relation to the UFS of other BSD systems.** zedBSD's UFS is its own file
system of the 4BSD family. It keeps the 4BSD structure (cylinder groups,
inodes, blocks and fragments), and its 64-bit layout follows UFS2: the
superblock place and magic number above, and 256-byte inodes. On that base it
adds zedBSD's own parts: the redo journals (the tail journal after the end of
the file system and the batched journal file `.ufs-journal`, see
[ufs(4)](../../userland/base/man/man4/ufs.4)), the snapshot, and its own rules
for details such as where a symbolic link is kept. It is not compatible with
the UFS or FFS of FreeBSD, NetBSD or OpenBSD, and compatibility with them is
not a goal: although the magic number is the same, nothing here says that
those systems can mount or check a zedBSD volume, or that zedBSD can use one
of theirs. `fsck` and `mkfs` are specified only for zedBSD's own volumes.

**Swap partition.** A partition initialised by `mkswap`. The first 4096-byte
page is the header, which begins with the eight bytes `ZEDSWAP2`; the page
slots start at the second page. The kernel also recognises the older
`ZEDSWAP1` header but `mkswap` writes only `ZEDSWAP2`. `blkid` reports the
`TYPE` as `swap`. The partition size is a multiple of 4096 bytes, at least two
pages, with a slot count that fits in 32 bits. The header is zedBSD's own:
the GPT type value is shared with FreeBSD, but the contents are not a Linux
swap header, and nothing here says another system can use the partition.

The GPT type GUID says nothing about the contents. A partition can carry the
UFS type and be empty, or carry another type and hold UFS.

## 2. How the system finds them

The configuration names a partition by one of these selectors
([boot parameters, section 2](kernel-boot-parameters.md#2-block-device-selectors)):

| Selector | Matches |
| --- | --- |
| `PARTUUID=...` | the partition's unique GUID in its GPT entry |
| `PARTLABEL=...` | the partition's name in its GPT entry |
| `UUID=...`, `LABEL=...` | the identity and label stored in the file system or swap header |
| `/dev/sda2`, `sda2` | the kernel's device name, which follows the order in which disks are found |

A selector that matches nothing, or more than one device, stops the boot.
Prefer `PARTUUID=`: it is fixed when the partition is created and does not
follow enumeration order. Write the root and swap in `zedbsd.cfg` on the boot
FAT file system:

```text
rootpart=PARTUUID=0F3C2B6A-7D51-4E0B-9A47-2C1D5E8F6A90
swap0=PARTUUID=5B2E7A41-93C6-4D08-B1F2-6E0A4C8D3F17
```

A `swapN=` value without one of the selector prefixes (`/dev/`, `UUID=`,
`LABEL=`, `PARTUUID=`, `PARTLABEL=`) is a file on the configuration FAT, so a
swap partition always needs a prefix. `kernel=rootpart:` needs the
`rootpart=PARTUUID=` form. A swap source must carry a swap header at offset 0
(see [boot parameters, section 5](kernel-boot-parameters.md#5-swap-sources)),
which is a check of the contents, not of the type.

**The partition type is not required.** The kernel's GPT scanner reads each
entry's type only to recognise an EFI system partition, and the UEFI loader
finds the partition by the PARTUUID in the firmware's device path. Neither
the kernel's table scan nor the loader looks for the UFS or swap type. The
installer makes its own partitions with these types and never takes an existing
partition as a root or swap area. The UFS and swap types are written by
zedBSD's tools so that other systems and tools recognise the partition, and
`diskpart show` and the installer display them.

## 3. GPT partition types

The text form below is the canonical upper-case form of the UEFI
specification; zedBSD's tools compare GUIDs without regard to case.
`diskpart show` prints the name in the last column as `kind=`.

| Purpose | GPT partition type GUID | `diskpart` name |
| --- | --- | --- |
| zedBSD UFS file system | `516E7CB6-6ECF-11D6-8FF8-00022D09712B` | `zedBSD-UFS` |
| zedBSD swap | `516E7CB5-6ECF-11D6-8FF8-00022D09712B` | `zedBSD-swap` |
| zedBSD partition not yet given a use | `7EF6A3E2-F243-445D-B77A-C37CA9605418` | `zedBSD-unassigned` |
| EFI system partition | `C12A7328-F81F-11D2-BA4B-00A0C93EC93B` | `EFI-System` |
| Microsoft basic data | `EBD0A0A2-B9E5-4433-87C0-68B6B72699C7` | `Microsoft-Basic-Data` |
| Microsoft reserved | `E3C9E316-0B5C-4DB8-817D-F92DF00215AE` | `Microsoft-Reserved` |
| Windows recovery | `DE94BBA4-06D1-4D40-A16A-BFD50179D6AC` | `Windows-Recovery` |
| Linux file system | `0FC63DAF-8483-4772-8E79-3D69D8477DE4` | `Linux-filesystem` |
| Linux swap | `0657FD6D-A4AB-43C4-84E5-0933C84B4F4F` | `Linux-swap` |
| FreeBSD boot | `83BD6B9D-7F41-11DC-BE0B-001560B84F0F` | `FreeBSD-boot` |
| Apple APFS | `7C3457EF-0000-11AA-AA11-00306543ECAC` | `Apple-APFS` |

Any other GUID is printed as `-`. The unassigned type marks a partition made
for zedBSD and given no use. The installer does not make such partitions (see
[installer](installer.md)); no other system claims that value, so such a
partition holds nothing another system would miss. A GPT stores the first
three fields of a GUID in little-endian order, so the bytes on disk differ from
the text; the tools take care of that.

## 4. Making the partitions on zedBSD

Both formatters take a whole partition device, show what they are about to
destroy, and ask for an exact phrase typed on input. There is no force option.
Neither command creates the partition or sets its GPT type: make the partition
and its type first with `diskpart` (section 6). The
[installer](installer.md) makes and formats its own partitions.

**UFS.**

```sh
mkfs -t ufs --profile=native sda2
```

The command prints the target, its registration number and size, and a
warning, then waits for the phrase:

```text
Type FORMAT sda2:7 to continue:
```

`FORMAT`, a space, the device name, a colon and the registration number
printed on the `Target` line (the number here is an example). Any other input,
or end of file, cancels without writing. The device name may also be written
`/dev/sda2`. On success it prints that the file system was initialized and
verified. `mkfs -t ufs --profile=native --check-size BYTES` reports, without
opening a device, whether a partition of that many bytes can hold the file
system and how many inodes and bytes it would have.

**Swap.**

```sh
mkswap /dev/sda3
```

The prompt and phrase work the same way (`FORMAT sda3:8` in this example);
`mkswap` needs a direct partition and the `/dev/` prefix. It writes only the
header page, reads it back through the kernel's parser, and prints
`ZEDSWAP2 initialized and verified` with the slot count.

Afterwards, add the `PARTUUID` of each partition (see `blkid -o export` or
`diskpart show`) to `zedbsd.cfg` as in section 2. A failure after writing has
started can leave a partly formatted partition, and a format is not a secure
erase. Both commands also format regular files, which is a separate form
described in [block and storage](block-and-storage.md#4-formatters).

## 5. Sharing a disk with Windows

Windows treats a GPT partition of type Microsoft basic data as one of its
volumes. If a zedBSD partition carries that type, Windows sees a volume whose
file system it does not know: it may show it as an unformatted drive and offer
to format it, which would destroy the zedBSD data. Give the partition the
zedBSD UFS or swap GUID instead, and Windows no longer takes it for a
volume. (What Windows then does with the partition is Windows's own
behaviour, not specified here.)

Changing the type changes one field of the GPT entry. The partition's unique
GUID, which is the PARTUUID, does not change, and neither does its name, so
`zedbsd.cfg` and any other selector keep working.

### 5.1 Set the type from Windows

Start a command prompt as Administrator and run `diskpart`. The commands below
are Windows's `diskpart`, not zedBSD's:

```text
DISKPART> list disk
DISKPART> select disk 1
DISKPART> list partition
DISKPART> select partition 3
DISKPART> detail partition
DISKPART> set id=516E7CB6-6ECF-11D6-8FF8-00022D09712B
```

Use `516E7CB5-6ECF-11D6-8FF8-00022D09712B` for a swap partition. Replace `1`
and `3` with the disk and partition you mean. Windows numbers partitions
itself, so the number does not have to be the slot number zedBSD shows;
identify the partition by its size and offset (`detail partition`), compared
with `start` and `count` of `diskpart show` on zedBSD multiplied by the
logical sector size. Take care with the choice: the command changes the type
of whatever partition is selected. Do it before anyone formats the partition
from Windows.

### 5.2 Set the type from zedBSD

zedBSD's `diskpart batch ... set` replaces the type, PARTUUID, name and
attribute bits of one entry, keeping its place and size. It does not accept a
type alone, so give the current PARTUUID, name and attributes back unchanged.
Read them first:

```sh
diskpart show sda
diskpart --machine show sda
```

The first prints, for each partition, `start`, `count`, `type`, `kind`,
`uuid` and `name`; the second adds the attribute bits as the last field of
each `partition` record. Then:

```sh
diskpart batch sda set 3 516E7CB6-6ECF-11D6-8FF8-00022D09712B \
    0F3C2B6A-7D51-4E0B-9A47-2C1D5E8F6A90 "zedBSD installed root" 0
```

The arguments are the slot (counted from one), the new type, the PARTUUID as
it was, the name as it was and the attributes in decimal. `diskpart` shows the
proposed table and the disk's registration, and writes only after you type
`WRITE NAME:REGISTRATION` as it prints it. The command needs root.

## 6. What zedBSD's diskpart can edit

`diskpart` edits the GPT and the primary MBR of a disk. Its limits come from
its usage text and the specification in [block and
storage](block-and-storage.md#2-diskpart):

- **A GPT it will edit** has 128-byte entries, a 92-byte header, the backup
  header at the last logical sector, consistent primary and backup copies, no
  hybrid MBR and at most 16 active entries. Other tables are refused
  (`EOPNOTSUPP`), and `diskpart show` marks them as degraded or unsupported.
  A GPT made by Windows normally has the usual 128-byte entries. On a disk
  with more than 16 active partitions only `delete`, and a batch that leaves
  at most 16, work; only the first 16 have devices.
- **A table whose two copies disagree, or with one damaged copy,** is repaired
  with `diskpart repair` before it is edited (see [block and
  storage](block-and-storage.md#2-diskpart)).
- **Logical sectors** of 512 and 4096 bytes are supported.
- **An MBR** can be changed with `add` and `delete` (the type is a hexadecimal
  byte); `batch` and the GPT type GUIDs apply to a GPT only. An extended MBR
  is shown as a container; chains of extended boot records are not supported.
- **No partition is formatted, resized or moved**, and data sectors are not
  wiped. `init` replaces the whole table with a GPT of at most 16 partitions
  and requires the phrase `ERASE NAME:REGISTRATION`.
- **The disk must be free.** The kernel refuses to reserve a disk that has a
  mounted partition, so the disk the running system is using cannot be
  edited from it; start another system or medium. When the table was written
  but a mounted partition kept the kernel from reloading it, `diskpart`
  exits with status 3 and the new entries need a restart.
- **There is no force mode and no machine-mode edit.** Every write needs the
  confirmation phrase typed on input, and a write is not atomic across a crash.

Where a table is outside these limits, set the type with another tool, such as
Windows's `diskpart` (section 5.1). The installer on a disk that `diskpart`
cannot edit offers only whole-disk installation (see
[installer](installer.md#3-the-installer-screens)).
