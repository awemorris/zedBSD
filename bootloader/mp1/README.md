Moonphaser SoC v1 boot loader
=============================

The boot loader of the mp1 platform.  The boot ROM of the SoC reads the header
in block 0 of the SD card, loads the 32 blocks it names (64 to 95) and runs
them, which is stage 1.  Stage 1 loads stage 2 from the card, and stage 2
loads the rest of the system from a FAT32 partition.  `stage2-probe.c` is a
small stand-in for stage 2 that only reports what stage 1 passed to it, for
testing stage 1.

Card layout
-----------

The card has a GPT or an MBR partition table.  Blocks are 512 bytes.

| Block | Contents |
| --- | --- |
| 0 | bytes 0 to 27: the header the boot ROM reads ("MPBT"); bytes 440 to 511: the MBR's table (the protective MBR of a GPT) and `55 AA` |
| 1 to 33 | the header and the entries of a GPT; unused with an MBR |
| 34 to 63 | unused |
| 64 | a copy of the header in block 0, the rest of the block zero |
| 65 to 95 | stage 1 (at most 15872 bytes) |
| 96 to 1055 | stage 2, with its 64-byte header (at most 480 KiB) |
| 1056 to 2015 | a copy of stage 2 |
| 2016 to 2047 | unused |
| 2048 and up | partitions; none may start earlier |
| the last 33 blocks | the backup of a GPT |

The card image of `mk/platform-mp1/tools/make-mp1-image.py` has a GPT whose
first usable block is 2048, so that partition tools put no partition over the
loader, with three partitions: `mp1-boot` (FAT32), `zedBSD-root-sd` (the UFS
root) and `zedBSD-swap`.  A GPT's entries must end before block 64 (at most
248 entries of 128 bytes), and at most 16 of them may be in use, as many as
the kernel takes.

The kernel finds the root by the `rootpart=` line of `zedbsd.cfg`:
`PARTLABEL=zedBSD-root` for the root in the ramdisk, `PARTLABEL=zedBSD-root-sd`
for the one on the card.  It chooses none when two partitions have the name
it looks for, so two cards written from the same image, or disks with
partitions of the same names, must not be attached at the same time.  A line
`rootpart=PARTUUID=4d503153-02`, which names a partition of a card with an
MBR, does not work on a card with a GPT.

Memory
------

| Address | Contents |
| --- | --- |
| 0xBF000000 | stage 1 as the ROM loads it (16 KiB); it is entered at 0xBF000200 |
| 0xBF004000 | stage 1's bss and stack, below 0xBF010000 |
| 0xBF010000 | the record stage 1 passes to stage 2 |
| 0xBF020000 | stage 2 (image and bss), up to 0xBF100000 |
| 0xBF100000 | stage 2's stack, down from 0xBF110000 |

Stages
------

Stage 1 initializes the SD card from the start (trying up to three times),
then reads stage 2: the header first, whose checksum is verified before
anything in it is used, then the rest, whose CRC-32 is verified.  If the slot
at block 96 is bad, the copy at block 1056 is tried.  It enters stage 2 with
the address of a record in `a0`: the magic "MPH1", a version, the size, whether
the card is addressed by block, the card's relative address, and which copy was
used.  Stage 2 goes on with the card without initializing it again.

The time limits and the card clock follow the CPU and peripheral clock rates
that the system registers report.

Stage 2 looks for a GPT when the table in block 0 has an entry of the
protective type, also in a hybrid MBR.  It takes the primary table, or the
backup when the primary is damaged, which it reports on the console.  The
table is used only if all of it is sound.  Of its partitions whose type is
Microsoft basic data or EFI System, it takes the first that holds a FAT32
volume with `/zedbsd.cfg`.  Without a GPT it takes the first FAT32 partition
of the MBR.  From that partition it reads:

| File | Contents | Limit |
| --- | --- | --- |
| `/zedbsd.cfg` | the configuration, in the format of the UEFI loader | 4096 bytes |
| `/sbi.bin` | the SBI firmware, placed at 0x80000000 | 1 MiB |
| `/mp1.dtb` | the device tree, placed at 0x80100000 | 520192 bytes |
| the file `kernel=` names | the riscv64 kernel, an ELF file placed at 0x80200000 | 16 MiB in memory |
| `/ramdisk.img` | the initial ramdisk, placed at 0x88000000; it may be absent | 922746880 bytes |

It finds every file and checks every size before the first long read.  The
kernel's parameter line, built from the configuration, and the range of the
ramdisk go into the device tree's `/chosen`, in the room the tree already has:
`bootargs` must be there, and with a ramdisk `linux,initrd-start` and
`linux,initrd-end` too; the last two, where they are there, take 8 bytes each.
Without a ramdisk they are written as zero.

