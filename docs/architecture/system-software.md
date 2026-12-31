# System software: sysinst

Status: design (skeleton; each part is filled in as it is built)

`sysinst` is the one command that installs, updates and removes software on a
zedBSD system: the base system (the kernel and the root file system's
content) and the packages of the ports collection. There is no separate
package command; `pkg` is not installed.

## Purpose and users

- A person on a running system keeps the base and the packages current,
  installs and removes packages, and asks what is installed and whether
  something is newer.
- The installer and the image build install the default packages into a root
  that is not the running system (`sysinst -r ROOT install NAME...`).
- The settings application asks whether an update is available.

## Parts

| Part | Role |
| --- | --- |
| Package commands | `install`, `uninstall`, `search`, `info`, `which`, `verify` and `upgrade NAME`: dependencies, manifests, the records of `/var/pkg/db`, the base ABI check ([base ABI](base-abi.md)). |
| Synchronisation | `update`, `list [-u]`, `clean`: the cached release description and package INDEX, and what is newer than what is installed. |
| Base commands | `upgrade [kernel\|rootfs]`, `resume`, `kernel status\|previous`, `prune-moved`: fetching a release, staging it, switching it in with a journal that `resume` can finish, and removing what a release moved or dropped. |
| Shared code | The release list, the index, the payload fetch, the unpacking, gzip and SHA-256 are the installer's own code, compiled into `sysinst`. |

## Where it is installed

- `/sbin/sysinst` on every platform that lists `sysinst` among its programs.
  A platform with no base release (the Raspberry Pi boards and the VisionFive
  2 today) uses only the package commands.
- The manual page is `sysinst(8)`.

## Records

- `/var/pkg/db/NAME/`: one directory per installed package (`+META`,
  `+MANIFEST`, `+DIRS`, `+SOURCE`, `+DEPENDS`).
- `/var/pkg/cache/ARCH/`: the repository index and the package files that
  were fetched.
