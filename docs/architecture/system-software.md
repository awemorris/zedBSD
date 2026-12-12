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

`sysinst [-r ROOT] [-c CONF] COMMAND ...` (`-r` and `-c` precede the command).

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
- No command asks a question and the output does not depend on a terminal.
- `kernel` and `rootfs` are reserved names: no package has one, a repository
  INDEX line that has one is warned of and ignored, and `info` and `verify`
  answer for them from the base records (`verify rootfs` fails: it has no
  file list).
- `list` prints tab separated `NAME VERSION AVAILABLE COMMENT`: the kernel
  and root file system first, then the packages. AVAILABLE is `-` (newest),
  the newer version, or `?` (not known: nothing cached, or only nightly builds
  offered, or a package the INDEX lacks). A nightly build published after the
  newest release counts as the newest.

## To be written

- The release format: separate kernel and root file system archives, and how
  the previous kernel is kept.
- Choosing a release or a nightly build.
- Default packages after a base upgrade.
