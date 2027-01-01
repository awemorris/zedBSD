# Boot, root storage and installation

Status: how-to; boot and root modes on x86, and installing amd64 UEFI PCs
with the graphical installer.

Start with the [build guide](build-from-source.md): install the toolchain and
accept the firmware licenses. The following disposable QEMU example builds a
BIOS amd64 image with a console login. Commands run in the repository root on
the host:

```sh
make -j8 PLATFORM=x86_64 VARIANT=bios CONFIG_GRAPHICAL_LOGIN=n disk
cp build/x86_64/hdd-image.img /tmp/zedbsd-trial.img
qemu-system-x86_64 -machine pc -m 512 -smp 4 \
  -drive file=/tmp/zedbsd-trial.img,format=raw,if=ide -boot c
```

Use an unused destination name if that temporary file already contains work.
The copy receives guest writes; the built image remains the reference. The
expected observation is loader/kernel progress followed by init and `login:`.
This IDE example verifies boot/root operation, not USB or NVMe transport.
The default amd64 image boots by UEFI only; QEMU then needs the OVMF firmware
and a disposable writable copy of its variables file. PC-98 requires the
`pc9821` QEMU fork and its own image (`PLATFORM=pc9821`), not this PC machine
command.

## What the loader selects

| Path | Configuration and kernel selection |
| --- | --- |
| PC/AT i386 BIOS | PBR → BOOTZBSD.EXE → payload FAT `/zedbsd.cfg` |
| PC-98 BIOS | PBR → BOOTZBSD.EXE → payload FAT `/BOOTZBSD.CFG` |
| amd64 BIOS | PBR → BOOTZBSD.EXE → payload FAT `/zedbsd.cfg` |
| amd64 UEFI | BOOTX64.EFI → same-physical-disk FAT configuration discovery |

Exactly one `kernel=` directive selects the kernel, as a path relative to the
chosen configuration filesystem. On amd64 UEFI the path may instead carry the
`rootpart:` prefix, which names an absolute path on the UFS root partition
that `rootpart=PARTUUID=` selects (`kernel=rootpart:/boot/vmunix`); `logo=`
takes the same prefix. The BIOS loaders do not read UFS and stop on such a
path. Remaining lines become kernel parameters. A missing configuration, an
invalid kernel or an over-limit record is shown, and no other kernel is started
by itself: a BIOS loader stops, and the amd64 UEFI loader uses the settings
before the current ones (`zedbsd.bak`) when `zedbsd.cfg` cannot be used, or,
when no settings on the boot volume can be used, the copy of them that a zedBSD
partition keeps. Otherwise it shows a
[failure screen](#when-the-system-does-not-start). UEFI
LoadOptions does not replace the configuration file. See the exact
[parameter contract](../specs/kernel-boot-parameters.md).

UEFI may execute the loader from an ESP while reading configuration and kernel
from another FAT partition; the amd64 UEFI image does so, with only the loader
on the ESP and `zedbsd.cfg` and a copy of the kernel (`vmunix`) on a
FAT32 partition of the Basic Data type labelled `BOOT`. Its `zedbsd.cfg` starts
the kernel in `/boot/vmunix` of the image's UFS root
(`kernel=rootpart:/boot/vmunix`, with `rootpart=PARTUUID=` naming the root), so
a kernel `sysinst` installs on the stick is the one started; changing the line to
`kernel=vmunix` starts the FAT's copy, which the stick keeps as it was written.
The bios and hybrid images start the FAT's `vmunix`. A system the installer
installed has the loader and `zedbsd.cfg` on its ESP and the kernel in
`/boot` of its UFS root. The FAT the configuration came from is
`boot0` and is shown at `/boot/boot0`; the ESP the firmware started the loader
from is shown at `/boot/efi` (the same mount twice when one partition is both).
After boot, inspect:

```sh
sysctl kern.boot.firmware_partition
sysctl kern.boot.config_partition
sysctl kern.boot.config_matches
```

The [provenance reference](../specs/kernel-boot-parameters.md) explains PARTUUID,
`unavailable` and ambiguity. `boot0` is a kernel boot-filesystem selection;
it is not proof of which ESP firmware used. The UEFI loader looks for
`zedbsd.cfg` first on the partition it was loaded from, then on the disk's
other FAT volumes in the firmware's order, and uses the first it finds (only
when no volume has one does it look for `zedbsd.bak`). A
system the installer installed has its own on its own ESP, so two of them on one
disk each start their own, chosen in the firmware's boot menu. A medium whose
loader and configuration are on different partitions, such as a written disk
image, can find the configuration of a system installed beside it first when
the firmware lists that ESP earlier.

