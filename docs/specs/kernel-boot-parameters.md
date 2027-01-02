# Kernel boot parameters

Status: specification

The kernel takes one text string of parameters from its loader. The parameters
select the boot filesystems, the root, the swap sources and PID 1, and set a
few options of drivers. The same parser serves the four x86 loaders (i386
PC/AT, i386 PC-98, amd64 legacy BIOS, amd64 UEFI) and every other
architecture that hands the kernel a parameter string. The parser and the
limits are in [`include/kern/boot.h`](../../include/kern/boot.h) and
[`src/kern/boot.c`](../../src/kern/boot.c).

## 1. Text format

The string is a sequence of ASCII `name=value` tokens separated by one or more
spaces. The loader passes it through the architecture handoff and the HAL
copies it into kernel storage before loader memory is released. The whole
string is at most 3071 bytes.

- Names and values are case-sensitive, except where a selector format (a
  UUID, for example) says otherwise.
- There is no quoting, no escape, no embedded whitespace and no empty value.
- A known name may occur once. A second occurrence is an error (`EEXIST`).
- An unknown name is ignored; the kernel logs how many it ignored and the
  first name. An older kernel therefore still boots with a newer parameter.
- A malformed known parameter, or a combination that is not allowed, stops
  the boot with a visible error.

The names the common parser knows:

```text
boot0= boot1= boot2= boot3=
rootpart= overlay-root= overlay-data=
swap0= swap1= swap2= swap3=
init=
kmsg= kmsg.debug= login=
mac0=
display= display.mode= i915.start= i915.debug= i915.gen9= xe.start= xe.debug=
xe.native= xe.mtl=
dc8200.zerocopy=
cpuperf= cpuperf.hwp= watchdog= watchdog.stop=
panic.action= panic.wait= panic.test=
file.limit=
logo=                  (the boot loader's; passed over unchecked)
uefi-runtime=          (the boot loader's; passed over unchecked)
cpus=                  (the arm64 and RISC-V HALs read it; passed over unchecked)
amd64.nmi-test=        (a kernel built with the NMI test reads it; passed over)
vf2.fb=                (the VisionFive 2 board code reads it; passed over)
desktop_balancer=      (only in a kernel built with the desktop thread balancer)
```