The clock rates the SoC reports go into the tree too, so that one `mp1.dtb`
serves builds with different clocks; the firmware and the kernel take the rate
of the time counter from the tree.

| Register | Written into |
| --- | --- |
| CPU clock, 0x10010018 | `/cpus/timebase-frequency` and each cpu node's `clock-frequency` |
| peripheral clock, 0x1001001C | `clock-frequency` of `/clock-periph` and of `/soc/serial@10000000` |

Each value is a 4-byte number written over the one there.  The properties must
be there, except the serial port's.  A register that reads below 10 MHz or
above 1 GHz is not written, and the tree's own values stay.  Stage 2 says on the
console when it wrote a rate the tree did not have (`timebase 300000000 Hz`,
`peripheral clock 150000000 Hz`) and when a register is out of range.

Only the CPU clock may differ from build to build: the peripheral clock has to
stay 100 MHz, which the boot ROM assumes for the serial port and the card.

Nothing else of the tree changes.  The written tree is checked to its end, so
that a damaged one stops the loader here and not the firmware.  When `boot0=` is
omitted the line names the UUID of the FAT32 volume.  Stage 2 then enters the
firmware at 0x80000000 with 0 in `a0` and `a2` and the device tree's address
in `a1`.

The main part of stage 2, `boot-plan.c` and `fdt-fill.c`, touches no hardware,
so it also runs on a host: in the test, and in `tests/mp1-place.c`, which loads
a card image as stage 2 does and writes what would be in memory to files.

When a stage cannot go on, it writes one line `loader: what: how` to the
serial console, shows a code on the LEDs and waits.  It does not restart the
machine.

| LED | Meaning |
| --- | --- |
| 0xB1 | stage 1 cannot initialize the SD card |
| 0xB2 | neither copy of stage 2 can be read, or both are damaged (the probe also uses it for a bad record) |
| 0xC1 | the SD card cannot be read |
| 0xC2 | the partition table (GPT or MBR) or the FAT32 volume |
| 0xC3 | the configuration file |
| 0xC4 | a file is missing, too large, too small or empty |
| 0xC5 | the kernel's form |
| 0xC6 | the device tree |
| 0xCF | an exception |

When none of several partitions of a GPT can be used, stage 2 writes one line
for each and shows the code of the first one's reason, which may be 0xC1 or
0xC3.

The boot ROM's own codes are 0xAA and 0xE2 to 0xE7.

Writing a card image
--------------------

`tools/mp1-stage.py` writes to regular files only; copy the image to a card
with the usual tools.

    mp1-stage.py seal stage2.bin stage2.sealed
    mp1-stage.py install --stage1 stage1.bin --stage2 stage2.sealed card.img
    mp1-stage.py check card.img

`install` needs an image with a GPT or an MBR that names partitions, all
starting at block 2048 or later; a GPT's entries must not lie over the loader,
and a damaged primary GPT must be repaired first.  It writes the two copies of stage 2,
stage 1, the copy of the header and the first 28 bytes of block 0, in that
order and only where they differ.  If it is interrupted, run it again.  The
order protects only what is written in that order: a card that was cut off
while an image was being copied to it must be copied again.  `check` verifies
the ROM's header, that stage 1 is there (by its first instruction) and both
copies of stage 2 as stage 1 does, and prints the state of each copy, of the
copy of the header and of the partition table; it fails when the ROM or
stage 1 would stop.

After writing the image to a larger card, run `sgdisk -e` (or let `parted`
fix the table): the backup GPT moves to the end of the card and the old one
is removed.  `fdisk` `g` or `o`, `sgdisk -Z` and other tools that write
block 0 anew erase the ROM's header; run `install` again after them.

Building and testing
--------------------

    /usr/bin/python3 tests/mp1-stage-host-test.py

builds stage 1 and the probe with clang and with zcc (`make toolchain-zcc`),
checks the results, runs the SD card code against a model of the controller and
a card, and tests the tool.

    sh tests/mp1-stage2-host-test.sh WORKDIR

tests stage 2 on the host against generated card images, and links stage 1 and
stage 2 for the SoC with clang and with zcc.  It needs dtc and mtools.

    sh tests/boot-gpt-host-test.sh WORKDIR
    /usr/bin/python3 -I tests/mp1-image-host-test.py WORKDIR

test the loader's GPT reader beside the kernel's, and the card image tool.

`make PLATFORM=mp1 bootloader` builds the loader and the firmware
(`mk/platform-mp1/bootloader.mk`).