## The first screen and the menu

This section and the next four describe the amd64 UEFI loader. The BIOS and
riscv64 loaders have no first screen, menu, boot keys or saved settings.

Before it reads the kernel, the loader shows a white screen with the machine and
`Boot device: disk0:N  File and args:`. A usual start names nothing more; a start
that is not usual (one-time settings, a trial, the settings before, a boot key)
names the kernel and the parameters. Press nothing and the system starts after
1.5 seconds, saying `Evaluating: boot` first. **Any key** opens the command line (the
`ok` prompt), where `menu` shows the boot menu; a key typed before the screen is
up does nothing. Space with Ctrl, Shift or Alt held does not open it: that is how
the keys below are pressed. `menu.wait=N` in `zedbsd.cfg` sets 0 to 30 seconds. With
`menu.wait=0` the screen is shown and the system starts at once (with
`logo=firmware` nothing is shown): press Control-C while the loader starts, just
after the machine is turned on, for the command line.

The menu has **Start zedBSD**, **Choose what to start** (kernel, system image,
data image and options), **Recovery**, **Command line** (the `ok` prompt;
`help` lists its words), **Start another system**, **Firmware settings**,
**Restart** and **Turn off**. Nothing on the disk changes unless you save. When
no key is typed on the command line or in the menu for 60 seconds, the system
starts. Escape moves
between the main screen and the command line.

Three keys change one start without the menu. Turn the machine on, hold the
key and tap Space:

| Held | This start |
| --- | --- |
| Ctrl | shows the kernel's messages, and keeps the report of a panic on the screen |
| Shift | logs in on the console |
| Alt | starts the kernel before (`.old` added to the name in `kernel=`) |

## Changing the settings for one start and for good

For **one start**, open **Choose what to start**, change what you want and take
**Start once**. At the `ok` prompt, `boot` takes the same changes:

```text
boot console kmsg=console
```

`console` is short for `login=console`, a login on the console, and may stand
anywhere on the line.

For **good**, make the changes, take **Save and start** and confirm it. At the
prompt, use `setenv NAME VALUE` and then `save`. The loader writes `zedtry.cfg`
on the boot volume and starts it once:

- when that start reaches the login, the service `boot_confirm` makes it
  `zedbsd.cfg` and keeps the file of before as `zedbsd.bak`;
- when it does not (it stops, or you switch the machine off), the next start
  uses the settings from before and says so.

Reaching the login means that the login screen or a desktop has been on the
display for five seconds or, on a console start, that somebody logged in on the
console. A login over the network does not count: on a machine you reach only
that way, log in after the start and run `bootconfirm -y` as root to keep the
new settings, or `bootconfirm -n` to drop them. See
[`bootconfirm(8)`](../../userland/base/bootconfirm/bootconfirm.8).

You can also edit `/boot/boot0/zedbsd.cfg` as root: one `name=value` on each
line, with no blanks and no comments. Copy it to `zedbsd.bak` first; the loader
uses that file when `zedbsd.cfg` cannot be used. A `zedbsd.bad` there is a
`zedbsd.cfg` that could not be used and was replaced. `/boot/zedbsd.cfg` on the
root partition is a copy that `boot_confirm` keeps; editing it normally has no
effect, as the loader reads the files on the boot volume. Only when none of
them can be used does the loader start the copy, when exactly one zedBSD
partition of the disk holds one that names it as the root (`rootpart=PARTUUID=`),
and the screen says so.

