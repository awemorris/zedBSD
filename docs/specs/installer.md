# Installer, installer-helper and efiboot

Status: specification

The installer puts a published zedBSD release on a disk of an amd64 PC that
was started through UEFI with ACPI. This document defines how it gets
privilege, which release it downloads and how it is laid out, what the
privileged helper accepts, the layout of an installed system, and `efiboot`.
The procedure is in the
[installation how-to](../howto/boot-and-storage.md#install-zedbsd-with-the-installer).

| Part | Source |
| --- | --- |
| Installer (Keiland application) and its admin action | [`userland/desktop/installer/`](../../userland/desktop/installer/) |
| `installer-helper` | [`userland/desktop/installer/admin/`](../../userland/desktop/installer/admin/) |
| Units and index | [`mk/tools/installer-units.py`](../../mk/tools/installer-units.py) |
| `efiboot` | [`userland/base/efiboot/`](../../userland/base/efiboot/) |

## 1. Privilege

The installer is in the ordinary image and writes disks, so it runs as root
through the desktop's elevation (`klsudo`), never through a set-user-ID
program.

- The App Home entry runs `klsudo -n installer`. The installer, started as
  anyone but root, starts itself again that way.
- `/etc/keiland/admin.d/installer` is the admin action: program
  `/usr/bin/installer`, `display wayland` (the compositor lends its connection and
  the title bar shows `Administrator:`), `wheel consent`, `others refuse`. A
  member of `wheel` allows it in the compositor's dialog; anyone else is
  refused.
- As root, the installer starts `/usr/libexec/installer-helper` (mode 0500,
  owner root) as a child for every disk read and write and for the download.
  A separate process keeps the window responsive.

## 2. The release

### 2.1 Source

The helper asks GitHub's REST API
(`https://api.github.com/repos/awemorris/zedBSD/releases?per_page=100`) with
`fetch` and offers each release that is not a draft and not a pre-release
(nightly builds are pre-releases), has a tag of letters, digits and `.`, `_`,
`-`, `+`, and carries the asset `zedbsd-system-x86_64.tar` whose `digest` is
`sha256:` plus 64 hex digits, whose `browser_download_url` is https and whose
size is under 64 GiB. The newest is chosen first. The download is compared
with the asset's size and with the SHA-256 GitHub computed at upload; nothing
of it is read before that. No digest is built into a program.

`/etc/installer-helper.conf` (owner root, not group- or world-writable)
replaces defaults, one setting per line: `api` (the https address), `asset`
(the asset name), `ca-file` (a CA file trusted in addition to
`/etc/ssl/cert.pem`), `prereleases` (`yes` or `no`) and `packages` (2.5).

### 2.2 The system tarball

The asset is an uncompressed ustar archive:

```text
index                  the index (2.4)
boot/BOOTX64.EFI       the loader, for the target's ESP
boot/vmunix            the kernel, for /boot/vmunix of the target
units/NAME.tar.gz      one per unit, e.g. base.tar.gz, lang-clang.tar.gz
```

Only regular files and directories with relative paths and no `.` or `..`
component are accepted. `mk/tools/installer-units.py` builds the index, the
boot files and the units from a root tree. The helper keeps the tarball at
`/run/installer-helper/system.tar` (in memory), reads members in place, and
copies the index to `/run/installer-helper/index`.

### 2.3 Units

A unit is a deflate-compressed (gzip) ustar archive of regular files,
directories and symbolic links with relative paths and no `..` component.
Archive owners are ignored: everything is created as 0:0. Modes are normalized
at build time (group and other write removed unless the package registers an
explicit mode); a set-user-ID or set-group-ID entry must be listed in the
index. The installer and `installer-helper` are in no unit and are never
installed.

### 2.4 Index

One record per line, TAB-separated; an empty list is `-`.

| Record | Fields |
| --- | --- |
| `format` | `1` |
| `unit` | NAME, LABEL, GROUP (`base`, `desktop`, `firmware`, `package`), VERSION, TAR-BYTES, BYTES (unpacked), ENTRIES, SHA-256, DEPENDENCIES (space-separated unit names) |
| `boot` | NAME, PLACE, BYTES, SHA-256 |
| `setid` | UNIT, PATH, MODE |
| `license` | UNIT, PACKAGE, PATH of the licence text in its unit (a package's `WHENCE`, the list of origins it shares with the others, is not one) |
| `item` | ID, PARENT, DEFAULT (`required`, `on`, `off`), LABEL, UNITS |

Dependencies come from the packages' requirements; one on a package inside the
base or desktop unit becomes one on that unit; cycles are refused by the
build. `item` records are the choices of the Install page. After the download
is checked, the helper takes each licence out of its (SHA-256-checked) unit
into `/run/installer-helper/licenses/N`, N being its place among the `license`
records, and the installer shows those licences. A path that is not absolute
or contains `.` or `..`, an entry that is not a regular file, a unit not in the
index, or more than 32 licences makes the system refused.

The items of the x86_64 release: Base System (`base`: kernel, loader, base
programs and libraries, `/usr/include`; required), Keiland Desktop (`desktop`;
on), Firmware (`firmware`: `/lib/firmware` and its licences; on), OpenSSH, OpenSSL
and CA certificates, and Fonts (on), and Clang, GTK4, libavcodec, curl,
Python and every other package, one item each (off). A package installs its
headers, `.pc` files and development links with its libraries.

### 2.5 Default packages

Besides the units, the helper installs packages into the new system with
`sysinst` (`/sbin/sysinst`, which also installs the system's updates; see the
sysinst manual page) after the units are unpacked. The names come from
the `packages` setting of `/etc/installer-helper.conf`: names separated by
blanks, `chromium` when the setting is absent (its dependencies come with it
through the package index), none for `packages` with no names. A name must be
a package name: not an option, not containing `/`, not ending in `.tar.gz` or
`.tgz`; at most 16 names and 255 bytes; the file is refused otherwise, as for
any other bad setting. The packages go under `/usr/local` of the new system
and are recorded by `sysinst` itself in its `/var/pkg/db`, not in the installer's
records (4.4).

The packages are downloaded from the package store named by `/etc/pkg.conf` of
the new system (the public store when it names none). The installer
therefore needs the network for this, as it does for the release.

`sysinst` keeps what it downloads (the `INDEX` and each package file) in the new
root's `/var/pkg/cache/ARCH/`. When `sysinst` has succeeded, the helper unlinks the
regular files directly in each directory of `/var/pkg/cache` (the directories
stay), so the new system does not carry the downloaded files, a package file
such as Chromium's being about 200 MiB. The cleaning is bounded (at most 16
directories and 1024 names in each) and does not follow symbolic links. A
failure of it is logged and does not fail the installation.

## 3. The installer screens

The installer reads and writes nothing on a disk itself; everything goes
through the helper. Each screen's Next is refused as follows.

| Screen | Purpose | Next is refused when |
| --- | --- | --- |
| Welcome | what it does, backup warning, network probe | the probe failed, or the machine was not started through UEFI |
| Release | the releases of 2.1; download progress | the list is being read, failed or empty; none is chosen; a download is running (Next downloads the chosen release and continues once it is checked) |
| Disk | one disk; others greyed with the reason | none chosen |
| How to use the disk | the whole disk, or a free space on it | nothing chosen, or the way chosen is not open on the disk |
| Free space (only for a free space) | the free space and the size used of it, partitions marked for deletion; nothing is written | see **Free space** below |
| Install | items, the default packages and firmware licences | the root is too small, or Firmware is on without accepting its licences |
| User | name, display name, automatic login, hostname | a field breaks its rule |
| PIN | the PIN or the Secure PIN, typed twice with a keypad | always: OK, the arrow or Enter ends a typing and goes on |
| Password | the user's password, typed twice; with a Secure PIN also no password | a password is wanted, and it is empty or breaks its rule, or the two differ |
| Recovery code (only without a password) | the code to write down (**I Wrote It Down** is Next) | never |
| Confirm | the whole plan | with the whole disk, the erase box is not ticked; with a free space, the size no longer holds, or partitions are marked for deletion and the box is not ticked |
| Progress, Failure, Finished | steps and bytes; the failing step and what the target now holds (Start over or Close); how to start the installed system | |

Rules the screens apply (the helper checks them again, section 4.3):

- **Disks offered.** Not in use by the running system (any mount source, boot
  slot, `/boot/efi`, active swap or loop backing file, traced to its disk), not
  read-only, not file-backed, of 512- or 4096-byte sectors, and at least the
  size of the smallest installation into a free space (below) plus 2 MiB.
- **The whole disk** is refused on a disk smaller than a 512 MiB ESP, the 16
  GiB swap partition, the smallest root and 3 MiB.
- **A free space** is refused on a disk whose table is damaged (below) or is
  not GPT, and on a GPT that `diskpart` cannot edit. Another installation on the
  disk, or an ESP that is full or cannot be read, is no reason: the
  installation makes its own ESP.
- **A damaged table** (`probe`'s `damaged`, 4.2) lists no partitions, so the
  disk may look empty. The whole disk may still be used, with a warning in the
  colour of danger on the How to use the disk and Confirm screens; a new list
  that finds the table damaged takes back an agreement already given. The
  refusal of a free space says that `diskpart repair`, in a terminal, shows
  whether the table can be repaired; a GPT with one damaged copy is named as
  such and `diskpart repair` can restore it. The installer repairs nothing
  itself.
- **Free space.** The screen shows the partitions and the free ranges in the
  disk's order. A free range is what no partition that stays holds between the
  disk's first and last MiB, cut to the 1 MiB grid; a partition marked for
  deletion counts as free, and joins the ranges beside it. A range smaller than
  the smallest size is shown but cannot be chosen. Entering the screen chooses
  the largest range that is large enough. **Delete partition** asks and then
  only marks the partition, and **Keep partition** takes the mark off; either
  chooses the range again with its whole size and takes back an agreement given
  on Confirm. Choosing the other way of using the disk and coming back keeps the
  marks. Another installation that stays (a partition kept with `zedbsd.cfg` or
  `\EFI\ZEDBSD\BOOTX64.EFI`) is named: it is started from the firmware's
  boot menu.
- **Size of a free space.** A number with MiB, GiB or TiB (M, G, T; MiB when
  none is given), rounded down to a MiB. A chosen range puts its whole size in
  the field, in GiB with one decimal cut down (in MiB when that would be below
  the smallest and one tenth more would not fit); **Use half** puts half, not
  less than the smallest. Of the size T, the ESP takes 512 MiB, the swap
  partition 16 GiB, and the root the rest. The smallest T is 512 MiB, 16 GiB
  and the smallest root, rounded up to a MiB. Next is refused, in this order,
  when the entries that stay and three more would be over 16, no range is
  chosen, the text is not a size, the size is larger than the range, or it is
  below the smallest (which the message gives in GiB, rounded up).

| T | swap | root |
| --- | --- | --- |
| 200 GiB | 16 GiB | 187904 MiB |
| 64 GiB | 16 GiB | 48640 MiB |
| 32 GiB | 16 GiB | 15872 MiB |
| 22528 MiB | 16 GiB | 5632 MiB |

- **Root size.** At least 1.1 times the unpacked size of the chosen units,
  plus 1 GiB, plus 512 MiB when the default packages are installed, and enough
  inodes for 1.2 times the units' file count, as
  `mkfs -t ufs --profile=native --check-size` reports. The 512 MiB is a fixed
  allowance, because the package index carries no installed size: Chromium is
  about 420 MiB installed, which the allowance covers with a margin. The
  downloaded files in the new root's `/var/pkg/cache` are removed when the
  packages are installed (2.5). The smallest root of the Disk, How to use the
  disk and Free space screens is that of the base unit alone, without the
  packages; the Install screen counts the chosen units, and the packages while
  their switch is on, so a root too small for them is refused there and the
  switch can be turned off.
- **Default packages.** The Install screen shows one row, "Default packages:"
  and the names (read from the helper's settings, which the helper reads again
  and decides by), with the allowance above and a switch, on by default. The
  row is absent when the settings name none. The Confirm screen lists the
  packages when the switch is on.
- **Partitions made.** Both ways make a 512 MiB ESP, a swap partition of 16
  GiB whatever the memory size (the kernel does not overcommit memory), and the
  UFS root; with the whole disk the root takes the rest of the disk.
- **User.** Login name: a lower-case letter followed by lower-case letters,
  digits, `-` and `_`, at most 32 bytes, not `root` or a system account;
  display name at most 64 bytes; hostname of lower-case letters, digits and
  `-`, at most 63 bytes. Automatic login can always be chosen.
- **PIN.** Four to six digits, which the user signs in with at the login and
  lock screens. It has its own screen with a field, shown as dots, and a keypad.
  Neither the keyboard on the screen nor an input method comes up for the field;
  the computer's keyboard types into it. A first typing that is not four to six
  digits is refused, and a second typing that differs from the first starts
  both again. Back from the Password screen also starts the PIN again.
- **Secure PIN.** A PIN that the computer's security chip protects. It is
  offered in place of the PIN when the machine has `/dev/security0` and the
  disk chosen is not removable; this is decided again at each Next of the User
  screen. **Use a PIN Instead**, under the keypad, goes back to the plain PIN.
  After the second typing the installer (not the helper) runs
  `/usr/sbin/passkey`, writes it `make-line`, the login name, the
  user ID and the PIN, closes its input and reads one line:
  `ok line=LINE` (the account's `tpm` line) or `fail WORD`. While it answers,
  the field and the keypad are faded and Back is closed. On a line the
  Password screen follows. On a failure, or an answer that never comes, the
  plain PIN is asked for on the same screen, with the reason above the keypad.
  The line is kept until Install is sent; neither it nor the PIN is logged.
- **Password.** With the PIN, non-empty and typed twice; it serves SSH, the
  text screen and the times when the PIN cannot be used. With a Secure PIN the
  screen offers **Go without a password**, chosen at first, and **Choose a
  password**, which shows the two fields. Without a password, SSH and the text
  screen take none for the account, and a recovery code follows: twenty
  characters in five groups of four, made when the screen is first shown, shown
  again unchanged while the Secure PIN stands, and made anew with a new one. It
  is the way in when the security chip stops working; it is put in no file and
  not in the clipboard. When no code can be made, the screen stays and turns
  to **Choose a password**. No password is asked for root: the
  installed system's root has no usable password, so the system is administered
  with `sudo`. A system configured without `sudo` needs another means of
  administration, and the installer then gives root the user's password (4.4).
  The Confirm screen says how the user signs in (a PIN and a password, a
  Secure PIN and a password, or a Secure PIN without one), and whether root is
  locked or has the user's password (by whether a `setid` record of the index
  names sudo; a root without sudo and without a password stays locked). Once
  Install is sent, the screens keep no copy of the PIN, the password, the line
  or the recovery code.

Text is translated through the `installer` domain and follows the desktop's
language.

## 4. installer-helper

### 4.1 Program

```text
/usr/libexec/installer-helper probe
/usr/libexec/installer-helper releases
/usr/libexec/installer-helper download TAG
/usr/libexec/installer-helper session
```

Mode 0500, owner root, not set-user-ID. At start it requires real and
effective uid 0; becomes root wholly (`setresuid`, `setresgid`, a new session),
clears the environment, closes other descriptors and resets umask and limits;
ignores SIGPIPE, SIGHUP, SIGINT and SIGTERM so nothing sent to the installer's
process group stops it half-way; and takes `/run/installer-helper/lock`
(directory mode 0700, made without following links). A second helper is refused
while one holds the lock. It asks no password. Requests are logged to syslog
(`auth`) without passwords or PINs.

Exit status: 0 done, 1 failure, 2 usage, 3 refused (not root), 4 busy (lock
held).

### 4.2 releases, download, probe

`releases` prints one `RELEASE TAG DATE BYTES` line per release offered,
newest first, then `end` (DATE is ISO 8601 or `-`). `download TAG` reports
`STEP N 3 NAME` (`release`, `download`, `check`), `BYTES DONE TOTAL`, then
`DONE` or `FAIL STEP ERRNO TEXT` (`EBADMSG`: the file does not match the
release's SHA-256). A failed or stopped download leaves nothing behind. A
session started before a download cannot install.

`probe` reads and changes nothing. It prints TAB-separated records ended by
`end`; an empty field is `-`, and TABs and control characters in names and
labels become `?`:

```text
firmware uefi|other
memory   BYTES
disk     NAME REGISTRATION KIND SECTOR-BYTES SECTORS FLAGS LIVE TABLE RESTRICTIONS ENTRIES DIGEST
part     DISK SLOT START SECTORS TYPE PARTUUID ATTRIBUTES DEVICE FSTYPE FSUUID MOUNTED SWAP NAME FSLABEL
fat      DISK SLOT FREE-BYTES CFG BOOT-LOADER ZEDBSD-LOADER
end
```

`firmware` is `uefi` when `kern.boot.config_matches` is not zero, which only the
UEFI loader makes it
([kernel boot parameters](kernel-boot-parameters.md#10-retained-boot-source-identity)).
KIND is `nvme`, `removable` or `fixed`; LIVE is 1 for a disk the running
system uses; TABLE is `gpt`, `mbr`, `damaged` or `none`; DIGEST is the SHA-256
of the table as read, which later write requests quote back. `damaged` is a
disk that has a protective MBR record or a GPT header's signature (in the
second or the last sector) but whose table cannot be read, as when the two
copies disagree after a write cut short; its DIGEST is zero, as for `none`, and
an installation into its free space is refused (`the partition table is
damaged`). For each FAT, CFG and
the loader fields are `yes`, `no` or `unknown`; the FAT is mounted read-only
under `/run/installer-helper/probe` to look, and one that cannot be mounted
is `unknown`.

### 4.3 session

The session reads one request per line from standard input (tokens separated
by one space) until `cancel` or end of input, and answers on standard output.
A request is at most 16384 bytes.

```text
probe
cancel
install DISK LAYOUT units N NAME... user FIELD fullname FIELD
        (password|recovery) FIELD (pin|secure-pin) FIELD autologin yes|no
        hostname FIELD [packages yes|no]
```

- DISK is `disk REGISTRATION NAME SECTOR-BYTES SECTORS DIGEST`, the disk as
  the screen showed it.
- LAYOUT is `whole ESP-BYTES SWAP-BYTES` (the whole disk) or `free START COUNT
  ESP-BYTES SWAP-BYTES delete N TUPLE{N}`. With `free`, the ESP, the swap
  partition and the root are made, in that order, in the COUNT sectors from
  START, and the N partitions of the TUPLEs, at most 16, are deleted in the
  same table write; every other partition stays. The sizes are whole MiB, the
  ESP is at least 512 MiB and SWAP-BYTES is never 0.
- TUPLE is `REGISTRATION:START:SECTORS:PARTUUID`. A slot number or device
  name is never enough, because a delete and an add can reuse them for another
  range.
- `pin` is the user's PIN, four to six digits.
- `secure-pin` is a Secure PIN in its place: the account's whole `tpm` line of
  `/etc/passkey`, as `passkey`'s `make-line` answers it
  ([passkey](../architecture/passkey.md)). It starts with `USER:1000:tpm:`,
  holds no control character and is at most 1100 bytes. The PIN itself is not
  sent, and the helper reads nothing past that start.
- `password` is the user's password. `recovery`, only with `secure-pin`, is
  the recovery code of a user without a password, in the form that is hashed
  (twenty characters, no spaces or hyphens); `recovery` with `pin` is not a
  request.
- A request whose PIN, line, password or recovery code is not of these forms
  is refused (`EINVAL`) before the disk is touched.
- `packages no` leaves the default packages out; `packages yes`, or no word,
  installs those of the settings (2.5). The installer always sends the word.
- FIELD, any text a person typed, is `LENGTH:BYTES`: a decimal byte count, a
  colon, then exactly that many bytes.

The first installation request binds the session to its disk; a request about
another disk is refused. Answers, one per line: `STEP N TOTAL NAME`, `BYTES
DONE TOTAL`, `UNIT NAME`, `STATE TEXT` (what the disk holds now, such as
`table written`, `formatted`, `table written, reload-failed` or `swap
partition`), `DONE`, and `FAIL STEP ERRNO TEXT`. `cancel` or end of input is taken at the end of a step or
between files of a unit; a table write or a format is never left half done.
`STATE disk unchanged` comes before a `FAIL` only when nothing was written to
the disk (diskpart was never run, or refused a busy disk and the disk's ends
read as before).

Before writing, every request is checked again against the disk as it is now:
registration, size and table digest match what the screen showed; the disk is
not one the running system uses; partitions neither overlap nor leave the disk;
untouched entries are unchanged; every tuple is in the current table; and the
units are in the downloaded index. Before each zeroing, `mkfs` and `mkswap`,
the partition device is checked to be that tuple and the kernel's table to
match the disk's: the kernel maps a partition at the tuple's range, and the
disk's table has the tuple's PARTUUID at that range. The check does not depend
on what the partition holds. A new partition holds what the disk had there
before, which may look like a damaged filesystem, and `BLKGETIDENTITY` then
reports only the table's fields with `KERN_BLKID_CONTENT_ERROR`; a PARTUUID
the kernel reports must also be the tuple's. Mounts of the disk's partitions are removed before each
child program, and one that cannot be removed fails the step. The
confirmation phrases of the child programs (`WRITE NAME:REGISTRATION`,
`FORMAT NAME:REGISTRATION`; see [block-and-storage](block-and-storage.md))
are built from the identity just read, not from a child's output.

The device zeroed is the one opened: its `BLKGETINFO` record is compared with
the partition looked at, and it is reserved (`BLKRESERVE`) before the first
byte is written, a few tries while another program has it open.

When `diskpart` fails and the disk's table is not the one it was run on, the
helper does not run it again and does not report the disk as stale: the answer
is `EIO` with `the partition table may have been partly written`.

### 4.4 Install steps

| # | Step | Work |
| --- | --- | --- |
| 1 | `check` | check the plan against the disk |
| 2 | `claim` | unmount the disk's partitions |
| 3 | `table` | whole disk: `diskpart init` with a new random disk GUID and PARTUUIDs. Free space: one `diskpart batch` that deletes the named partitions and adds the ESP, the swap partition and the root; the table is read back and has to be the planned one |
| 4 | `format` | zero each new partition's first and last MiB; `mkfs -t fat32` the new ESP, `mkfs -t ufs --profile=native` the root, `mkswap` the swap partition and read its header back |
| 5 | `mount` | mount the root on `/run/installer-helper/target`, `nosuid`, `nodev` |
| 6 | `unpack` | each unit in dependency order, its SHA-256 checked on the descriptor it is read from; files created component by component without following symbolic links; then the kernel into `/boot`, checked against the index |
| 7 | `packages` | the default packages (2.5): `/sbin/sysinst -r /run/installer-helper/target install NAME...`, run by the helper with only a search path in its environment, its output kept in the log, then the downloaded files in the new root's `/var/pkg/cache` removed (2.5); nothing to do when there are none or the person switched them off |
| 8 | `settings` | accounts, hostname, sshd, records |
| 9 | `sync` | unmount and synchronize the root |
| 10 | `esp` | mount the ESP, write the loader, then `zedbsd.cfg` under a temporary name and rename it |
| 11 | `finish` | unmount the ESP; write the boot entry (section 6) |

Into a free space, the `check` step passes, before anything is written, only
when:

1. the disk is not one the running system uses (`EBUSY`), and its name, sector
   size, size and table digest are those the screen showed (`ESTALE`);
2. the table is a GPT that may be edited (`EOPNOTSUPP`; a damaged table is
   refused here);
3. the range is on the disk and on the 1 MiB grid;
4. every partition to delete is an entry of the table with that start, size and
   PARTUUID (`ESTALE`), and none is named twice;
5. the entries that stay and three more are at most 16 (`ENOSPC`);
6. the range overlaps no entry that stays (`EEXIST`);
7. the deletions and additions, made in memory, leave every entry that stays
   the same in each field (`EIO`);
8. the root holds the units and the default packages, with their inodes
   (`ENOSPC`).

The `table` step writes the table once: the batch deletes a partition only when
its slot still holds that start, size and PARTUUID (`delete-exact`), and the
table read back must be the planned one before anything is formatted. The new
partitions take slots after those of the entries that stay, where the table has
them.

A failure stops at its step with nothing left mounted and nothing rolled back.
That includes the `packages` step: if `sysinst` exits with a non-zero status (no
network, a package missing from the index, a checksum that does not match, no
room), cannot run, or takes longer than two hours, the installation stops with
`FAIL packages` and `sysinst`'s last line of output, and the Failure screen names
the step; the packages are not retried and the installation is not completed
without them. A cancellation ends `sysinst` at once. The settings file is read in
the `check` step, so a bad one stops the installation before anything is
written.
Because `zedbsd.cfg` is written last, a target whose `esp` step did not finish
has no configuration: its loader, if started, finds none on that partition and
shows the failure screen unless another partition of the disk has one.

The `settings` step:

- replaces the image's default user (uid 1000) with the chosen user (renaming
  its group, gid 1000, its membership of `wheel` and `network`, and the owner of
  its home), sets the user's password (with `recovery`, the field is
  `*passkey`: the user has none), locks root's (`*` in `/etc/shadow`, so root
  logs in nowhere and the user administers with `sudo`; a system without
  `/usr/bin/sudo` gives root the user's password instead, but `*` when the
  user has none), and leaves no fixed password hash of the image;
- replaces `/etc/passkey` with its first line, the chosen user's `pin` line
  (the PIN's hash) or the `tpm` line of the request, and with `recovery` a
  `recovery` line (the code's hash), so that no line of the image stays. It is
  written before `/etc/shadow`, so that `*passkey` never stands there without
  its lines. A system without the file (made before PINs) is left without it;
  with `secure-pin`, a system without the file or without
  `/usr/libexec/passkey-tpm` (made before Secure PINs) fails the step
  (`ENOTSUP`) with the accounts unchanged, rather than leave an account that
  cannot sign in;
- writes `/etc/keiland/autologin` (the name, or empty) and sets `hostname` in
  `/etc/rc.conf`;
- with OpenSSH, makes every non-comment `PermitRootLogin` line of
  `sshd_config` read `PermitRootLogin no`;
- records the units and versions in `/var/db/installer/units` and each unit's
  files in `/var/db/installer/UNIT.files`;
- records the packages the image has by default (the names in the new root's
  `/usr/share/zedbsd/image-packages`) in `/var/db/sysinst/image-packages.done`,
  so that a later upgrade of the root file system does not put back one that
  the person takes off. A root with no list has no record, and a failure to
  write it is only logged.

Settings of the running system are not copied to the target.

## 5. The installed system

| Partition | Type GUID | Name |
| --- | --- | --- |
| ESP | `C12A7328-F81F-11D2-BA4B-00A0C93EC93B` | `EFI System` |
| root (UFS) | `516E7CB6-6ECF-11D6-8FF8-00022D09712B` | `zedBSD installed root` |
| swap | `516E7CB5-6ECF-11D6-8FF8-00022D09712B` | `zedBSD installed swap` |
| left unused by an earlier installer (this one makes none) | `7EF6A3E2-F243-445D-B77A-C37CA9605418` (`zedBSD-unassigned`, [`<uapi/gpt-type.h>`](../../include/uapi/gpt-type.h)) | none |

The names differ from the ordinary image's, and the configuration selects by
PARTUUID, so neither makes the other's selection ambiguous.

The loader is written to `\EFI\BOOT\BOOTX64.EFI` of the ESP the installation
made. The ESP's root holds `zedbsd.cfg`:

```text
kernel=rootpart:/boot/vmunix
rootpart=PARTUUID=ROOT
swap0=PARTUUID=SWAP
login=graphical              (only when the desktop is installed)
```

There is no `logo=` and no `kmsg=quiet`: the kernel's messages stay on the
screen until the graphical login takes it, so a boot that stops shows where.

There is no `boot0=`: the loader adds `boot0=UUID=` from the ESP's random
volume serial. The kernel is in the root's `/boot`, which the loader reads from
UFS
([kernel boot parameters](kernel-boot-parameters.md#9-loader-configuration-and-handoff));
no logo is installed, and one is drawn only when a person adds a `logo=` line
naming a picture of their own.
Replacing the kernel of an installed system is described in the
[how-to](../howto/boot-and-storage.md#replacing-the-kernel-of-an-installed-system).

## 6. efiboot

`efiboot` edits the UEFI boot variables `Boot####` and `BootOrder` through
`/dev/system`. Changes need root.

```text
efiboot list
efiboot create [-l LABEL] [-n] [-p] DISK PARTITION LOADER-PATH
efiboot delete NUMBER
efiboot order NUMBER[,NUMBER...]
efiboot next NUMBER
efiboot prune [-l LABEL]
```

- `list` prints `BootCurrent`, `BootNext`, `BootOrder` and, for each entry, its
  number, `*` when active, its label and its device path.
- `create` adds an entry labelled `LABEL` (default `zedBSD`) whose device path
  is the GPT partition `HD(number, GPT, PARTUUID, start, size)` followed by
  `File(LOADER-PATH)`, appends it to `BootOrder` and prints its number. An
  existing entry with the same device path is reused and appended if missing.
  `-n` also sets `BootNext`.
  `-p` puts the entry first in `BootOrder` instead: a reused entry that is
  further down moves to the front, the other entries stay in their order, and
  repeats of this entry's number are reduced to one. An order whose entry is
  already first, and only there, is not written. After a write, `create` reads
  `BootOrder` back and fails if the entry is not first; if the order cannot be
  written, `create` fails and keeps the entry it made.
- `delete` removes the entry and its number from `BootOrder`; `order` replaces
  `BootOrder`; `next` sets `BootNext`.
- `prune` removes every entry labelled `LABEL` (default `zedBSD`) whose device
  path names a GPT partition that no present disk has, and prints each number
  removed. If a disk cannot be read it removes nothing.

`efiboot` fails with `EOPNOTSUPP` where the system was not started through UEFI
runtime services (a BIOS boot, or a loader that did not hand them over).

The installer's `finish` step creates an entry labelled `zedBSD` for the loader
it wrote with `-p`, so that it is first in `BootOrder`; the other entries are
not deleted and follow it. It then prunes entries of that label whose partition
is on no present disk. Failing to write the entry or the order is reported but
does not fail the installation; the disk can still be chosen from the
firmware's boot menu.