- `/etc/pkg.conf`: the repository, the machine name and the ABI string.
- `/var/db/sysinst/`: the records of the installed base (`version` for the
  root file system, `kernel` and `kernel.old` for the kernels; a kernel record
  is believed only while its SHA-256 is that of `/boot/vmunix`), the cache of
  the release description (`releases.json`, written by `update` and by the
  superuser's `list -u`, replaced whole), and the work area of an upgrade in
  progress.
- `/run/sysinst.lock`: the lock that keeps two writing commands apart.

## The image build

`make rootfs` builds `sysinst` for the build machine from the same sources
and runs it with `-c CONF -r ROOTFS install NAME...` against a file
repository of the default packages, so the root's tree and its records are
those an install on the target makes.

## Commands

`sysinst [-m] [-r ROOT] [-c CONF] COMMAND ...` (`-m`, `-r` and `-c` precede the
command).

| Command | `-r`/`-c` | Who, lock | Exit |
| --- | --- | --- | --- |
| `update` | refused (2) | root, lock | 0, 1 if either fetch failed |
| `list [-u]` | accepted (no base lines with `-r`) | anyone; root's `-u` locks | 0, 1 if `-u` failed |
| `upgrade [kernel\|rootfs] [-p [VER]] [-f] [-n]` | refused (2) | root, lock | 0, 1, 2, 3 |
| `upgrade [-f] NAME` | accepted | root unless `-r`; lock unless `-r` | 0, 1, 2 |
| `clean` | accepted | root unless `-r`; lock unless `-r` | 0, 1 |
| `install`, `uninstall` | accepted; `kernel`, `rootfs` refused (2) | as `clean` | 0, 1, 2 |
| `search` | accepted | anyone; root locks (it keeps the INDEX) | 0, 1 none |
| `info [-l]`, `which`, `verify` | accepted | anyone | 0, 1, 2 |
| `resume`, `kernel previous` | refused (2) | root, lock | 0, 1 |
| `kernel status` | refused (2) | anyone | 0, 1 |
| `prune-moved` | its own `-r` after it | as before | 0, 1, 2, 4 |

- The base commands (`update`, the base forms of `upgrade`, `resume`,
  `kernel`) also refuse the environment variable `PKG_ROOT`, so the base and
  the packages are never put under different roots.
- Exit statuses: 0 done, 1 failed (`verify` found a difference, `search`
  found nothing, `list -u` could not fetch), 2 wrong command line, 3 the
  kernel or root file system was replaced but a later step failed, 4 another
  sysinst holds `/run/sysinst.lock`.
- No command asks a question. What is printed has one of two forms, chosen by
  `-m` before the command: sentences for a person (the default), and, with `-m`,
  the lines that other programs read (Settings' Updates page gives `-m`). The
  words of those lines never change, only lines are added, and no sentence for a
  person begins with `STEP`, `BYTES`, `PLAN`, `WARN`, `NOTE`, `DONE` or `FAIL`,
  so that a program that forgets `-m` does not take one for the other; the list
  of the lines is in `sysinst(8)` (OUTPUT FOR PROGRAMS). The lines about the
  progress and the end of a command (the upgrade, the package commands, `list`,
  `update` and `clean`) are written in one place, `report.c`. On a terminal the
  line of a download (of the base system or of a package) is written over again
  as the bytes come; elsewhere a download is told by one line.
- `kernel` and `rootfs` are reserved names: no package has one, a repository
  INDEX line that has one is warned of and ignored, and `info` and `verify`
  answer for them from the base records (`verify rootfs` fails: it has no
  file list).
- `list` prints `NAME VERSION AVAILABLE COMMENT`: the kernel and root file
  system first, then the packages. Anywhere but a person's terminal, and with
  `-m`, a line is the four fields with a tab between (older readers, the
  Updates page and scripts read it); on a terminal it is a table with a head and
  a line about the updates. AVAILABLE is `-` (newest, `up to date` in the
  table), the newer version, or `?` (not known: nothing cached, or only nightly builds
  offered, or a package the INDEX lacks; `not known` in the table). A nightly build published after the
  newest release counts as the newest.

## The base upgrade

- A release offers the kernel and the root file system as two ustar archives,
  `zedbsd-kernel-ARCH.tar` (`boot/` and an index of the boot files) and
  `zedbsd-rootfs-ARCH.tar` (the units and an index of them), and, while older
  sysinst still reads it, `zedbsd-system-ARCH.tar` with both. A part is taken
  from its own archive; a release with none is taken from the system archive,
  which has the part's files among the rest. The loader (`BOOTX64.EFI`) is in
  the kernel archive as an `esp:` record; `upgrade kernel` places it (see
  below).
- `upgrade kernel` and `upgrade rootfs` each fetch the archive, check its
  size and SHA-256, read its index, stage the part (the unpacked units, or the
  kernel copied beside `/boot`, each checked against the index), and only then
  put it in place: the units by the journaled switch, the kernel by a rename
  that keeps the previous one as `vmunix.old`. A failure before that leaves
  the system as it was. The kernel goes to `/boot/vmunix`; when `zedbsd.cfg`
  names another file, such as a kernel kept under its own version's name, the
  upgraded kernel is not the one that starts. What was fetched is removed at the end, together with
  what an older sysinst left in the helper's directory.
- After the kernel is in place (also when it already was the release's, as
  with `-f`), the loader of the same archive is placed, staged and checked
  like the kernel. A `/boot/logo.ppm` that an earlier release put there, and a
  `logo=` line of `zedbsd.cfg`, are left as they are. The loader goes to the
  ESP that the kernel publishes at `/boot/efi`: to
  `EFI/ZEDBSD/BOOTX64.EFI` if that file is there, else to
  `EFI/BOOT/BOOTX64.EFI`, but only when that file holds the UTF-16LE text
  `\ZEDBSD.CFG` (the mark of zedBSD's loader), so another system's loader is
  never replaced; sysinst never makes a loader that is not there. These names,
  and those of the files beside the loader, are found whatever the case of
  their ASCII letters and are used as they are on the disk, because another
  system may have written them and the file system finds a name of FAT32 only
  as it was written. A file that
  is the release's already is not written. A new file is written beside the old
  one as `BOOTX64.NEW`, flushed, read back and renamed over it. Before that, the
  loader being replaced is kept as `BOOTX64.OLD` (written as `BOOTX64.TMP`,
  checked and renamed) so that it can be given back from other media; a
  `BOOTX64.OLD` without the mark is never touched, the one from before is
  removed only when the new loader does not fit without that and both hold the
  mark, and when no copy is kept the loader is replaced all the same, with the
  line `NOTE loader-not-kept: REASON` under `-m`. No ESP at
  `/boot/efi`, no loader in it, or one that is not zedBSD's is a
  note (with `-m` the line `NOTE loader-not-updated: REASON`), not a failure; a
  write that fails is a warning and exit status 3, the kernel being in place
  already.
- The loader also follows a kernel that stays. The last step of every upgrade
  that nothing failed in (`su_base_after`, so the new sysinst does it too after
  the root file system) compares the loader's record
  `/var/db/sysinst/loader` with the kernel's: with no record, or a kernel of a
  newer release, it fetches the kernel's archive of the kernel's own release
  (from the kept description of the releases), places only its loader and
  writes the record. So a machine whose kernel was upgraded by a sysinst that
  did not place the loader gets it at the next upgrade, at the cost of one
  download for each release. The record is written for a loader that was
  placed or found to be the release's, and for a release with no loader; a
  failure leaves none, so that the next upgrade tries again (exit 3 when the
  kernel or the root file system was put in place, else 1). A loader put back
  by hand stays until the kernel's release changes, and `kernel previous` does
  not take the loader back. Nothing is fetched when there is no `/boot/efi`, or
  no loader there that may be replaced; the latter is told with the line
  `NOTE loader-advice: TEXT`. `-n` names the download as `PLAN loader`. Only
  x86_64 has a loader.
- The release is chosen from the description of the releases: the newest that
  is not a nightly build; with `-p` the newest nightly build; with `-p VER` the
  release of that tag, which is taken even when older than what is installed.
  A part with a record that is the target's tag, or that was published after
  the target (unless a release was named), is left alone, so a plain upgrade
  never goes back. `-f` takes the release anyway. A release that has neither
  the part's archive nor the system archive is not a candidate; when none is,
  the upgrade fails, saying whether nothing is offered for the machine or only
  nightly builds are.
- The kernel's record `/var/db/sysinst/kernel` is written when the kernel is
  replaced, and the root file system's upgrade first keeps the kernel's record
  that the old system's version file implied, so that the kernel stays known
  after the version file names the new root file system. When the kernel
  replaces another, that one's record becomes `kernel.old`, the record of the
  backup; `kernel previous` exchanges the files and the two records.
- A kernel that was put in place has not started yet. `kernel-unbooted` marks
  it with the kernel's SHA-256 and the build identification the binary
  carries (the `kern.osversion` string, found in the file). While the mark is
  there the kernel being replaced is not kept as `vmunix.old`: the backup stays
  the last kernel that was known to start, so two upgrades before a restart do
  not leave only unstarted kernels. The boot service (`prune-moved -b`)
  removes the mark when `kern.osversion` is the marked identification; a start
  by `vmunix.old` (the Alt key) leaves it, a mark with no identification
  stays, and a mark of a kernel that is not in `/boot/vmunix` any more goes.
  `kernel previous` removes it too.
- The upgrade with no operand does both parts and then the packages. It asks
  for the releases (and keeps them for `list`), chooses the release of each
  part (a part at the release, or a machine no release has the base system for,
  is left), fetches and stages everything, and only then puts the root file
  system in place and the kernel after it. A tarball of the whole system that
  serves both parts is fetched once. A failure before anything is put in place
  leaves the system as it was (exit 1). When the root file system was put in
  place, the rest (the removal of what the release moved, then the packages)
  runs in the sysinst the upgrade brought: the old process starts
  `sysinst __after-rootfs` with the lock's descriptor in `SYSINST_LOCK_FD`
  (the lock stays held), waits, and takes its exit status. The form of the
  output is handed on in the environment (`SYSINST_OUTPUT=person`); without
  that word the new process writes the lines for a program, because the one
  that started it may be an older sysinst whose output a program reads. A
  program that answers 2 (it does not know the command) or cannot be started is replaced by
  the old process doing the same steps. A step that fails after the kernel or
  the root file system was put in place ends the upgrade with the ending that
  says to restart (`DONE reboot-required` with `-m`) and exit status 3; only the
  packages failing, with nothing put in place, is exit status 1 and no ending.
- The base ABI the packages are checked against, for the running system, is the
  file `/usr/share/zedbsd/abi-version` alone (the kernel's `kern.abiversion` is
  not used, because the kernel can be newer than the C library): after an
  upgrade that has not been restarted the files are the new base's and the
  kernel the old one, and the packages for the new base are accepted.

## Default packages

- The image lists its default packages in `/usr/share/zedbsd/image-packages`
  (the image build writes it from `CONFIG_IMAGE_PACKAGES`, a name a line in that
  order, empty for none; it is among the files an upgrade of the root file
  system replaces). Packages come from the repository, not from the release, so
  an upgrade of the root file system by itself would leave the system without a
  default package that the image gained, or that it was made without.
- The default packages step (`STEP defaults` with `-m`) runs after the root
  file system was put in place (in the new sysinst) and in the upgrade with no
  operand, also when the base system is at the release. A listed package that is installed is recorded in
  `/var/db/sysinst/image-packages.done`; one that is neither installed nor
  recorded is installed from the repository's newest version with what it
  needs; one that is recorded but not installed was taken off by the person and
  stays off. The installer writes the record for all the image's packages when
  it installs, so a system that was installed by it never puts one back.
- A package that cannot be installed (no network, not in the INDEX) is named in
  a warning (with `-m` the line `WARN default packages not installed: ... (run
  sysinst install ...)`), and the step is a failure: exit status 3 when the
  kernel or the root file system was put in place, else 1. The next upgrade tries again, and `list`
  shows the package as missing. `-n` lists them in the plan (`PLAN default NAME`
  with `-m`).
- The default packages are installed by the repository's newest versions, not
  from files in the release, so that a package has one source.

## Obsolete files

- `/usr/share/zedbsd/obsolete-files` is read only by the sysinst that is new
  enough to know its format: a first line `format 1`, then `CONDITION PATH
  CHECK` lines. A list of another format, or lines with a condition or check
  that is not known, are passed over (with a log line) rather than half
  understood, since the list is shipped in the release and an older reader
  would otherwise misread a newer one. The older `removed-files` is read by
  every version, so it never gets new kinds of line.
- CONDITION is `always` or `if-installed:PACKAGE`; CHECK is the SHA-256 of a
  file, `link:TARGET`, `dir` (when empty), `any` (a file or link whatever it
  holds, for what changes with every build) or `tree` (a directory with all it
  holds).
- Every path is absolute, plain, below `/usr` with at least three components,
  and not in `/usr/local`. A path a package lists in its `+MANIFEST` (for a
  tree, anything under it) is kept. A tree is removed from the inside, links are
  removed and never followed, a path that is itself a link is not removed as a
  tree, and the search goes eight levels deep.
- It is one of the lists the pass of `prune-moved` reads (moved paths, removed
  files, obsolete files, moved configurations), so its checksum is part of the
  one that tells whether a boot has to look again. Because a line may depend on
  the packages installed, the list is looked at again after the default
  packages step and after `install`, `uninstall` and `upgrade NAME` of the
  running system.

## Locale

A program that does not call `setlocale` runs in the POSIX locale. An empty
name given to `setlocale` or `newlocale` takes `LC_ALL`, then the variable of
the category, then `LANG`; when none of them is set and not empty, the locale
is `C.UTF-8`. Login and session start set no `LANG`: the default in libc
covers every program. `sh` applies the same order to its own variables, at
start and again when one of them changes. A usual locale name with no locale
file (a language, optionally with a territory, a UTF-8 codeset and a modifier)
is a UTF-8 locale that keeps the name given; its collating sequence and its
formats are those of the `C` locale, and programs with translations use its
language. A name of another codeset or form fails.

## License texts

- Every image carries the license texts of what it holds, one directory for
  each package or license under `/usr/share/licenses/NAME` (added packages
  under `/usr/local/share/licenses/NAME`). Each directory has an index,
  `+LICENSE` (form: `licenses(5)`), that names every text in it; Settings
  lists the licenses from these indexes.
- The indexes of the system are written by hand in
  `userland/base/licenses/NAME/+LICENSE`. Whatever installs a text into a
  directory installs its index on the same list: the rootfs rule
  (`mk/rootfs.mk`) for what every image holds (zedBSD and the Unicode data),
  else the package's Makefile. A directory that two packages fill takes the
  index and the texts from the same sources.
- A change of what a package installs there (a text added, removed or renamed,
  a component's version) changes the index in the same commit.
- The rule that makes the root's tree checks all of them at its end
  (`mk/tools/rootfs-licenses.py`): a directory with no index, a wrong index, a
  text no item names and an item whose text is missing stop the build. The
  packages of `CONFIG_IMAGE_PACKAGES` are installed after it and are not
  checked there.
- `mk/tools/release/license-inventory.py` finds what is missing altogether
  (a component in the image whose text is not).

## System inspection interfaces (`/dev/system`)

Base system inspection utilities read live kernel tables through `/dev/system`
(`include/uapi/system.h`).  These requests exist for the base utilities and are
not promised as a stable ABI across releases.

| Request | Number | Consumer | Authority |
| --- | --- | --- | --- |
| `KERN_SYSTEM_GET_INTERRUPT` | 26 | `lsirq` | Any user |
| `KERN_SYSTEM_GET_MQUEUE` | 30 | `lsipc -Q` | Any user |

A driver that registers its interrupt line with `kern_irq_register()` directly
names it with `kern_irq_name()`, so that `lsirq` can show which driver serves the
line; a line nobody named is listed as `-`.

- `KERN_SYSTEM_GET_PROCESS_FILE` and `KERN_SYSTEM_GET_PROCESS_LOCK` expose a
  process's open descriptors, working/root directories, file-backed mappings,
  and held record locks for base inspection utilities (`lsof`, `lsfd`,
  `lslocks`).
- Both requests require the caller's effective user identifier to be `0`
  (root) or match the target process's effective user identifier (`EACCES`
  otherwise, `ESRCH` if the process is absent). Target table references are
  retained before checking credentials, and the target's effective user
  identifier is re-checked after reading so a concurrent set-id `exec` cannot
  expose privileged state.
- Paths are resolved relative to the caller's root directory via `fs_path_of`
  so chrooted callers cannot observe paths outside their root. Inode
  attributes for external mounts read only cached kernel fields without
  issuing external requests.

The base inspection utilities read kernel state through read-only sysctl nodes
and `/dev/system` ioctls that are reserved for base tools and are not a stable
ABI:

- `lsblk(8)` falls back to `KERN_SYSTEM_GET_BLOCK` on `/dev/system` when opening
  a mode-0600 block device node fails with `EACCES`. Readable by all users;
  identity fields (`UUID`, `LABEL`, `FSTYPE`, `PARTUUID`, `PARTLABEL`) come only
  from the kernel's cache without triggering disk I/O.
  The same query gives `VENDOR`, `MODEL`, `SERIAL` and `PTTYPE`: the NVMe, AHCI
  and USB mass storage drivers name each disk before publishing it (Identify
  Controller, ATA IDENTIFY, or SCSI INQUIRY with the USB serial number string),
  and the partition table readers record the table's kind on the disk.
- `lscpu(1)` and `lsmem(1)` read `hw.fdt` via `sysctl(2)` on platforms that pass
  a flattened device tree at boot. Readable by all users; `/chosen/rng-seed`
  and `/chosen/kaslr-seed` are zeroed before leaving the kernel.
