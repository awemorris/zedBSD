# zedBSD x64 UEFI loader

`BOOTX64.EFI` is a freestanding fallback-path application.  It searches the
FAT16/FAT32 filesystems on the physical disk from which firmware loaded it for
root `/zedbsd.cfg`; the loaded filesystem is considered first and remaining
handles retain firmware order.  Multiple matches produce a warning and use the
first match.  Filesystems on other disks are ignored.  When there is no match
(no `zedbsd.cfg`, and no confirmed trial or `zedbsd.bak` in its place), the
filesystem the loader was loaded from is taken, and unless a copy of the
settings is found on a zedBSD partition (below), the failure screen says that
there is no `zedbsd.cfg`.

**The copy on the zedBSD partition.** When no file of that volume can be booted
(no valid `zedbsd.cfg`, no confirmed `zedtry.cfg` and no valid `zedbsd.bak`),
the loader looks on the zedBSD (UFS) partitions of its own disk for the copy of
the usual settings that `bootconfirm(8)` keeps there as `/boot/zedbsd.cfg`.  A
copy counts when it passes the checks of a `zedbsd.cfg` and its
`rootpart=PARTUUID=` names the partition it is on, so a copy brought over from
another system is not taken.  A partition that cannot be mounted, or whose copy
cannot be read, is not counted.  When exactly one copy counts and the table of
the disk's partitions could be read whole, it is booted: the first screen says
`zedbsd.cfg cannot be used. Its copy on the zedBSD partition is used.` and
waits at least 10 s, and the boot menu says it too.  Otherwise the failure
screen is shown.  The partitions are read for this only in that case, nothing is
written, and the files on the boot volume are not repaired; saving settings in
the boot menu makes a new `zedbsd.cfg` once they reach the login.

The selected file uses the common bounded configuration grammar.  Its single
`kernel=` value is a safe relative path on that same FAT; remaining lines form
the kernel-parameter record.  The loader synthesizes a missing `boot0=` from
the selected FAT UUID and normalizes relative overlay/data/swap files.  It
does not consume UEFI LoadOptions and has no fixed-kernel or embedded-parameter
fallback.

Before it reads the kernel, the loader shows its first screen: white, with the
mark and lines on the machine (its maker and product from SMBIOS, the
processor, the loader's version, the memory and the first Ethernet address,
each only when it can be read), then `Boot device: disk0:N  File and args: `
(or the partition's `PARTUUID=` when the root cannot be opened) with the cursor
after it.  A usual start, `zedbsd.cfg` as it is, names nothing after it.  A start
that is not usual names the kernel's path and the parameters (`boot0=` and
`rootpart=` left out): settings for one start, a trial, the settings before or a
root's copy, and a boot key that changed something.

It waits `menu.wait=` seconds (0 to 30, 1.5 without the line; the line is not
passed to the kernel).  Any key in the wait, a byte of a serial console too,
opens the command line under an empty row, at the prompt `ok`; the key is not
typed there.  A modifier held alone is no key, and nor is Space with a modifier
held, which only carries the boot keys (below).  Every key typed before the
screen is drawn whole is dropped, as it may be left from the firmware's own
menu; the modifiers held then are still boot keys (below), and the modifiers of
the key that opens the command line are not.

When the time runs out, the row under it says the start as the command line
would be told it: `Evaluating: boot`, followed by the kernel when it is not the
usual one, by `console` for a console login and by the other words that differ
from the settings, cut at the screen's columns.  Then the loader blacks the
screen, draws the logo and reads the kernel.  A boot that shows the kernel's
messages (no `kmsg=quiet`) with no `logo=`, on a screen that holds at least 80
columns and 24 rows of the characters, keeps the screen instead: only the
cursor goes, and the loader leaves the characters in the bootstrap block, under
which the kernel goes on writing.  The command line's rows stay the same way
when what boots was typed there, which says no `Evaluating` line; a start from
the menu's picture blacks the screen.  A start that still fails with such a
screen up clears it before the firmware's text says why.