`logo=` belongs to the boot loader, which draws the picture it names
and leaves the token in the line it hands over. The x86_64 PC/AT HAL looks for
it there before it starts the ring of dots of a quiet boot
([section 7](#7-console-and-login)). The parser knows the name so that it is not
counted as unknown, and passes it over without checking it, keeping it or
refusing a second one.

`logo=firmware` is a reserved word of the amd64 UEFI loader, not a file name:
the loader reads no file and keeps the picture the firmware left on the screen
(the maker's logo) as the logo. It asks for no splash size, so the picture
stays unless `video=` or the monitor's own size changes the GOP mode, which
clears the screen; once the loader's first screen (section 8) or the boot menu
was shown, or text was written to the screen, the screen is black instead. A quiet boot turns its ring of dots over
it, as over any logo. The BIOS loaders take the word as a file name and, with
no such file, draw nothing.

`uefi-runtime=off` also belongs to the amd64 UEFI loader. It keeps the
firmware's runtime services where they are: the loader does not call
SetVirtualAddressMap, the handoff carries no runtime services, and the kernel
boots without UEFI variables (`efiboot` then reports the services as
unavailable). Any other value is ignored. It is the way out of a firmware whose
SetVirtualAddressMap stops the machine; the parser passes the token over as it
does `logo=`.

A driver, or the network stack when it starts, may also read further tokens
from the loader's raw line (`fpga.no-pl-wait=`, `pci.vmd=`, `usbhid.dump=`,
`hid.touch-log=`, `usb.timeout-test=`, `xe.safe=`,
and the tokens of [section 12](#12-network-and-tcp)); the parser
does not know them, does not check them, and counts them as unknown. The old
names `boot=`, `root=` and a singular `swap=` do not exist.

`cpus=N` caps the number of CPUs the arm64 and RISC-V kernels start; without it
every usable CPU is started. `vf2.fb=nocache` has the early console of the
VisionFive 2 draw without writing the processor's cache back, to find out
whether the display sees it.

`usb.timeout-test=1` is for testing the USB core. It replaces the time limit
of every USB transfer that has a completion callback and a limit with a
random time from 0 to 2 ms, so that the core thread which ends such
transfers runs against their submissions and completions all the time. The
kernel logs `usb: usb.timeout-test=1: every transfer time limit is 0 to 2 ms`
at start and
`usb: timeout: fired N rearmed N gone N failed N refused N` as the counts
grow. Network adapters that use such limits (USB CDC ECM and NCM) lose
frames under it. Any other value is ignored.

`amd64.nmi-test=SECONDS,ROUNDS` is read only by an amd64 kernel built with
`CONFIG_AMD64_NMI_TEST=y`; any other kernel passes it over. SECONDS (0 to 86400) is
the delay of the first round after the hook is armed and ROUNDS (1 to 1000) is
the number of rounds, one a second; a round is one NMI broadcast to every other CPU
(to itself on a machine with one CPU). The sender takes the round in its scheduler
tick and then waits in the tick, with interrupts off, for 150 to 749 microseconds
before it sends, a different wait for each round (150 plus 211 times the round
number, modulo 600). The ticks of all CPUs are timed from the same counter at the same
period, so an NMI sent at the start of a tick would find every receiver in its own
tick, in ring 0; the wait moves it out of that window so that user mode is hit too. The hook counts the NMIs each CPU receives, by
the ring they hit, and writes its lines to the kernel log (`dmesg`) from the
scheduler tick, never from the NMI. Without the parameter it writes nothing. The
lines are:

```text
amd64 nmi-test: armed, first round after 60 s, 20 rounds, tick tsc-deadline 1
amd64 nmi-test: round 1 of 20 sent from cpu 0 to 15 cpus at +150 us (error 0)
amd64 nmi-test: cpu 0 received 150 expected 150 ring0 120 ring3 30
amd64 nmi-test: done rounds 20 sent 20 errors 0 cpus 16 received 300 expected 300 ring0 250 ring3 50 result PASS
amd64 nmi-test: console kernel_putc 0xffffffff80123456 quiet 1
amd64 nmi-test: hal_printf probe
```

The hook arms at the first scheduler tick at which the timecounter can be read (the
timecounter is chosen some time after the first ticks), so the `armed` line appears a
little after the kernel's start. `not armed, the timecounter is unavailable` replaces
it when the parameter is valid but the counter stays unreadable for 30 seconds of
CPU 0's ticks. `tick tsc-deadline` is 1 when the arming CPU's tick is timed by the TSC-deadline mode.
A round line is written for each round sent; `+N us` is how long the sender waited
before it sent, and `error` is the code of the send, 0 when it went out. Two
seconds after the last round, one `cpu` line for each CPU shows the NMIs it received
against the NMIs it should have (every round sent by another CPU), and the `done`
line gives the totals and the result:

| Result | Meaning |
|---|---|
| `PASS` | Every CPU received what it should have, and some NMI hit ring 3. |
| `SEND-ERROR` | A send failed, or the CPUs' sent counts do not add up to ROUNDS. |
| `LOST` | Some CPU received fewer NMIs than expected. It wins over `EXTRA`. |
| `EXTRA` | Some CPU received more NMIs than expected, as when a platform NMI mixes in. |
| `NO-RING3` | The counts are right but no NMI hit ring 3, so the load was too light. |

The last two lines tell how the HAL's own output reaches the log on this boot: the
`console` line names the `kernel_putc` the kernel published and whether the log is
quiet, and the `hal_printf probe` line is written with `hal_printf()`, so it is in
`dmesg` whether the log is quiet or not.

## 2. Block-device selectors

`bootN=`, `rootpart=` and the block form of `swapN=` take one selector:

```text
/dev/sda1   sda1   UUID=6740-911D   LABEL=ZEDBOOT   PARTUUID=...   PARTLABEL=...
```

`/dev/NAME` is a name that the kernel resolves itself during boot, before any
device filesystem exists. UUID, LABEL, PARTUUID and PARTLABEL are matched by
the kernel's block-identity resolver. A selector that matches nothing is an
error, except for a boot slot that nothing uses (section 3), and one that
matches more than one device is an ambiguity error.

## 3. Boot filesystem slots

`boot0=` to `boot3=` name up to four FAT16 or FAT32 filesystems from which
`overlay-root=`, `overlay-data=` and `swapN=` can take files.

- The slots are independent names, not an overlay order. Sparse use is
  valid.
- An omitted `boot0=` means the partition the loader started from. `boot1` to
  `boot3` have no implicit value.
- Two slots that resolve to one partition are an error. A slot must hold a
  FAT16 or FAT32 filesystem.
- A slot whose partition is not there stops the boot only when
  `overlay-root=`, `overlay-data=` or a `swapN=` takes a file from it.
  Otherwise the kernel writes one line to the log, leaves the slot empty and
  goes on: nothing is mounted at `/boot/bootN`, and a later `bootN:PATH` is not
  found. An earlier boot may have made the directory `/boot/bootN` on the root;
  it then stays there, empty, and what is written into it goes to the root
  filesystem. A kernel or a `zedbsd.cfg` copied there by hand in such a boot
  does not reach the loader's FAT and updates nothing, so check first that
  `mount` lists `/boot/bootN`.
  "Not there" means that the selector matches no disk (a kernel without the
  driver of the disk that holds the loader's FAT is such a case) or, for a
  slot 0 that neither `boot0=` nor a selector of the loader's names, that the
  loader's partition is unknown or holds another filesystem or a swap area. A
  malformed or ambiguous selector, a named partition that is not a FAT and a
  partition named twice always stop the boot. So does a disk that cannot be
  read while a `UUID=` or `LABEL=` is looked for on it. A disk whose partition
  table cannot be read has no partitions, though, and a FAT whose boot sector
  is lost has no `UUID=`: such a partition is not there.
- A file reference is `bootN:PATH`, with the path rooted at that filesystem
  (one leading `/` is optional). A reference to an undefined slot is an
  error. An empty path, a `.` or `..` component, a backslash, a control
  character, or a path of 256 bytes or more is rejected.
- Boot filesystems are mounted only in the kernel's private boot namespace for
  these lookups; they are not exposed at `/boot` by this contract. Partition
  discovery publishes block-device nodes only: an auxiliary FAT filesystem is
  mounted when someone asks.
- On amd64 PC/AT, `boot0=UUID=` also tells the kernel which disk to wait for.
  It probes the USB roots and the fixed disks together and waits for up to
  five seconds, only while no disk found so far has a partition with that FAT
  serial. A machine started from an internal disk does not wait for USB
  storage; one started from a USB stick waits until the stick appears. When
  the wait ends without it, the slot is not there, as above.

## 4. Root

Exactly one of `rootpart=` and `overlay-root=` must be in effect.

**Native root.** `rootpart=SELECTOR` mounts that filesystem as `/`.
`overlay-root=` and `overlay-data=` are then errors. Boot slots stay usable
for `swapN=bootM:FILE`.

**Overlay root.** `overlay-root=bootN:PATH` names the lower image, attached
read-only; `overlay-data=bootN:PATH` names the upper image, attached
read-write. Both are required together, both take only `bootN:PATH`
references, both must be regular files, and they must not be the same file.
Loop recursion and nested overlays are refused. The overlay is chosen only by
`overlay-root=`; the kernel never infers it from file names.

The overlay line the amd64 image's loader configuration normally yields,
after the loader qualifies the relative values (section 9):

```text
boot0=UUID=XXXX-XXXX overlay-root=boot0:rootfs.img overlay-data=boot0:data.img swap0=boot0:swapfile
```

A configuration that gives neither `rootpart=` nor the full overlay pair
fails the root-mode check; nothing is invented.

## 5. Swap sources

`swap0=` to `swap3=` select zero to four swap sources, each a block selector
or a `bootN:FILE` reference:

```text
swap0=boot0:swapfile   swap1=/dev/sda5   swap2=UUID=89ABCDEF01234567
```

- A partition or file may appear in at most one slot. A raw swap partition
  must not lie on the same physical disk as `rootpart=` in a way that
  overlaps it; a FAT swap file on the root filesystem is valid.
- Every source must be writable and carry a zedBSD swap header at offset 0.
  The first 4096-byte page is the header and page slots start at the second
  page. `ZEDSWAP1` and `ZEDSWAP2` headers are recognised; `ZEDSWAP2` has
  64-bit capacity fields ([block-and-storage](block-and-storage.md) shows how
  they are made).
- A FAT swap file may have at most 1024 extents.
- A source that is missing, ambiguous, read-only, malformed, named twice,
  overlapping the root or cannot be opened is left out, and the boot goes on
  with the others. The log says why, for example
  `swap: swap1=/dev/sda5 not used: no zedBSD swap header (error 3); the boot
  continues without it`, and how many of the configured sources are active.
  Only a `bootN:FILE` whose slot N cannot be mounted stops the boot, in the
  slot (section 3). With no source, the kernel runs without swap.
- The active sources form one pool. Pages are taken from `swap0` first, then
  `swap1`, `swap2`, `swap3`, and a freed page returns to its own source.
  Flush and shutdown visit every source in order and keep the first error. An
  I/O error is reported against its source and is never re-homed.

`swapN=` is boot-time activation only. `swapon` and `swapoff` are a separate
runtime path and do not change the parameter record.

## 6. Init

`init=PATH` selects PID 1: an absolute path shorter than 256 bytes, with no
arguments or environment. The default is `/sbin/init`. `init=/bin/sh` is the
rescue boot; there is no separate single-user parameter. If the selected file
cannot be validated, opened or executed, the kernel reports it and stays idle;
it never falls back to another init.

When init ends, the kernel ends the other processes (`SIGTERM`, then
`SIGKILL` 5 seconds later; no new process can be made), says why init ended,
and writes the volumes out, waiting at most 300 seconds for that and then
going on whether or not they are written. After an init that ran for a minute
or more the machine restarts as after a panic (`panic.action=halt`, or a
platform with no reset for a panic, keeps it stopped). After one that ended
within a minute of its start the machine is left stopped with the reason on
the screen, and is turned off by hand. So the rescue shell of `init=/bin/sh`
is left with `exit`: more than a minute after it started, the volumes are
written and the machine restarts; sooner, it stays stopped.

## 7. Console and login

**`kmsg=console|quiet`.** Where kernel messages go. `console` (the default
when absent) also writes every message on the console, and the HAL's own
lines too, until `init` asks the kernel to stop (below); the diagnostic records of a driver are an exception unless
`kmsg=console` is given in so many words (see `kmsg.debug=` below). `quiet` keeps them in
the log buffer (`dmesg`, `sysctl kern.msgbuf`) and the platform debug port
(the serial line on the boards that have one; nothing on the PC/AT and the
PC-98);
the text console keeps what is written but does not draw it, and the early
console of the arm64 and riscv64 HAL keeps the screen black too (a stop of the
HAL still shows its text there). With `logo=` the
boot logo then stays on the screen, and on the x86_64 PC/AT kernel a ring of
dots turns over it; without `logo=` the screen is black, with neither.
The console is shown again when a process first reads it
(a login prompt), when a halt, power-off or reboot that init asked for cannot be
carried out (the shutdown preparation failed, or the power could not be cut),
when such a preparation still writes the disks after 5 seconds (the kernel then
says so every 10 seconds, and that the power must not be turned off),
and on a kernel panic. `sysctl kern.boot.kmsg` returns the value (empty when
none was given). init uses it for service order: only
`kmsg=console` starts services strictly in dependency order; any other boot
starts the login first ([init-services](init-services.md)). Any other value is
an error.

**After `init` starts.** `init` asks the kernel
(`KERN_SYSTEM_CONSOLE_LOG`, [control devices](control-devices.md)) to keep its
messages off the console, so that they do not write over the login prompt.
From then on a kernel message, and on x86_64, i386, arm64 and riscv64 a line
of the HAL's, goes to the log buffer only, not to the console and not to the
platform debug port; the lines of `init` and of the services are written as
before. An explicit `kmsg=console`, and `kmsg.debug=all`, keep every message on
the console, and a class that `kmsg.debug=` names stays on it. The messages are
shown again by a halt, power-off or reboot that cannot be carried out or still
writes the disks, by a thermal emergency and by a panic. Showing a quiet
console (a login prompt, the graphical login giving up) does not show them.
With `init=` naming another program, nothing asks and every message stays on
the console.

**`login=graphical|console`.** How a person logs in on the machine's screen.
The kernel validates it and reports it as `sysctl kern.boot.login`; `sessiond`
reads it. Without `login=`, or with `console`, the console's getty is the
login. With `graphical`, init holds the console getty back and starts the
graphical greeter. `sessiond` ends at once, and init starts the console getty,
when there is no display node or no compositor binary, when the greeter fails
six times in a row, or when failing greeters have kept the screen from the
console for 90 seconds. A greeter has failed when it exits before it reports
ready, or exits with an error or a signal within 20 seconds of starting.
Serial and SSH logins are not affected. devfs also reads it: with `graphical`
the input event nodes (`/dev/input/event*`) are mode `0600`, root's alone, from
the start; otherwise they are `0640`, group `wheel`. Any other value is an
error.

**`kmsg.debug=NAME[,NAME...]`.** Which diagnostic records the console draws.
A diagnostic record tells how a driver or the kernel went about its work: the
progress of a bring-up, what it read of the hardware, a dump, one event of
many at run time. Every record, diagnostic or not, goes to the log buffer
(`dmesg`) and the platform debug port; a diagnostic record is drawn on the
console only when its class is named here. What a person at the machine needs
without asking for it (an error, a warning, a device or a feature given up, an
answer to a parameter the administrator set, the short summary of a device) is
not a diagnostic record and is drawn as before.

| Name | Class |
| --- | --- |
| `i915` | the Intel i915 GPU driver |
| `xe` | the Intel xe GPU driver |
| `nvrtx` | the NVIDIA RTX GPU driver |
| `amdrdna` | the AMD RDNA GPU driver |
| `videocore` | the VideoCore GPU and display driver (Raspberry Pi 4 and 5) |
| `powervr` | the PowerVR GPU driver |
| `mali` | the Arm Mali GPU driver |
| `ghci` | the GHCI GPU driver |
| `venus` | the virtio-gpu Venus driver |
| `boot` | the steps of the boot with their times, and what the log measured of it (see below) |
| `hal` | what the HAL read and measured while it brought the machine up (see below) |
| `ucsi` | the UCSI (USB Type-C) driver |
| `platform` | the Raspberry Pi's board, SoC and PCIe drivers, and how many address bits each PCI function's DMA has |
| `storage` | the disk drivers (NVMe, AHCI, SD card), the disks and partition tables found at the start |
| `usb` | the USB host controller, core and class drivers |
| `net` | the Ethernet, Wi-Fi and Bluetooth chip drivers, USB ones included |
| `input` | the HID input glue, HID over I2C and the input bridge: the fingers and slots of a touch pad or screen, how it is read (the USB HID driver is of `usb`) |
| `acpi` | the ACPI driver: what it finds wrong in the firmware's AML, the events, queries and notifications that come, the devices and WMI blocks it lists, what it read of the hardware |
| `audio` | the sound drivers while the machine runs: the jacks, the codecs and the streams over a sleep |
| `power` | sleep and wake, the rates measured for the processors and the passive thermal ceiling |
| `gpu` | the nine GPU drivers above (not `boot`) |
| `all` | every class |
| `off` | no class (it adds nothing to a list) |

- Without the parameter no class is drawn. With `kmsg=quiet` nothing is drawn;
  once the console is shown (a login prompt, a panic) the classes named here are
  drawn as the parameter says.
- A class named here stays on the console after `init` starts; `all` keeps
  every message there, as an explicit `kmsg=console` does (above).
- The value is 1 to 63 bytes: names separated by single commas, each 1 to 15
  bytes of lower case letters and digits. A value of another form (an empty
  name, `a,,b`, a capital letter, 64 bytes) stops the boot as every malformed
  parameter does, and so does a second `kmsg.debug=`.
- A name the kernel does not know is left out and does not stop the boot. The
  kernel logs `kmsg: kmsg.debug= names no class NAME; it is ignored` while it
  reads the line, before the console exists, so only `dmesg` has it; once the
  parameters are parsed it logs `kmsg: kmsg.debug= named N unknown class(es);
  first=NAME` to the screen too. A newer name therefore does no harm on an
  older kernel.
- An explicit `kmsg=console` (written in `zedbsd.cfg`, or added by the Ctrl key
  of section 8) names every class, as `kmsg.debug=all` does, so a machine
  that is being debugged shows every record. The default, with no `kmsg=`, does
  not.
- `i915.debug=` and `xe.debug=` decide whether the driver makes its detailed
  records at all; `kmsg.debug=` decides where they are shown. The detailed
  records are diagnostic records of the driver's class, so `kmsg.debug=i915
  i915.debug=display` is what draws them on the screen.
- The HAL's lines start with `hal: ` and the loader's with `loader: `. Of the
  HAL's lines, the start (`hal: starting the HAL`), the end (`hal: starting the
  kernel`), a summary of each step, a failure and a feature given up are drawn
  as before. What the HAL read of the hardware (the ACPI tables one by one, the
  RAM probes, the timer calibration windows, one result for each CPU and the
  exact values behind a summary) is a diagnostic record of the class `hal`: it
  reaches `dmesg` and the debug port, and the screen only with
  `kmsg.debug=hal`, `all` or `kmsg=console`. The HAL prints these before the
  kernel's log runs; the early console keeps them in its copy, which the kernel
  puts into `dmesg`, and reads the same parameter line to decide whether to
  draw them. The loader's lines are not classified: the loader draws them as
  before.
- The kernel keeps what drawing the console has cost it. At `init is starting`
  and each time `a GPU device finished attaching` it logs one record of the
  class `boot` (it is drawn only with `kmsg.debug=boot` or `all`):

  ```text
  kmsg: init is starting: console drew 412 records, 31204 bytes in 52113 us; waited 80 us; debug port 9400 us; kept off the console 330 records, 25120 bytes (i915 330, xe 0, nvrtx 0, amdrdna 0, videocore 0, powervr 0, mali 0, ghci 0, venus 0, boot 0, hal 0, ucsi 0, platform 0, storage 0, usb 0, net 0, input 0, acpi 0, audio 0, power 0); 0 records not timed
  ```

  The counts are totals since the log started. The first two numbers are the
  records and bytes drawn on the console (the kernel's own records and the
  diagnostics of the named classes), with the time the drawing took;
  `waited` is the time records spent waiting for another CPU's record to
  reach the consoles, and `debug port` the time spent writing the debug port
  (near 0 on the PC/AT, which has none).
  After `kept off the console` come the diagnostic records not drawn (all
  classes, then by class). `N records not timed` counts the records whose time
  could not be taken (written while the CPU held the consoles, or with the
  counter unreadable). The times are counted on the amd64 kernel only; the
  line of the other platforms has no times and no last count.

The amd64 image's `zedbsd.cfg` gets `login=graphical` and `kmsg=quiet` when the
image build options ask for graphical login and quiet boot; the default image
build options of x86_64 ask for the graphical login only, so the file has no
`kmsg=`: the console is loud, without the diagnostic records. With
`CONFIG_BOOT_SPLASH=y`, an image that starts by UEFI gets `kmsg=quiet`,
`logo=firmware` and `menu.wait=0`. No other image has a `logo=` line, and no
image has a logo file. The installer writes neither `logo=` nor `kmsg=`. A machine
installed earlier may still have `logo=` and `kmsg=quiet` in its `zedbsd.cfg`.
For kernel development, remove those tokens or write
the two lines `kmsg=console` and `login=console` in `zedbsd.cfg` on the FAT
partition that holds it (the FAT32 partition labelled `BOOT` on the built
amd64 UEFI and BIOS images, the EFI system partition of an installed UEFI
system; the running system shows it as `/boot/boot0/zedbsd.cfg`), or use the
boot keys of section 8.

## 8. Boot keys (amd64 UEFI)

The amd64 UEFI loader reads three keys while it runs and changes what it
starts for that one boot. The configuration file and its format do not
change. The code is in
[`bootloader/uefi/boot-keys.c`](../../bootloader/uefi/boot-keys.c) and
[`bootloader/uefi/bootx64.c`](../../bootloader/uefi/bootx64.c). The BIOS
loaders do not read these keys.

| Key held | Change to the record | Screen |
| --- | --- | --- |
| Ctrl (either) | every `kmsg=` and `logo=` token removed, `panic.action=halt` appended unless the record has a `panic.action=`, then `kmsg=console` appended | no logo; the video mode is chosen as on any boot |
| Shift (either) | every `login=` token removed, `login=console` appended | logo as configured |
| Alt (either) | `.old` appended to the path of the `kernel=` line: the kernel before is started | unchanged |
| several | each key's change | no logo when Ctrl is among them |
| none | unchanged | unchanged |

- Press: turn the machine on, hold the modifier and tap Space repeatedly until
  the logo or kernel messages appear. The loader reads the firmware's key
  queue and held-modifier state when it starts, again after reading
  `zedbsd.cfg` and while its first screen waits. A modifier held alone is seen
  only by firmware that reports held state, and Shift with a letter may not be
  reported as Shift, so Space is used.
- Ctrl shows kernel messages from the start, so the last message before a
  stop stays on the screen. It adds `kmsg=console`, which names every class of
  diagnostic record (`kmsg.debug=all`, section 7), so the diagnostics of a driver
  are on the screen too, and the kernel's messages stay there after `init`
  starts. It also adds `panic.action=halt` (section 13), so
  that a panic does not reset the machine after its wait and wipe that
  screen; a `panic.action=` the configuration already has, with either value,
  is kept and nothing is added, because the kernel refuses a name given twice.
  Shift makes `sessiond` give up and starts the console getty. Ctrl alone keeps `login=graphical`, so the display driver
  and the greeter may still take the screen later.
- Tokens are matched by their whole name, never by a value
  (`rootpart=PARTLABEL=kmsg=quiet` is kept). Dropping comes before appending
  because a name may not occur twice. An appended token that would exceed
  3071 bytes is left out; the kernel's default for an absent `kmsg=` or
  `login=` is `console`, so the meaning holds. `panic.action=halt` is
  appended before `kmsg=console`, so a record with little room keeps it first.
- Alt changes only which file is loaded, not the parameter record. With
  `kernel=rootpart:/boot/vmunix` the kernel before is `/boot/vmunix.old`, where
  `sysinst upgrade` keeps the kernel it replaces. A path that already ends in
  `.old` is left as it is. When no such file is there, the loader shows the
  failure screen (section 9).
- The loader prints `Boot: kernel messages (Ctrl)`, `Boot: console login
  (Shift)`, `Boot: previous kernel (Alt)` and
  `loader: parameter override <record>` with its other progress text, which
  Ctrl's `kmsg=console` writes under its first screen (and to the serial
  consoles) or, where that screen is not kept, to the firmware console
  ([the UEFI loader](../../bootloader/uefi/README.md));
  on screen these are best effort. `dmesg` keeps the record the
  kernel received.
- The keys need the firmware's extended text input (UEFI 2.1 and later);
  without it the boot proceeds as if no key were held. Requesting exposed
  modifiers resets the lock keys to off. Some firmware skips USB keyboard
  initialization in its fastest boot mode, and some warns of a stuck key when
  a key is held from power-on; tapping Space after POST avoids both.

**The first screen.** Before it reads the kernel the amd64 UEFI loader shows
what it is about to start and waits for a key. Any key in the wait, a byte of a
serial console too, opens the loader's command line, where `menu` shows the boot
menu; a modifier alone is no key, nor is Space with a modifier held, which only
carries the boot keys, and the key is not typed there. Every key
typed before the screen is drawn whole is dropped. The modifiers held before the
wait stay boot keys; those of the key that opens the command line are not. When
the time runs out, the row under the screen's lines says the start,
`Evaluating: boot` with the words that differ from the settings, and it starts.
The wait is `menu.wait=N` seconds in the configuration, 0 to 30 and 1.5 when the
line is absent. With 0 the screen is drawn with that row and the start goes on
at once; with `logo=firmware` nothing is drawn. The loader does not stop to wait
for a key, and the command line opens only when Control-C was typed while the
loader ran, whose Ctrl is then no boot key. A `menu.` line is read by the loader
alone and is not passed to the kernel. A notice on the screen (`zedbsd.bak` is
booted, or `zedonce.cfg` is rejected) makes the wait at least 10 s. The screen
is described in [`bootloader/uefi/README.md`](../../bootloader/uefi/README.md).

## 9. Loader configuration and handoff

All four x86 loaders require a FAT configuration file and have no embedded
parameter or fixed-kernel fallback. i386 PC/AT and amd64 BIOS read
`/zedbsd.cfg` and PC-98 reads `/BOOTZBSD.CFG`; these BIOS loaders stop visibly
when the file is missing, malformed or names a missing kernel. The amd64 UEFI
loader keeps the settings before the current ones and, instead of stopping,
chooses among the files of the table below. UEFI `LoadOptions` is ignored.

**Which settings the amd64 UEFI loader reads.** It searches the FAT16/FAT32
filesystems of its own physical disk, its own filesystem first, for
`/zedbsd.cfg` or for confirmed saved settings (`zedtry.cfg` with the
`zedtry.ok` that names it); only when no filesystem has either does it search
for `/zedbsd.bak`. Several candidates warn and the first is used. The
filesystem found is the configuration FAT of the rest of this section. There
the loader takes, in this order:

1. a one-time `zedonce.cfg`, for this boot only;
2. the confirmed saved settings;
3. `zedbsd.cfg`, unless it cannot be used (or a copy into it may have been cut
   short and `zedbsd.bak` can be used);
4. `zedbsd.bak`;
5. when none of the files above can be used, the copy of the usual settings on a
   zedBSD partition of the boot disk (`/boot/zedbsd.cfg`), when exactly one
   partition holds a copy whose `rootpart=PARTUUID=` names that partition. The
   first screen says `zedbsd.cfg cannot be used. Its copy on the zedBSD
   partition is used.`

When no filesystem has `zedbsd.cfg`, confirmed saved settings or
`zedbsd.bak`, the loader takes its own filesystem as the configuration FAT, and
only the copy remains. When none of these can be used, or when the video mode,
root partition or kernel that the chosen settings name cannot be used, the
loader shows its failure screen and starts nothing by itself. After a failed
boot of `zedonce.cfg` it restarts the machine with the usual settings in 60 s
unless a key is pressed. The failure screen offers the boot menu, and the
kernel before and the settings before where they exist. The Recovery start in
the menu is only taken when a person chooses it (see
[`bootloader/uefi/README.md`](../../bootloader/uefi/README.md)).

The files at the top of the configuration FAT:

| File | What it holds | Who writes it |
| --- | --- | --- |
| `zedbsd.cfg` | the usual settings | the image build or the installer; `bootconfirm` |
| `zedbsd.bak` | the settings before the usual ones | `bootconfirm` |
| `zedtry.cfg` | settings saved in the boot menu, on trial | the loader; removed by `bootconfirm` |
| `zedtry.ok` | the mark that confirms `zedtry.cfg` (the FNV-1a hash of its bytes) | `bootconfirm` |
| `zedbsd.bad` | a `zedbsd.cfg` that could not be used and was replaced; never read | `bootconfirm` |
| `zedonce.cfg` | settings for one boot; the loader deletes it as it reads it | a person |

The copy `/boot/zedbsd.cfg` is a file of a zedBSD (UFS) partition, not of the
configuration FAT. `bootconfirm` writes it after a start that reached the
login; the loader reads it only in the case above and never writes it.

The saving and confirming of settings, and the copy, are described in
[`bootconfirm(8)`](../../userland/base/bootconfirm/bootconfirm.8) and
[the boot and storage guide](../howto/boot-and-storage.md).

Lines of the amd64 UEFI settings whose names start with `menu.` are for the
loader and are taken out before the kernel gets the parameters:

| Line | Meaning |
| --- | --- |
| `menu.wait=N` | seconds the first screen waits for a key, 0 to 30; 1.5 when absent |
| `menu.option=NAME=VALUE` | an option offered in the boot menu; repeatable |
| `menu.kernel=`, `menu.logo=`, `menu.rootpart=`, `menu.swap0=` to `menu.swap3=` | lines the boot menu sets aside while a system image is booted |

The BIOS and riscv64 loaders pass `menu.` lines to the kernel, which counts
them as unknown.

The configuration is one directive per line. Exactly one `kernel=PATH` line
names the kernel (a safe path on the configuration FAT) and is consumed by the
loader. Every other non-empty line becomes one parameter token. The loader
adds `boot0=UUID=XXXX-XXXX` when `boot0=` is absent and prefixes `boot0:` to
bare `overlay-root`, `overlay-data` and file-form `swapN` values; values that
begin with `/dev/`, `UUID=`, `LABEL=`, `PARTUUID=` or `PARTLABEL=` are kept,
and an unqualified `swapN` value is deliberately a file on the configuration
FAT. A `video=WIDTHxHEIGHT` line reaches the kernel unchanged and is logged as
an unknown parameter; the amd64 UEFI loader reads it to pick the screen mode
(the BIOS loaders do not).

**What a line may hold.** A line is one parameter and nothing else. It may not
contain a space or a TAB, `#`, `;`, a quote (`"` or `'`), a backslash, a
carriage return other than the one before the line feed, or a byte outside
printable ASCII, and it needs a name, an `=` and a value. The loader rejects the
whole file for one such line rather than guess what was meant: a line such as
`panic.wait=3 panic.test=20` (two parameters, the form of a command line) or
`panic.test=60  # note` is rejected, and nothing the file says takes effect,
the `kernel=` line included. A BIOS loader stops at a rejected `zedbsd.cfg`
and shows `zedbsd.cfg rejected: REASON (line N)`, N being the file's first
line as 1. The UEFI loader prints the same line, uses `zedbsd.bak` when that
is good, and otherwise shows the failure screen. On the UEFI loader a rejected `zedonce.cfg` shows `zedonce.cfg
rejected: REASON (line N)` on its first screen, which then waits at least 10 s;
the file is already deleted, and the boot then goes on with `zedbsd.cfg`, so a
one-time file that is written wrongly boots the usual kernel. The one-line form with blanks between
parameters belongs to `cmdline.txt` and to the kernel's own parameter string,
not to these files.

**Kernel on the root partition (amd64 UEFI).** `kernel=` and `logo=` may start
with `rootpart:`, naming an absolute path in the UFS filesystem of the
partition `rootpart=` selects:

```text
rootpart=PARTUUID=0F3C2B6A-7D51-4E0B-9A47-2C1D5E8F6A90
kernel=rootpart:/boot/vmunix
logo=rootpart:/boot/logo.ppm
```

`logo=` is optional: the logo, and the ring of dots a quiet boot turns over it,
are on the screen only when the file has the line.

The loader removes the prefix before the shared path check. It needs exactly
one `rootpart=` and only the `PARTUUID=` form. It takes the GPT partition on
its own physical disk whose signature matches; none, or several, stop it, and
the same PARTUUID on another disk also stops it. It reads native
little-endian UFS read-only: direct and indirect blocks, holes as zeros and
directories; symbolic links are not followed and no journal is replayed.
Byte-swapped volumes and volumes larger than their partition are refused.
Every failure prints `loader: kernel UFS <reason>` and leads to the failure
screen, which names the cause; there is no fallback to a kernel on the FAT.
The BIOS loaders do not read UFS and reject such a path.

Older x86 handoff forms that carry no parameter record, or an empty i386
Multiboot string, get a built-in default text from the HAL
(`overlay-root=boot0:rootfs.img overlay-data=boot0:data.img swap0=boot0:swapfile`)
before the parser runs; the current loaders always supply a record.

**Non-x86 NULL source.** A non-x86 kernel that receives a NULL parameter
source (not an empty string) takes a narrow legacy path and ignores the
contract above: it starts with the loader's boot partition, looks on the same
disk for exactly one UFS filesystem holding `/etc/zedbsd-root` with the
content `zedBSD ufs root v1`, and mounts it as root; on ARM64, when no marked
partition exists, it tries `/rootfs.img` (then `/rootfs.rp4`) with `/data.img`
as an overlay; otherwise it mounts the loader's boot partition directly. It
keeps the build's compile-time init path (`/sbin/init`, `/bin/sh` on sparcv9,
`/x68k/bin/sh` on x68k) and activates no swap. Any non-NULL source, on any
architecture, uses the strict contract.

## 10. Retained boot-source identity

The UEFI loader records where it and its configuration came from, and the
kernel exposes it as read-only `sysctl` leaves:

```sh
sysctl kern.boot.firmware_partition   # PARTUUID=... of the partition firmware ran the loader from
sysctl kern.boot.config_partition     # PARTUUID=... of the partition whose zedbsd.cfg was used
sysctl kern.boot.config_matches       # how many zedbsd.cfg candidates were found on the boot disk
```

The two partitions may differ. Ordinary boot uses the first candidate; an
installer may refuse a count above one. The handoff carries a pointer-free
record after the memory envelope; the kernel checks version, count, partition
geometry and non-zero GPT signatures before exposing the selectors, and an
invalid record clears both and fails the handoff. A boot without the record
(legacy loaders, and MBR boot, whose selectors are not provided) reports
`unavailable` and zero matches; this does not stop it from booting.

A selector says where the boot came from. It does not freeze file contents,
claim an installation target, or prove that removable media stayed attached;
consumers resolve it against the devices that exist and reject duplicates.

`sysctl kern.boot.root_image` reports the live root rather than a
configuration string. It returns `struct root_image_info`
([`include/uapi/sysctl.h`](../../include/uapi/sysctl.h)): `version` (1),
`flags`, the loop device ID, the backing device ID, the backing inode and the
backing size in bytes. Flags: `ROOT_IMAGE_OVERLAY` (1), `ROOT_IMAGE_MOUNTED`
(2, lower mount present), `ROOT_IMAGE_READ_ONLY` (4, lower mounted
read-only) and `ROOT_IMAGE_LOOP_READ_ONLY` (8). A normal read-only root image
reports all four (15); a native root reports zero flags and zero identities.
Writes are refused (`EPERM`). To recognise the live root image, compare
device, inode and size with this record; the existence of a file with the
expected name proves nothing. The [installer](installer.md) uses a non-zero
`config_matches` as the sign of a UEFI start: `firmware_partition` is
`unavailable` after a BIOS start and also after a UEFI start from an MBR disk.

## 11. Driver parameters

These are checked by the common parser (the word set or number form) and read
by a driver. A driver that attaches before the kernel parses the line reads the
loader's line itself.

**`display=auto|hdmi|edp|panel`.** Accepted, but the i915 driver, the only
reader, no longer lets it choose the output: it lights the output the firmware
was scanning out (the built-in panel when none was lit) and logs that the
parameter was ignored.

**`display.mode=WxH` or `WxH@R`.** Decimal numbers; width and height at most
16384, rate at most 1000; anything else is a parse error. The i915 driver
picks its HDMI mode from it: a matching timing of the sink's EDID, else a
standard CEA mode, else one computed with the CVT reduced-blanking formula.
Without it the i915 driver uses the EDID's preferred timing, or 1280x720 with
no EDID. The mode is chosen once and does not follow hotplug. On the
VisionFive 2 the DC8200 driver lights HDMI itself when a mode is named, among
the five modes it knows (1920x1080 at 60 Hz otherwise); without a mode it
takes over the loader's screen, else uses 1920x1080 at 60 Hz.

**`i915.start=auto|manual`.** Default `auto`: devices start when the kernel is
ready. `manual` holds them until root writes 1 to `hw.gpu.start`
([GPU interface](gpu-interface.md)).

**`i915.debug=off|display|video|display,video`.** `display` logs the display
path in detail. `video` is accepted and changes nothing. The detailed records
are diagnostic records of the class `i915`: they are in `dmesg` and on the
debug port, and are drawn on the screen only with `kmsg.debug=i915` (section 7).

**`i915.gen9=on|off`.** Default `on`: the driver drives a Gen9 GPU (Skylake to
Comet Lake). `off` leaves it to the firmware framebuffer.

**`xe.start=auto|manual`.** Default `auto`: the xe driver (Meteor Lake, Arrow
Lake and Lunar Lake graphics) brings its devices up when the kernel is ready;
a device it cannot show the desktop on is then held until root writes 1 to
`hw.gpu.start`. `manual` holds every device before its bring-up, untouched,
until that write.

**`xe.debug=off|gt`.** `gt` logs what the bring-up reads of each GT: its DSS
fuses and the targets its replicated registers are read from. The records are
diagnostic records of the class `xe`: they are in `dmesg` and on the debug port,
and are drawn on the screen only with `kmsg.debug=xe` (section 7).

**`xe.native=on|off`.** Default `on`: where the xe driver drives the display
version natively (Lunar Lake, and Meteor Lake and Arrow Lake), it takes the
firmware's display over and flips its plane. `off` leaves the display engine
alone on every xe device: the driver copies the frames into the firmware's
framebuffer. The desktop still runs, with the rendering and the video engines,
but without a hardware cursor, an overlay plane, other refresh rates, control
of the panel's light, external outputs or system sleep (a sleep is refused).

**`xe.mtl=on|off`.** Default `on`: the xe driver starts Meteor Lake and Arrow
Lake graphics. `off` leaves those devices untouched: no GPU node is published,
so the graphical login falls back to the text console on the firmware's
framebuffer, and the GPU's power is not managed. It is a way to log in and
repair a system whose graphics driver fails. Lunar Lake is not affected.

**`xe.safe=1`.** For development only: temporary, and removed without notice.
The xe driver lists only the firmware's refresh for the built-in panel, so that
a refresh kept from an earlier session which leaves the panel dark is not used
on this boot. The common parser does not know the token and counts it as unknown
(section 1).

**`dc8200.zerocopy=off|test`.** VisionFive 2 display. By default (and with
`test`) a program's render buffer is scanned out directly when possible; `off`
copies every frame.

**`cpuperf=on|off`, `cpuperf.hwp=on|off`.** Default `on`. `cpuperf=off` keeps
the x86 processor driver from describing and controlling performance;
`cpuperf.hwp=off` keeps it from enabling Intel hardware-controlled
performance states.

**`watchdog=SECONDS|off`, `watchdog.stop=SECONDS`.** `watchdog=` arms the Intel
TCO watchdog of the platform controller hub; absent or `off` leaves it
disarmed. `SECONDS` is the time from the last counter reload to the reset
(driver range 4 to 600). A kernel thread per CPU reloads the counter, and only
after every CPU's thread has run since the last reload, so a stalled CPU,
scheduler or a panic lets the counter expire and resets the machine.
`watchdog.stop=` stops every CPU with interrupts off that many seconds
(at most 86400) after arming, to show the reset; it has no effect without
`watchdog=`. The parser accepts a decimal number of at most six digits (and
`off` for `watchdog=`); the driver checks the range.

**`file.limit=N`.** The most open files the kernel's table holds. The table
grows with the machine's memory, one file for every 64 KiB of it (from
`KERN_FILE_MAX`, which is 2048 on most machines and 256 in a build for a small
memory, to 1048576 files), and this number sets it lower: below `KERN_FILE_MAX`
it is `KERN_FILE_MAX`, and above what the memory gives it is what the memory
gives. It is for trying the
full table, and the places kept in it for the superuser, on a machine with few
files open. The value is one to nine decimal digits; anything else is a parse
error. The kernel log line `kern: file table holds up to N open files` ends
with `(boot parameter)` when the parameter was given.

**`desktop_balancer=on|off`.** Default `on`; `off` keeps the
[desktop thread balancer](../architecture/desktop-balancer.md) from starting.
It exists only in a kernel built with the balancer.

**`mac0=xx:xx:xx:xx:xx:xx`.** A unicast address for the first Ethernet port of
the ZYBO board (Zynq GEM0, `en0`), which has no address the kernel can read.
The driver takes, in order, `mac0=`, the `local-mac-address` of GEM0's node in
a loader-supplied device tree, then the fixed locally administered address
`02:5a:59:42:4f:30`. The driver reads the loader's line itself; an invalid
value is skipped with a log line. Other boards ignore it.

**`pci.vmd=off|read|noscan`.** Read by the Intel VMD driver (amd64). A PC whose
firmware storage mode is RAID hides NVMe disks behind a VMD; the driver
numbers the buses behind it and publishes them as a PCI segment of their own.
`off` keeps the driver from binding (the disks behind it are not seen); `read`
maps its configuration space, logs what the firmware left, and stops;
`noscan` arranges buses and the interrupt vector but publishes no bus.

**`fpga.no-pl-wait=1`.** ZYBO in the emulator only. The emulated device
configuration interface never raises INIT or PCFG_DONE, so with this token,
and only when the SLCR `PSS_IDCODE` reads 0, the driver skips those waits and
reports `FPGA_STATUS_EMULATED`; the programmable logic is not enabled. On the
board the token is ignored with a log line.

**`usbhid.dump=1`, `usbhid.dump=keys`.** The USB HID driver logs each HID
interface's report descriptor and its first 300 reports in hex, to find out
what a device sends. With `=1` the reports that may hold what is typed are
logged by their lengths alone: those of an interface with a keyboard's key (a
keyboard, a keypad, a keyboard and a mouse in one) and of one not known to be a
pointer, a pen or a touch device. With `=keys` (which includes `=1`) every
report is logged whole, so the kernel's log holds what was typed, passwords
too; the driver says so in a line at the start.

**`hid.touch-log=1`.** The HID input glue logs what becomes of each finger that
a touch screen or touch pad reports, over USB and over I2C alike, to find out
why a touch does not reach the programs. A line is written when a finger
comes, when it is taken or dropped otherwise than in the report before, and
every 200 ms while it stays dropped; a finger that is taken and only moves
writes nothing. The lines are diagnostic records of the class `input`
(`dmesg` always has them), at most 1499 for each device and then one that says
so:

```text
hid-touch: 317195 ms finger 0 taken tip=1 confidence=1 x=563 y=43 count=2
```

The time is the one the event device gives its events. `taken` may be
`dropped:no-tip` (the finger is not on the surface: a lift), `dropped:not-confident`
(the device takes it for a palm), `dropped:no-place` (no X or Y),
`dropped:no-slot` (more fingers than the device has slots) or
`dropped:uncounted` (past the report's Contact Count). `confidence=-1` and
`count=-1` mean that the device has no such field. A report that counts no
finger is `hid-touch: TIME ms no finger counted count=0`. Any other value is
ignored.

## 12. Network and TCP

These are all the boot tokens of the network stack and of the Ethernet
drivers' offloads. Every one but TCP small queues is off without its token, and
the token turns it on; TCP small queues are on by default and `tcp.tsq=off`
turns them off. The loader's line is read by the part named in the token, which the
parser does not know and counts as unknown (section 1). The run-time
parameters of TCP are in [the list of system variables](sysctl.md#net), and
what TCP, IPv4 and the offloads do is described in
[TCP and IPv4 interfaces, section 5](tcp.md#5-offloads).

**`tcp.tsq=on`, `tcp.tsq=off`.** TCP small queues: a connection keeps no more
than about a millisecond of its data in the transmit queue of a device that
reports its completions, and holds the rest in TCP. Without a token it is on
through every device that reports completions (wired ones such as `intel-gbe`,
`rtl8168` and `usb-rtl815x`, and wireless ones). `tcp.tsq=on` is accepted and
means the default, so that a command line that has it keeps working.
`tcp.tsq=off` turns it off everywhere (it wins when both tokens are given):
segments are handed to the
device uncounted, and a full transmit ring refuses them, which TCP takes as a
failed send and tries again. TCP reads the loader's line when the network stack
starts, and logs `tcp: TCP small queues on` or `tcp: TCP small queues off`.

**`ipv4.gro=on`.** Generic receive offload of TCP over IPv4: IPv4 input merges
the in-order segments of one connection that are already queued behind a
segment into one packet for TCP. Off without the token: every segment goes to
TCP alone. IPv4 reads the loader's line when the network stack starts, and
logs `ipv4: generic receive offload on`.

**`rtl8168.tso=on`.** The RTL8168 driver (`re0` and on) advertises TCP
segmentation offload of IPv4: TCP hands it one packet of up to 64000 bytes and
64 segments, sent as a frame of several descriptors that the controller cuts.
Off without the token, because other systems disagree on whether these
controllers' large send is sound (Linux turns it on for the RTL8168H, FreeBSD's
re(4) keeps it off); it is meant for a test on the machine's own controller.
The driver reads the loader's line when it publishes the interface, and logs
`rtl8168: re0 TCP segmentation offload on`.

**`intel-gbe.tso=on`.** The Intel gigabit driver (`em0` and on) advertises TCP
segmentation offload of IPv4 on an 82574L only, as one packet of up to 65536
bytes (Ethernet header included) and 38 fragments, sent as a frame of several
descriptors that the controller cuts.  An I219 logs `intel-gbe: em0 TCP
segmentation offload not offered on the I219-LM` and ignores the token (its
chipset's erratum).  Off without the token, as the BSD driver keeps it, because
stalls of the transmit ring with it are not understood; it has not been run on
a controller yet.  The driver reads the loader's line when it publishes the
interface, and logs `intel-gbe: em0 TCP segmentation offload on`.

## 13. Panic

What the kernel does after it stops itself on a fatal condition is set by three
parameters. A stop is a call of `KERN_FATAL()` (a driver or the kernel finding a
state it cannot continue from), a fault of the kernel's own code that nothing
resolves (a read through a null pointer, a trap instruction), or a stop that the
HAL reports itself (`HAL_FATAL()` and `HAL_ASSERT()`, a kernel stack that has run
into its guard page, a double fault, an NMI that reports a hardware error): the
HAL prints its report, stops the other CPUs and hands the stop to the kernel,
which applies the same policy (section 13.2). The default is
to report, wait a few seconds with the report on the screen, and reset the
machine, so that an unattended machine comes back by itself. The old behaviour,
a report and then a machine that stays stopped, is one parameter away. While the
console is not quiet, a stop of the HAL carries one limit on the reset (section
13.2).

**`panic.action=reboot|halt`.** `reboot` (the default when absent) reports,
waits and resets. `halt` reports and leaves the machine stopped, as an older
kernel did; use it to read the screen of a machine nobody watches, or to
attach a debugger. A platform that has no reset for a panic halts whatever
this says (section 13.3).

**`panic.wait=SECONDS`.** How long the report stays on the screen before the
reset, in whole seconds. One to six decimal digits; the default is 10. 0 resets
at once after the report. A number above 3600 is used as 3600 and the kernel
logs it. The wait is a count of the machine's monotonic counter, with
interrupts off, so it does not depend on the scheduler or any timer.

**`panic.test=SECONDS[,fatal|,fault|,hal]`.** Panics on purpose, that many seconds
after the kernel has started its threads, to show on a real machine what a
panic does. `fatal` (the default) calls `KERN_FATAL()` from a kernel thread;
`fault` makes a kernel thread read an address no memory is mapped at, which is
a fault of the kernel's own code; `hal` makes a kernel thread call
`hal_fatal()` directly, which starts the stop that the HAL reports (its own
report, the other CPUs stopped, then the panic policy) without going through
`KERN_FATAL()`. `SECONDS` is 1 to 86400. It is meant for a
tester, and is part of every kernel; only root can write the loader's
configuration, so it opens nothing to others. Without the parameter nothing is
started.

The common parser checks the form of each value: `panic.action=` is exactly
`reboot` or `halt`, `panic.wait=` is one to six decimal digits, and
`panic.test=` is one to six decimal digits and optionally `,fatal`, `,fault` or `,hal`.
A value of another form, or a name given twice, is a parse error as for every
known name (section 1) and stops the boot. The ranges are not the parser's:
the panic code checks them, and a number out of range does not stop the boot.
`panic.wait=` above 3600 is lowered to 3600, and `panic.test=` of 0 or above
86400 is ignored, each with a line in the kernel log. The panic code reads the
three parameters from the loader's line by itself, early in the start, so that
a panic soon after the start follows them too; a stop before that point halts,
and so does a stop of the HAL before the kernel has been entered.

### 13.1 What the screen and the serial line show

With the defaults a stop prints these lines on the console (the screen, and
the serial line where the platform has one). The two `fatal:` lines are also
kept in the kernel log's ring:

```text
fatal: src/kern/vm/object.c:350: mapped VM object lost registry reference
fatal: caller ffffffff80123456
panic: 7 of 7 other CPUs stopped
panic: rebooting in 10 s (boot parameter panic.action=halt keeps the machine stopped): 10 9 8 7 6 5 4 3 2 1
panic: rebooting now
```

The `fatal:` lines name the place that stopped, with the file, the line and the
reason, and the address the call came from. A fault of the kernel's code gives
only `fatal: supervisor fault vector=... pc=0x... address=0x... error=0x...`,
with no caller line; the vector is the architecture's trap number.
`panic: N of M other CPUs stopped` is how many of the other CPUs answered the
request to stop within a second: a
smaller N than M names a CPU that does not take interrupts, and the reset
works anyway. A machine of one CPU prints no such line, and a machine with no
counter to time the wait prints `panic: asked M other CPUs to stop` instead. The countdown puts one
number for each second on the same line.

A console that is quiet (`kmsg=quiet`) or shows the graphical login is turned
back to the text console first, so the report is on the screen. When the
console was quiet, or lines were kept off a loud one (diagnostic records whose
class `kmsg.debug=` did not name, and the messages held back after `init`
started), the kernel also draws the last lines of the log's ring again before
the report, so that what the drivers were doing just before the stop is on the
screen; the `fatal:` line is then among those lines and is not printed a second
time. With
`panic.action=halt` the same `fatal:` lines appear, the architecture's
register dump follows for a fault, and the machine stops.

A stop that the HAL reports itself prints the HAL's own lines first, and then
the countdown. On an x86_64 machine with the defaults the screen shows:

```text
fatal: src/kern/vfs/inode.c:1488: inode write access underflow
fatal: caller ffffffff80123456 stack ffffffff80123456 ffffffff80124567
panic: rebooting in 10 s (boot parameter panic.action=halt keeps the machine stopped): 10 9 8 7 6 5 4 3 2 1
panic: rebooting now
```

The first line is the HAL's (`assert: FILE:LINE: EXPRESSION` for a failed
`HAL_ASSERT()`). On x86_64 the second line gives the address that the call came
from and the words on the stack that point into the kernel's text; they name
functions with `addr2line -f -e vmunix` on the unstripped kernel. The other
architectures print the first line only, and arm64 also draws it directly on the
screen. A stop of the HAL has no `panic: N of M other CPUs stopped` line: the HAL
stopped the other CPUs before the kernel was told, and the kernel has no count of
them to print. With `panic.action=halt` the lines are the HAL's and the machine
stops after them.

When the console is quiet (`kmsg=quiet`) or shows the graphical login, the HAL's
lines go to the kernel log's ring and to the debug port (the serial line, where
there is one), and not to the screen. The HAL's lines that are held back after
`init` started go to the ring only. The kernel turns the text console back on
and draws one line in their place, `fatal: FILE:LINE: MESSAGE`, before the
countdown. The caller and stack words, the reason of an NMI and the other lines of
the HAL's report are then in the ring and on the serial line only.

On arm64 the HAL draws its report straight onto the screen before the kernel gets
the stop. The kernel's showing of the text console redraws the screen and replaces
that drawing with the text console's own. Since the countdown of a stop of the HAL
runs with interrupts off, the stall watch can report a CPU that "spins with
interrupts off" over the countdown, once a second at most; the report only draws
and does not stop the reset.

With `panic.action=halt`, a `KERN_FATAL()` leaves its `fatal: FILE:LINE: MESSAGE`
line to the HAL, which prints it as it stops the CPU. If another CPU's stop of the
HAL has taken the HAL's report first, that line is not printed: the screen has
the other CPU's report and the `fatal: caller` line of the `KERN_FATAL()`, and
the line of the `KERN_FATAL()` is in the kernel log's ring (`dmesg`) only.

A stop early in the boot, before the kernel publishes its console, is handed
to the HAL even when the policy resets, because only the HAL can show its early
console on a quiet boot. The screen shows `fatal: caller ...`, then the HAL's
lines, then the countdown; `panic: N of M other CPUs stopped` is not printed,
because the HAL stopped the other CPUs. On an x86_64 PC/AT machine with
`kmsg=quiet`, the HAL turns the logo off and draws again the last lines of its
early console, so the report is on the screen before the countdown and the reset.

When one CPU owns the panic and another CPU stops through the HAL, the second
cannot print the first's report. On x86_64 the HAL's NMI stops the owner, which
then never resets; so the second CPU waits `panic.wait=` plus five
seconds, and if the machine is still running it shows the console, draws its own
`fatal:` line and `panic: the CPU that owned the panic stopped; resetting in 2 s`,
waits two seconds and resets. When the owner's report had gone wrong, it resets
without drawing anything. On arm64 and riscv64 the owner is not stopped by the HAL
and resets within its own wait, before the second CPU's wait ends; the waiting CPU
is not counted as stopped, so that owner's `panic: N of M other CPUs stopped` line
names one fewer CPU than stopped. A second CPU waits and takes over only when the
policy resets; with `panic.action=halt` it stops.

The kernel log also gets one line at the start that says what a panic will do:
`panic: a panic reboots the machine after 10 s (panic.action=halt keeps it
stopped)`, `panic: a panic halts the machine (panic.action=halt)` or `panic: a
panic halts the machine: this platform has no reset for it`, and one more for
each parameter that was out of range or not used as written. Where the clock
counter cannot be read yet, the first line says `panic: a panic reboots the
machine after 10 s once the clock counter runs, and halts it until then`.
After a reset the kernel log of the new run starts empty; the screen is the
only record of the stop unless the machine has a serial line to log.

### 13.2 What a stop is, and what is not one

The policy covers the stops that the kernel's own code reaches through
`KERN_FATAL()`, the unresolved faults of its own code, and the stops that the HAL
reports itself: `HAL_FATAL()` and `HAL_ASSERT()` in the HAL and in the earliest
part of the kernel, a kernel stack that has run into its guard page, a double
fault, an NMI that reports a hardware error, and the places where the kernel's own
code calls `HAL_FATAL()` directly instead of `KERN_FATAL()`. For a stop of the HAL, the HAL prints its report, asks
the other CPUs to stop and, as its last step, calls the kernel, which then waits
and resets or stays stopped as `panic.action=` says
([hal-and-bsp](../architecture/hal-and-bsp.md#28-fatal-stops-and-kernel_fatal_handler)).
A fault in a user program ends that program with a signal and is not a panic.

The end of init is such a stop when init ran for a minute or more: the kernel
ends the other processes, writes the volumes out and then calls
`KERN_FATAL()` with the reason
([kernel-and-hal](../architecture/kernel-and-hal.md#when-init-ends)). An init
that ends within a minute of its start is not a stop of this kind: the kernel
leaves the machine idle with the reason on the screen, and `panic.action=`
and `panic.wait=` have no effect.

Some stops still halt the machine as before, whatever `panic.action=` says, with
the report of the HAL when it can print one; a watchdog, where one is armed
(`watchdog=`), still resets the machine:

- a stop before the kernel is entered, or before the kernel has read these
  parameters;
- a stop on a CPU that the HAL cannot name, which is a broken start: an arm64 or
  riscv64 CPU that has not set up its per-CPU record yet, or an i386 CPU whose
  APIC ID is not in the table. The HAL prints, asks the other CPUs to stop and
  halts the CPU without calling the kernel;
- a stop on an x86_64 CPU whose per-CPU state is damaged: once the console is
  published the report itself stops again, and the CPU halts with no report;
- a page fault in the kernel's own code while a CPU draws the report of a stop
  in the place of the CPU that owned it (section 13.1; x86_64, rare);
- a stop on a port that does not hand stops to the kernel yet (the PowerPC and
  68k Macintosh ports).

A stop in a secondary x86_64 CPU that is still starting, before its per-CPU state
is selected, can end in a processor reset (a triple fault) whatever the policy
says.

**Limit while the console is loud.** A HAL stop on a console that is not quiet
(`kmsg=quiet` is absent) draws its report through the text console, and waits
for the console's locks without a bound while it does. If the CPU that holds one
of them is stuck too, the report does not finish, and neither the countdown nor
the reset comes, even with `panic.action=reboot`; i386, arm64 and riscv64 also
have the case in which the CPU that holds the console's lock stops on its own
while another CPU reports. With a quiet console the report does not go through
the text console, and the limit does not apply. A `KERN_FATAL()` and a fault of the
kernel's code that reset by themselves (the default policy) are not affected,
since they print through a path that gives up the lock after a bounded time.
This limit stands until the HAL's report is drawn without waiting.

If a second panic happens while the first is being reported, the kernel does
not loop: it prints nothing more, stops the other CPUs, waits and resets. A
panic during the wait or the stop resets at once, and one during the reset
halts. A stop of the HAL on the CPU that owns the panic is such a second panic
(an NMI that reports a chipset error during the countdown, for example, resets
at once). A second CPU that panics while one is already reporting records its own
line in the kernel log and stops without printing, unless it is the CPU that
takes over (section 13.1).

### 13.3 Where the machine can reset

A panic resets by a way of its own that takes no lock and writes no log, because
the CPU that was stopped may have been holding either. The amd64 and i386 PC
platforms, the Raspberry Pi 5 and the VisionFive 2 have one. The others halt
after a panic and log that at the start, whatever `panic.action=` is, until
a reset is added to their platform unit
([hal-and-bsp](../architecture/hal-and-bsp.md#the-panic-reset)). A platform with no
readable counter, which a very early panic may also have, cannot keep the wait
and halts too.

### 13.4 Keeping the machine stopped

A machine that must stay stopped for a test or a debugger is started with
`panic.action=halt`: add the line `panic.action=halt` to `zedbsd.cfg` on a PC,
or ` panic.action=halt` to the line in `cmdline.txt` on a Raspberry Pi 5. On a
PC with the UEFI loader, a one-time `zedonce.cfg` carrying that line holds one
boot only, and holding Ctrl while the loader starts (section 8) adds it for
that one boot when the configuration has no `panic.action=` of its own. A
panic test is started the same way.

In a file (`zedbsd.cfg`, `zedonce.cfg`) every parameter is a line of its own,
with no blank and no comment (section 9). This `zedonce.cfg` runs a fault test
that leaves the machine stopped; the first line is the kernel, which a file
must always name:

```text
kernel=boot/vmunix
panic.action=halt
panic.test=20,fault
```

In `cmdline.txt` the parameters are one line, separated by a blank. The lines
below are alternatives, not one file; they are what a command line carries, and
a file would reject every one of them that holds a blank:

```text
panic.test=60
panic.test=30,fault
panic.wait=3 panic.test=20
panic.action=halt panic.test=20,fault
```

`panic.test=60` starts a fatal fault after 60 s, then the wait and the reset;
`panic.test=30,fault` a fault of the kernel's own code after 30 s;
`panic.test=30,hal` a stop reported by the HAL after 30 s;
`panic.wait=3 panic.test=20` a shorter wait; the last line adds the register
dump with the machine left stopped. In a file each of these parameters is its
own line.

## 14. Examples

```text
overlay-root=boot0:rootfs.img overlay-data=boot0:data.img swap0=boot0:swapfile
rootpart=PARTUUID=01234567-01 swap0=/dev/sda5 swap1=boot0:swapfile init=/sbin/init
boot1=UUID=1111-2222 overlay-root=boot0:rootfs.img overlay-data=boot1:data-work.img swap0=boot1:swapfile
```

These are errors:

```text
rootpart=/dev/sda2 overlay-root=boot0:rootfs.img overlay-data=boot0:data.img   # two root modes
overlay-root=boot2:rootfs.img overlay-data=boot0:data.img                      # boot2 undefined
boot1=UUID=1111-2222 boot2=UUID=1111-2222                                      # one partition, two slots
init=bin/sh                                                                    # not absolute
```

This is not an error, but the second source is left out:

```text
swap0=/dev/sda5 swap1=UUID=<the UUID of sda5>                                  # one source twice
```