## When the system does not start

Work down this list:

1. Switch the machine off and on. Saved settings that did not reach the login
   are not used again: the next start uses the ones before.
2. After a kernel replacement or upgrade, hold **Alt** to start the kernel
   before (`/boot/vmunix.old`). When that works, put it back as
   [the kernel](#replacing-the-kernel-of-an-installed-system).
3. Open the menu and change one start: another kernel, **Show kernel
   messages** or **Text login, no desktop** under **Options**, or **Start with
   the settings before**. Holding **Ctrl** shows the kernel's messages up to
   the stop.
4. Start the [recovery system](#recovery).

When the loader itself cannot start the system (no usable settings and no
usable copy of them, a missing kernel or root partition, a `video=` mode the
screen does not have), it shows **zedBSD could not be started** with the reason
and offers, where they exist, **Start the kernel before** and **Start with the
settings before**, and always **Choose what to start**, **Recovery**, **Command
line** and **Restart**. It waits there. When the start was the one-time
`zedonce.cfg`, it restarts with the usual settings after 60 seconds unless a
key is pressed.

For a shell in place of init for one start, type `boot init=/bin/sh` at the
`ok` prompt. It asks for no password.

## Recovery

**Recovery** in the menu starts a system image from the boot volume (on an
installed system, the EFI partition) with a text console and a root shell that
asks for no password. The installed system is not used and stays as it is. It
works only when the files are already there, and neither the built images nor
the installer put them there. The loader looks at the top of the boot volume
for:

| File | What it is |
| --- | --- |
| `rootfs-VERSION.img` | a UFS image of a zedBSD root tree |
| `vmunix-VERSION` | the kernel of the same version |
| `data.img` | the data image that keeps what the recovery system writes |

The two `VERSION` parts must be the same (`rootfs.img` with `vmunix` also
counts, and `data-recovery.img` is taken before `data.img`). Prepare them on
the build host after an image build. The image build's root file system is
`build/x86_64/x86_64-native-root-SIZEm.ufs`, where `SIZE` is `ROOT_MIB`, and
its kernel is `build/x86_64/vmunix`; copy them under the names above. The three
files must fit on the boot volume: build with a small `ROOT_MIB`. The boot
volume is the EFI partition, 512 MiB, on an installed system, and the `BOOT`
partition, 256 MiB (`BOOT_MIB`), on a built image, which is too small for a
large root tree.

```sh
cp build/x86_64/x86_64-native-root-SIZEm.ufs rootfs-VERSION.img
cp build/x86_64/vmunix vmunix-VERSION
```

The data image holds the overlay's journal, so make it with the tool, not with
`mkfs` alone:

```sh
python3 mk/tools/make-data-image.py --backend build/x86_64/zedimage-host \
    --size-mib 64 --output data.img
```

Then, on the running system, copy the three files as root:

```sh
cp rootfs-VERSION.img vmunix-VERSION data.img /boot/boot0/
sync
```

Choose **Recovery** and the system image in the menu. The loader does not start
it by itself when the installed system fails.

The recovery shell is the first program and no init runs, so `reboot` and
`shutdown` do not work there. To leave it, run `sync`, then switch the machine
off and on. The next start is the usual one. What was written in the recovery
system stays in the data image for the next recovery start.

## Starting another system

**Start another system** in the menu lists what the firmware knows how to
start. The machine restarts and starts the one you choose, this time only; the
boot order is not changed. The row is there only when the firmware has another
entry. **Firmware settings** restarts into the firmware's setup, where the
order itself can be changed. An installed zedBSD on another disk or EFI
partition is also chosen in the firmware's own boot menu.

## File-backed overlay root

The images the x86_64 build makes have a native UFS root (below). An overlay
root is a configuration you set up by placing the image files yourself: it
names a lower root image, a writable data image and a swap file, for example
with these lines in addition to the `kernel=` directive:

```text
overlay-root=rootfs.img
overlay-data=data.img
swap0=swapfile
```

The loader qualifies those relative file values with its selected `boot0`.
The kernel privately mounts boot filesystems, attaches the lower image read-only
and upper image read-write, then mounts the overlay as `/`. Both root and data
are required; neither an ephemeral upper nor automatic filename detection is
implied. Aliasing, recursion and conflicting root selectors are errors.

Persistence belongs to `data.img` and the containing medium, not to the
immutable lower image. Do not format or replace an active data/swap backing
file. [mkfs/mkswap](../specs/block-and-storage.md) take reserved regular
files in their image mode, and have block-device modes for inactive
partitions. Partition creation is owned by
[diskpart](../specs/block-and-storage.md). `--verify-pristine` is
read-only but intentionally rejects a previously used filesystem or swap
payload, even if it is otherwise valid.

## Native root

An already prepared, bootable filesystem can instead be selected explicitly:

```text
rootpart=PARTUUID=01234567-01
init=/sbin/init
```

The selector here is an example MBR partition identifier; substitute the
uniquely resolved identity of the prepared root, not its device enumeration
order. Remove both overlay directives when using `rootpart`. The selected
filesystem must contain the target programs, loader-compatible kernel/config
arrangement and required runtime files. Formatting an empty UFS image alone
does not populate a bootable root. The supported filesystem is the single
64-bit `ufs` implementation, with no selectable UFS1 alternative.

The [installer](#install-zedbsd-with-the-installer) populates this native root,
selects it by a GPT PARTUUID it generates, and keeps the kernel in its `/boot`;
its swap is a swap partition, selected by `swap0=PARTUUID=`. A system set up by
hand may instead use a `/swapfile` on the UFS root with an `/etc/fstab` entry
that normal startup activates after mounting root.

### Sizing swap

zedBSD assumes that swap is large enough. The kernel does not overcommit:
every private mapping is charged when it is made, against a commit limit of
about the physical memory free at boot, less 256 KiB, plus the swap. An
ordinary user cannot commit all of it: a reserve for the superuser and a share
for the kernel's small allocations (16 to 64 MiB) are kept back, and `sysctl
vm.commit` shows what is left as `available=` on its `vm.commit.swappable`
line, which does not print the kernel's share by itself. A
machine that runs out of commit is a machine whose swap is too small; the fix
is more swap, not a change to the programs.

What a process is charged, in full when it starts or maps, whether or not the
pages are ever touched:

- its main stack: the soft `RLIMIT_STACK`, but at least 8 MiB and at most
  64 MiB (a shell started with `ulimit -s unlimited` makes every child take
  64 MiB);
- each `pthread` stack, 1 MiB by default;
- its heap, data and every other anonymous mapping.

The pages themselves are taken from physical memory only when a program first
touches them, and a page that is not in use goes out to swap like any other
private page. A stack that is mostly untouched costs commit, not memory.

As a guide, take swap of at least

    (processes x main stack + threads x 1 MiB + anonymous working set) - RAM

For example 400 processes with the default 8 MiB stack charge 3.2 GiB for the
main stacks alone. The installer makes a 16 GiB swap partition, which is enough
for such a machine.

When the commit limit is reached, `exec`, `fork` and `mmap` fail with `ENOMEM`;
processes that are already running are not killed because of it. Read the
limit, the bytes committed and the bytes available with `sysctl vm.commit`.
`swapoff` is refused with `ENOMEM` while the bytes committed exceed what is
left of the limit once that swap is gone.

### Replacing the kernel of an installed system

The loader reads the kernel from the UFS root without replaying the journal,
so the new kernel must be written to its final place on the disk before the
next boot. Keep the old kernel as `/boot/vmunix.old`, copy the new one under
another name, flush it, rename it over the old one and synchronize:

```sh
cp /boot/vmunix /boot/vmunix.old
cp vmunix.new /boot/vmunix.tmp
sync
mv /boot/vmunix.tmp /boot/vmunix
sync
```

If the new kernel does not start, hold **Alt** at start to run the old one once,
or choose it in **Choose what to start**, **Kernel**, which lists the `vmunix`
files of the boot volume and of the zedBSD partitions' `/boot`. Keep a recovery
medium too. A kernel kept under its own name, such as `/boot/vmunix-1.2`, can
be made the usual one with **Save and start**; `sysinst upgrade` still writes
`/boot/vmunix`, which is then not the kernel that starts.

## Mount paths

Public mount/unmount calls resolve existing directory paths using the caller's
root and working directory, including nested paths and symbolic links. Both
require superuser authority. A child mount or an open file keeps its mount
busy; an ordinary directory is not an unmount target.

If a removable UFS medium has already been lost, ordinary `umount` preserves its
failed synchronization result. Root can use `umount -f /mount/point` to explicitly
discard that revoked attachment. This requires all files, mappings and working
directories on it to be released; root, bind mounts and unsupported filesystems
are refused, as is a still-live medium. Success reports local disposal, not saved
data. Physical buffers and replacement-media publication remain owned by disk
retirement after all old-device users are gone.

Populated tmpfs unmount reclaims its directory entries and data after all
users close; it does not require empty directories. A failed busy/sync/prepare
check preserves the contents for retry.

## USB trial and installation boundary

A prepared USB boot medium, such as the ordinary amd64 image, can be selected
through the machine's firmware boot menu. Match the image's BIOS/UEFI Variant to the firmware path and retain
a separate recovery boot medium. This guide intentionally has no raw-device
write command: image creation, destructive media preparation and installing
onto an existing disk have different effects. Read-only
[diskpart/blkid output](../specs/block-and-storage.md) helps establish
device identity before any separately authorized media preparation.

Shut down through `halt`; wait for completed shutdown before removing the
medium. A failed storage sync or controller quiesce is an error to
investigate, not permission to report a clean halt.

## Install zedBSD with the installer

The installer is a Keiland application in the ordinary amd64 UEFI image. It
downloads the system from zedBSD's published releases on GitHub and installs
it on an amd64 PC that has UEFI and ACPI and was started through UEFI.
BIOS, PC-98 and other architectures have no installer. It installs to a
writable physical disk the kernel registers: NVMe (also behind Intel VMD),
SATA, or USB Mass Storage, with 512-byte or 4096-byte logical sectors.
The [installer reference](../specs/installer.md) defines the release it
downloads, the screens and the helper `installer-helper` exactly.

### Before you start

- Start the PC from the ordinary image (for example written to a USB drive)
  through the firmware's UEFI boot entry, and log in to the desktop.
- Connect the PC to a network that reaches GitHub (Settings, Network). The
  installer downloads the system while it runs; without the network it can
  only say that the releases could not be reached.
- The person at the desktop must be an administrator (a member of `wheel`), as
  the image's own user is: the installer runs as root once you allow it.

### Install

1. Back up anything on the target disk that you want to keep.
2. Open **Installer** from App Home (or run `klsudo installer` in a terminal).
   On a system that runs from a removable disk (the USB drive), the Welcome
   of the first login also offers **Install to this PC**, which starts the
   same installer.
   The screen darkens and the desktop asks whether the installer may run as
   the administrator. Check that the request is the installer's, then press
   **Allow**. The installer's title bar shows `Administrator:`; every program
   it starts to read and write disks runs as root without asking again.
3. **Welcome**: read the warning, then **Next**. If the PC was not started
   through UEFI, the screen says so and the installer does not continue.
4. **Release**: the published releases of zedBSD for this PC, the newest
   first and chosen. Pre-releases (such as nightly builds) and drafts are not
   offered. Choose one and press **Next**: the installer downloads that
   release's system and checks it against the SHA-256 GitHub gives for it. A
   download that does not match is not used, and the screen says so. When no
   release has been published yet, or the releases cannot be reached, the
   screen says which; **Try again** (or **Look again**) asks once more.
5. **Disk**: choose the target disk. Disks the running system uses (the USB
   drive itself, its boot FAT, its swap), read-only disks, file-backed disks
   and disks too small are shown greyed with the reason. **Reload** reads the
   disks again after plugging one in. Names such as `nvme0n1` and `sda` are
   not persistent: check the kind and size.
6. **How to use the disk**: choose one:
   - **Use the whole disk** erases every partition, which the screen lists.
     The installer makes a 512 MiB ESP, a swap partition of 16 GiB
     (whatever the memory size, because the kernel does not overcommit
     memory) and a UFS root
     on the rest.
   - **Use free space on the disk** keeps the partitions there are (another
     system included) and makes the same three partitions in a free space. It
     is offered on a disk with a GPT that `diskpart` can edit.
   A disk whose partition table cannot be read is shown as **damaged**, with no
   partitions, although another system or data may still be on it. Only the
   whole disk can be used; the screen warns in red, and on **Confirm** you agree
   to erase the disk and anything still on it. Before that, `diskpart repair
   DISK` in a terminal shows whether the table can be repaired from one of its
   two copies.
7. With **Use free space on the disk**, the **Free space** screen lists the
   partitions and the free spaces in the disk's order:
   - Select a free space and give the size: **Use all**, **Use half**, or type
     it (such as `100 GiB`). The ESP takes 512 MiB, the swap partition 16 GiB
     and the root the rest, so a space is shown as **Too small** unless it
     holds those two and the base system with 1 GiB to spare.
   - To make room, select a partition and press **Delete partition** (it asks
     first); its room joins the free space beside it. **Keep partition** takes
     the mark back. A partition of the target disk that is mounted (for example
     by Files) is unmounted before the write.
   - The disk's table holds at most 16 partitions, the three new ones included.
   - Another zedBSD on the disk stays; start it from the firmware's boot menu.

   Nothing is written here, and nothing is written at all before you press
   **Install** on **Confirm**.
8. **Install**: choose what to install. Base System is required. Keiland
   Desktop and Firmware are on; leaving either out asks first (without the
   desktop the system has only the console login; without firmware some Wi-Fi
   and GPU devices may not work). Firmware is installed only after accepting
   the licences that **Read the licences** shows. Packages: OpenSSH, OpenSSL with CA
   certificates and Fonts are on; Clang, GTK4, libavcodec, curl, Python and
   the other packages are off. What a choice depends on is added and shown
   greyed. The page shows the total size against the root's room.
9. **User**: the login name, its display name and password, the root
   password, automatic login (on by default, off without the desktop) and the
   hostname (default `zedbsd`). The user is an administrator (groups `wheel`
   and `network`).
10. **Confirm**: check the disk, the partitions made and, in red, those erased
    or deleted, how many stay, where the loader goes, what is installed and the
    user. To use the whole disk, agree that it is erased; when partitions are
    to be deleted, agree to delete them. **Install** asks once more and starts
    writing.
11. **Progress**: do not turn the PC off or restart it. **Cancel** stops at the
    end of the current step (or between files while unpacking).
12. **Finished**: it says how to start the installed system. Remove the USB
    drive and restart. The loader is `\EFI\BOOT\BOOTX64.EFI` on the new ESP.
    The installer adds a `zedBSD` boot entry first in the boot order, so the
    restart starts zedBSD; the entries of other systems stay and can be chosen
    in the firmware's boot menu, and the firmware's settings or `efiboot order`
    can restore the order. If the entry could not be added, or something else
    starts, choose the installed disk (or that loader) in the firmware's boot
    menu. Until the USB drive is removed the firmware may start from it again.

The installed system starts from its own disk alone. It logs in to the desktop
automatically when that was chosen, and otherwise shows `login:`; log in with
the name and password you chose. Check the root and swap:

```sh
mount
sysctl kern.boot.config_partition
cat /boot/boot0/zedbsd.cfg /etc/fstab
```

`/` is the UFS root and the configuration partition is the target disk's ESP.
The configuration names the root and the swap partition by PARTUUID. OpenSSH,
when installed, refuses root logins.

### Cancel, failure and starting over

Nothing is written to the disk until **Install** is pressed on **Confirm**.
Every screen's **Cancel**, after a question, and any failure lead to the failure
screen. It names the step and the reason and says what the disk holds now: not
changed, or the table written and partitions formatted. The `zedbsd.cfg` is
written last, so a target whose installation did not finish does not boot.
Nothing is rolled back, and deleted partitions are gone. **Start over** reads
the disks again; the partitions an unfinished installation made can be deleted
on the **Free space** screen, or the whole disk used.

When the table was written but the kernel could not reload it (a partition of
the target disk was in use), the new partitions cannot be used until a
restart. Restart from the USB drive and start over.

### Tools for manual work

The installer's work is done by base tools you can also use as root:
[`diskpart`](../specs/block-and-storage.md) for GPT tables,
[`mkfs` and `mkswap`](../specs/block-and-storage.md) for FAT32, native UFS
and swap partitions, and [`efiboot`](../specs/installer.md#6-efiboot) for
UEFI boot entries. Each destructive command asks for the exact phrase that names
the device and its registration. The installer only makes new partitions; to use
an existing partition as a root or swap area, prepare it with these tools.

## Kernel image placement (amd64 UEFI)

`vmunix` is linked for physical 2 MiB, but firmware may already own memory
there (OVMF keeps its own data from 8 MiB, so a kernel image larger than about
6 MiB no longer fits). The UEFI loader therefore places the image at the linked
address when that is free and otherwise at the lowest 2 MiB-aligned run of
conventional memory below 1 GiB that holds it; the HAL maps the fixed virtual
range onto whichever physical range was used. The loader prints
`loader: kernel link`, `loader: kernel size` and `loader: kernel load` (plus
`loader: the kernel is relocated away from the linked address` when moved), and the
HAL logs `hal: kernel image link=... load=...` (shown on the screen with `kmsg.debug=hal`).
The optional `kernel_phys=` line in `zedbsd.cfg` controls the choice:

| Value | Effect |
|---|---|
| `auto` (default) | linked address first, otherwise the lowest free aligned run |
| `link` | linked address only; fails with `Place kernel` when it is busy (the historical behaviour) |
| `0x...` | that 2 MiB-aligned physical address only, e.g. `kernel_phys=0x2000000` to exercise relocation |

When placement fails the loader lists the firmware memory descriptors below
1 GiB (`loader: kernel map t=<type> <start> +<pages>`). The BIOS loader always
loads at the linked address and ignores this setting.

## Failure diagnosis

[When the system does not start](#when-the-system-does-not-start) has the steps
for the amd64 UEFI loader. The causes:

- No loader under SeaBIOS: check whether the image is UEFI-only.
- A graphical boot (quiet kernel messages) that stops before the login:
  on amd64 UEFI, power on and hold Ctrl and Shift while tapping Space until
  kernel messages scroll. That one boot shows the kernel's messages on the
  console and logs in on the console, so the last message before the stop
  stays on the screen. Ctrl alone keeps the graphical login, Shift alone keeps
  the logo, and Alt starts the kernel before. `zedbsd.cfg` is not changed. See
  [kernel boot parameters](../specs/kernel-boot-parameters.md#8-boot-keys-amd64-uefi), section 8.
- Configuration or kernel error before the kernel banner: inspect the selected
  FAT file, exact path, required directive and firmware path. The UEFI loader's
  failure screen names the cause.
- `loader: kernel UFS <reason>` before the kernel banner: the UEFI loader could
  not read a `rootpart:` path. `duplicate PARTUUID` means another attached disk
  has a partition with the root's PARTUUID (for example a copy of the
  installed disk): detach it. Other reasons name a missing root partition, an
  unreadable UFS volume or a missing `/boot/vmunix`; hold Alt or take
  **Start the kernel before**, or start the recovery system and inspect the
  installed root.
- Root-selection failure: check the complete parameter record, unique selectors,
  both overlay files and absence of conflicting `rootpart`.
- Init failure: check the target executable and ABI. `boot init=/bin/sh` at the
  `ok` prompt, or the recovery system, gives a shell; neither is taken
  automatically.
- A boot-device or storage error: retain the console log and test a disposable
  copy with the matching controller. Do not repair by formatting the live root.