With `kmsg=console` (written, or added by Ctrl) on such a boot, the loader's
text kept back is written under the first screen's rows in the same characters,
and its later text follows: a long line goes on in the next row, the bottom row
moves everything up by one, and the mark goes when the rows first move.  The
firmware's console would draw over that screen, so the loader does not call it
there; it writes the same words to each serial console that is in the
firmware's console list (a text output marked `ConsoleOutDevice` on a serial
line), and a second screen shows none of this text.  When such a start fails,
the screen is cleared and its rows are written again on the firmware's console
before the reason (a serial console then has those lines twice).  Where the
screen is not kept (a small screen, a `logo=`), or has no storage for a row,
`kmsg=console` writes on the firmware's console over a black screen.

With `menu.wait=0` the first screen is drawn with its `Evaluating` line and the
start goes on at once; with `logo=firmware` nothing is drawn, so that the
firmware's picture stays.  No key is waited for: the command line opens only
when Control-C was typed while the loader ran, and then the Ctrl of that
Control-C is no boot key.  A notice, that `zedbsd.bak` is booted or that
`zedonce.cfg` is rejected, is shown on the screen, which then waits at least
10 s even with `menu.wait=0`; settings saved that did not reach the login are
told without a longer wait.  In the menu, Escape on the main screen opens the
command line; the first screen is shown once a start.  When no key at all is
typed on the command line or in the menu for 60 s, the settings that would have
started are booted. Where the screen cannot be drawn (no GOP, a
GOP smaller than 640x400 or without `Blt`, no `Stall`), nothing is shown and no
key is waited for, but a notice with a time of its own holds the console's text
for it.

The command line is rows of text on the white screen, below what the first
screen showed, at the prompt `ok`.  Its words are a small Forth; the loader's
commands are `boot`, `printenv`, `setenv`, `unsetenv`, `set-default`,
`set-defaults`, `before`, `save`, `dir`, `probe-scsi`, `probe-scsi-all`,
`partitions`, `show-disks`, `devalias`, `show-devs`, `banner`, `menu`,
`reset-all`, `power-off`, `words` and `help`.  `boot [DEVICE] [FILE]
[console] [NAME=VALUE ...]` starts with changes for that start only, a device
being `diskK:N`, an image `disk0:E,NAME` or a device path of `show-devs`.  The
word `console`, which may stand anywhere, logs in on the console
(`login=console`); of it and a typed `login=` the later one wins, and a file of
that name is typed with its path, as `/boot/console`.  A long
answer stops at each page (`More`), Escape stops a command that runs, and the
line is edited with the Control letters as well as the arrow keys; `menu`, or
Escape at the prompt, goes to the menu, and the output and the typed line are
there when the command line is opened again.  A start asked for here that fails comes back to the prompt with the
reason, its settings as before.  Nothing typed here is written to the disk;
only `save` leads to the Save screen, which writes once it is confirmed (below,
"Saved settings").
The command line's memory and the list of files are taken when a menu is
first opened and kept; a usual start takes none, and without that memory there
is no menu.

The disks are the whole block devices the firmware knows, the loader's own
first, with their partitions; the table is read when a command first needs
it, and again by each list typed without a disk.  `dir diskK:N[,PATH]` lists a
directory, of a FAT volume through the firmware and of a zedBSD UFS one through
the loader's reader.  A zedBSD partition of another disk can be the root: it is
named to the kernel by its PARTUUID, and the kernel is still read from the
loader's disk.  To read all of this the loader uses the firmware's Block I/O,
device paths, file system and disk information, and, for a disk's model, one
ATA or SCSI identification through the disk information protocol or an NVMe
Identify.  Reading them writes no disk, resets no device and disconnects no
driver;
only `probe-scsi` and `probe-scsi-all` connect drivers to the devices again,
as is done once when the menu first looks for the boot disk's partitions.

A boot that cannot go on for want of usable settings or a kernel (no usable
configuration, a missing `video=` mode, a missing or unusable kernel or zedBSD
partition) shows the failure screen: the boot menu with the reason at its top,
from which another kernel or other settings can be started, or the machine
restarted.  It waits for a choice and starts and writes nothing by itself.
Where they exist it offers "Start the kernel before" (`/boot/vmunix.old` of the
partition that was tried) and "Start with the settings before" (`zedbsd.bak`).
A start from it that fails shows it again.  Escape on it goes to the
menu's main screen, and Escape there leaves the menu: without a usable
configuration the failure screen comes back, and otherwise (a missing `video=`
mode, kernel or zedBSD partition) the command line opens.  Where the screen
cannot be drawn (no GOP, a GOP smaller than 640x400 or without `Blt`, no
memory), the loader stops with the name of the failed step and its status.
A start of the one-time configuration (below) is the exception, as it may be
tried from afar: when it fails, the failure screen counts down 60 seconds and
restarts the machine, which then starts with the usual settings.  Any key
ends the countdown for good.  Where the loader would stop, it restarts the
machine after 60 seconds as well.

