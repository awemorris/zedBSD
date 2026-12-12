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
| Package commands | `install`, `uninstall`, `list`, `search`, `info`, `which`, `verify` and the package side of `update` and `upgrade`: dependencies, manifests, the records of `/var/pkg/db`, the base ABI check ([base ABI](base-abi.md)). |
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
- `/var/db/sysinst/`: the record of the installed base, and the work area of
  an upgrade in progress.
- `/run/sysinst.lock`: the lock that keeps two writing commands apart.

## The image build

`make rootfs` builds `sysinst` for the build machine from the same sources
and runs it with `-c CONF -r ROOTFS install NAME...` against a file
repository of the default packages, so the root's tree and its records are
those an install on the target makes.

## To be written

- The command and option table, exit statuses and locking.
- The release format: separate kernel and root file system archives, and how
  the previous kernel is kept.
- Choosing a release or a nightly build.
- Default packages after a base upgrade.