Recovery can be chosen on the failure screen, and from the boot menu at any
start.  It boots a system image of the boot volume (`rootfs-VERSION.img`, with
its `vmunix-VERSION` and a data image) with a text console and a shell, from an
empty configuration.  The loader never chooses Recovery by itself.

Two tokens of the parameter lines are also the loader's.
`logo=PATH` names a binary PPM (P6, maximum value 255, at most 4096 pixels a
side, at most 16 MiB) on the same FAT; the loader fills the screen with the
colour of its top-left pixel, draws it in the middle, and from then on writes
no progress text (a failure is still shown).
`kmsg=quiet` makes the loader draw no progress blocks and enter the kernel
through the transition's quiet entry, which draws none either, so the logo
stays until the kernel takes the screen.  Both stay in the parameter record;
the kernel reads `kmsg=`, and `logo=` only to know that a quiet boot has a
logo to turn its ring of dots over.

`logo=firmware` is a reserved word, not a file name.  The loader reads no
file: the picture the firmware left on the screen (the maker's logo) is the
logo.  It asks for no splash size, so the picture stays unless `video=` or the
monitor's own size changes the GOP mode, which clears the screen.  Once the
first screen or the boot menu was shown, or text was held on the screen, the
screen under the boot is black instead.  The BIOS loader takes the word as a
file name; with no such file it draws nothing.

An image built with `CONFIG_BOOT_SPLASH=y` that starts by UEFI has
`kmsg=quiet`, `logo=firmware` and `menu.wait=0`, so no first screen draws over
the picture and the loader does not stop for a key (Control-C typed while it ran
still opens the command line); other images name no
logo, and a person adds `logo=` with a picture of their own.

A one-time configuration changes the next boot only.  When the volume that
holds `zedbsd.cfg` also holds `/zedonce.cfg` (a short 8.3 name, so every FAT
driver finds it), the loader reads it and deletes it through the firmware's
file protocol before it reads anything else, then boots it in place of
`zedbsd.cfg`.  It counts only when the delete succeeded: a file the firmware
could not delete (including the delete-failure warning) is ignored and
`zedbsd.cfg` is booted, so a one-time file is never booted twice.  A one-time
file that could not be read or that the parser rejects is deleted too, and
`zedbsd.cfg` is booted.  The file uses the same grammar as `zedbsd.cfg`
(`kernel=rootpart:...` included): one parameter on each line, no blank, TAB,
`#`, `;`, quote or backslash.  A line such as `panic.test=90 panic.wait=0`
(two parameters on one line, the form of `cmdline.txt`) is rejected, and the
whole file with it, the `kernel=` line included:

```text
kernel=rootpart:/boot/vmunix-pnc
panic.test=90
panic.wait=0
```

A rejected file shows `zedonce.cfg rejected: invalid-character (line N)` on
the console and on the first screen, which then waits at least 10 s before
`zedbsd.cfg` is booted, so the reason can be read.  A rejected `zedbsd.cfg`
is not booted; when no confirmed `zedtry.cfg`, no `zedbsd.bak` and no copy on a
zedBSD partition can take its place, the failure screen shows
`zedbsd.cfg cannot be used: REASON, line N.`
The next start, whether a reboot or a power cycle, reads `zedbsd.cfg` again, so
a kernel tried this way that stops the machine is left by switching it off and on.  The loader prints
`loader: zedonce.cfg is booted this time`, or the reason it was not used,
on its console.  When the boot menu is opened at such a start, "Start zedBSD"
and the end of its 60 seconds start the one-time configuration, and the menu
says so; what is chosen in the menu is made from `zedbsd.cfg`.  Once the
one-time configuration has failed, "Start zedBSD" and the command line opened
by leaving the menu start `zedbsd.cfg`.  From zedBSD, the volume with
`zedbsd.cfg` is mounted at `/boot/boot0`:
`cp test.cfg /boot/boot0/zedonce.cfg; sync; reboot`.

Three keys change one boot without editing the file.  The loader reads
the firmware's extended console input (`EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL`)
when it starts, asking for exposed modifier keys, again right after it parses
the configuration and while the first screen waits: each time it drains the key
queue and takes the modifier keys held at that moment from the key state the
input reports with an empty queue.  Ctrl held removes every
`kmsg=` and `logo=` token from the record and appends `panic.action=halt`
(unless the record has a `panic.action=`, which is kept, so that a panic leaves
its report on the screen instead of resetting the machine) and `kmsg=console`,
while the video mode is chosen as on any boot (below): Ctrl asks for no size of
its own.  Shift held removes every `login=` token
and appends `login=console`.  Alt held appends `.old` to the path of the
`kernel=` line, unless it ends so already, and leaves the record as it is: the
kernel before is booted (`/boot/vmunix.old` for `/boot/vmunix`, which
`sysinst upgrade` keeps).  Tokens are matched by whole name, removed before
appending (the kernel refuses a repeated known name), and an appended token
that would pass 3071 bytes is left out.  The rewrite
(`bootloader/common/boot-override.c`) runs before the logo and the video mode
are chosen.  The loader then prints `Boot: kernel messages (Ctrl)`,
`Boot: console login (Shift)`, `Boot: previous kernel (Alt)` and `loader:
parameter override <record>`; on screen they are best effort.  The way to press the keys is to hold the modifier and
tap Space repeatedly after power-on: a modifier with Space is reported by
every firmware with the extended input, a modifier alone only by firmware
that reports the held state or honours exposed modifiers.  See
`docs/specs/kernel-boot-parameters.md`, section "Boot keys (amd64 UEFI)".

The GOP mode is chosen once, after the boot keys, in this order.  A
`video=WIDTHxHEIGHT` token names a mode that must exist.  When it does not,
the current mode stays and the failure screen says so (a start chosen in the
boot menu is refused, and the menu stays).  Without it, the boot asks for the
monitor's size: the loader reads the monitor's EDID from
`EFI_EDID_ACTIVE_PROTOCOL`, or `EFI_EDID_DISCOVERED_PROTOCOL` when there is no
active one, on the GOP's handle (or the only EDID in the system, when the GOP
is the console's and carries none), and takes the active size of its preferred
timing (the first detailed timing descriptor of an EDID 1.x base block with a
valid checksum; an interlaced one is refused).  The mode of that size is set
when the firmware has it; otherwise the largest mode by area that fits inside
it, one of the monitor's aspect ratio winning a tie, so nothing is cut off.
When there is no EDID or no mode fits, a boot with a logo file wishes for
1920x1080 (1080x1920 on a portrait screen), and otherwise the firmware's mode
stays.  Only modes in a 32-bit RGB or BGR linear layout are taken.

A machine without a display may have no GOP, or a GOP whose mode the kernel
cannot use (no active mode, a pixel layout other than 32-bit RGB or BGR, or a
framebuffer the bootstrap tables cannot map), as a firmware does when no
monitor is connected.  The loader then boots without a framebuffer: it prints
`loader: no GOP; booting without a framebuffer`, chooses no mode (a `video=`
token is ignored), draws no logo and no progress blocks, maps no framebuffer,
and hands the kernel a version-eight handoff whose framebuffer flag is clear.
The kernel's console then falls back to the VGA text memory, which a machine
without a monitor does not show; it is reached over the network or a serial
port.

After validating and loading the configured restricted ELF64 kernel, the
loader captures a ZBL6 v2 memory map, exits boot services, installs private
four-level bootstrap page tables, and enters the kernel using the System V
AMD64 ABI.  Firmware disk services are not used after `ExitBootServices()`;
the kernel resolves the selected FAT and configured root through its native
storage drivers.

## Saved settings

The boot menu does not change `zedbsd.cfg`.  "Save and start" (and `save` at
the command line, through the same screen) writes the new settings to
`zedtry.cfg` on the configuration FAT, sets the volatile firmware variable
`ZedbsdBootTry` to the FNV-1a hash of its bytes, and boots them at once.  In
zedBSD the service `boot_confirm` (`bootconfirm(8)`) finds the variable.  When
that boot reaches the login it keeps `zedbsd.cfg` as `zedbsd.bak`, writes the
mark `zedtry.ok` (the hash in hexadecimal), copies the trial to `zedbsd.cfg`
and removes the mark and the trial.  The mark is the commit: the loader takes a
trial that `zedtry.ok` names in place of `zedbsd.cfg`, so a copy cut short does
no harm.  The variable does not outlive the boot (the loader removes it at
every start), so a trial that did not reach the login is not booted again, and
the next start says "The settings saved before did not start zedBSD. The usual
ones are used."

The loader chooses among the files in this order: a confirmed trial; then
`zedbsd.cfg`, unless a copy into it may have been cut short and `zedbsd.bak`
is good; then `zedbsd.bak`, with "zedbsd.cfg cannot be used. The settings
before it are used."; and when none of these can be used, the copy on the
zedBSD partition (above).  The rule for the files of the volume is `bootloader/common/boot-choice.c`, which
`bootconfirm` shares.  A save is refused, with the reason on the screen, while
an earlier one is not finished, when a file it needs cannot be read, when
`boot0=` names another partition and when the volume cannot be written or has
too little room.

## Recovery

The menu's "Recovery" lists the system images at the top of the configuration
FAT, `rootfs.img` and `rootfs-VERSION.img`.  Each needs a kernel of its version
(`vmunix-VERSION`, or `vmunix` for `rootfs.img`) and a data image
(`data-recovery.img`, else `data.img`, else the first `data-*.img`); a row that
lacks one says so and cannot be taken.  The loader boots the choice from a
configuration it makes in memory: the two images as the overlay root, the
kernel, `login=console`, `kmsg=console` and `init=/bin/sh`, which is a root
shell with no password.  Neither the image build nor the installer puts these
files there, and the loader never starts them by itself.

## What the loader writes

| Written | Where | When |
| --- | --- | --- |
| `zedtry.cfg` | configuration FAT | "Save and start"; deleted again when the trial cannot be marked |
| `zedonce.cfg`, deleted | configuration FAT | at the start that reads it |
| `ZedbsdBootTry` (volatile) | firmware variable, GUID `7a656442-5344-4b65-726e-656c30310001` | set by a save; removed at every start |
| `ZedbsdBootKernel` (volatile) | firmware variable, same GUID | at every start: the path of the kernel read |
| `BootNext` | global firmware variable | "Start another system"; removed again when the restart does not happen |
| `OsIndications` | global firmware variable | "Firmware settings" |

`zedbsd.cfg`, `zedbsd.bak`, `zedtry.ok` and `zedbsd.bad` are written from the
running system by `bootconfirm`, not by the loader.

# The riscv64 UEFI loader

`BOOTRISCV64.EFI` (`bootriscv64.c`, `riscv64/`) is the same kind of
fallback-path application for 64-bit RISC-V firmware (U-Boot's UEFI, edk2).
It reads `/zedbsd.cfg` from the volume it was loaded from only, with the same
grammar and the same synthesized `boot0=`, then the configured kernel and,
when the volume has one, `/root.img`, which the kernel takes as its initial
ramdisk.  It asks the firmware for the boot hart through
`RISCV_EFI_BOOT_PROTOCOL` (a firmware without it is refused), copies the
flattened device tree from the configuration table, fills the riscv64
handoff (`bootloader/include/riscv64-handoff.h`), exits boot services and
enters the kernel at its physical entry with translation off.  It builds no
page tables: the kernel builds its own.  It has no first screen, boot menu,
boot keys or saved settings, and passes `menu.` lines on to the kernel, which
skips them.

LLVM writes no PE/COFF object for RISC-V, so the loader is linked as a
position-independent ELF for address 0 (`riscv64/loader.ld`) that carries
only relative relocations.  `mk/platform-vf2/tools/make-bootriscv64.py`
puts a PE32+ header with two sections in front of its flat image, and the
entry (`riscv64/start.S`) applies the relocations for the address the
firmware loaded the image at.  `mk/platform-vf2/tools/check-bootriscv64.py`
checks the result.  The kernel placement contract is
`bootloader/include/riscv64-kernel-image.h`; `elf64.c` serves both machines.
