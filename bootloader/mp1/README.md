Moonphaser SoC v1 boot loader
=============================

The boot loader of the mp1 platform.  The boot ROM of the SoC loads the first
32 blocks of the SD card and runs them, which is stage 1.  Stage 1 loads
stage 2 from the card, and stage 2 loads the rest of the system from a FAT32
partition.  `stage2-probe.c` is a small stand-in for stage 2 that only reports
what stage 1 passed to it, for testing stage 1.

Card layout
-----------

The card has an MBR partition table.  Blocks are 512 bytes.

| Block | Contents |
| --- | --- |
| 0 | bytes 0 to 27: the header the boot ROM reads ("MPBT"); bytes 440 to 511: the disk signature, the partition table and `55 AA` |
| 1 to 31 | stage 1 (at most 15872 bytes) |
| 32 to 1023 | stage 2, with its 64-byte header (at most 496 KiB) |
| 1024 to 2015 | a copy of stage 2 |
| 2016 to 2047 | unused |
| 2048 and up | partitions; the first one must not start earlier |

A GPT cannot be used: its entries are in the blocks stage 1 occupies.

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
at block 32 is bad, the copy at block 1024 is tried.  It enters stage 2 with
the address of a record in `a0`: the magic "MPH1", a version, the size, whether
the card is addressed by block, the card's relative address, and which copy was
used.  Stage 2 goes on with the card without initializing it again.

The time limits and the card clock follow the CPU and peripheral clock rates
that the system registers report.

Stage 2 reads the first FAT32 partition of the MBR:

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
Without a ramdisk they are written as zero.  Nothing else of the tree changes.
The written tree is checked to its end, so that a damaged one stops the loader
here and not the firmware.  When `boot0=` is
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
| 0xC2 | the partition table or the FAT32 volume |
| 0xC3 | the configuration file |
| 0xC4 | a file is missing, too large, too small or empty |
| 0xC5 | the kernel's form |
| 0xC6 | the device tree |
| 0xCF | an exception |

The boot ROM's own codes are 0xAA and 0xE2 to 0xE7.

Writing a card image
--------------------

`tools/mp1-stage.py` writes to regular files only; copy the image to a card
with the usual tools.

    mp1-stage.py seal stage2.bin stage2.sealed
    mp1-stage.py install --stage1 stage1.bin --stage2 stage2.sealed card.img
    mp1-stage.py check card.img

`install` needs an image with an MBR whose first partition starts at block
2048 or later, and changes only the first 28 bytes of block 0.  If it is
interrupted, run it again.  `check` verifies the ROM's header, that stage 1 is
there (by its first instruction) and both copies of stage 2 as stage 1 does,
and prints the state of each copy; it fails when the ROM or stage 1 would stop.

Building and testing
--------------------

    /usr/bin/python3 tests/mp1-stage-host-test.py

builds stage 1 and the probe with clang and with zcc (`make toolchain-zcc`),
checks the results, runs the SD card code against a model of the controller and
a card, and tests the tool.

    sh tests/mp1-stage2-host-test.sh WORKDIR

tests stage 2 on the host against generated card images, and links stage 1 and
stage 2 for the SoC with clang and with zcc.  It needs dtc and mtools.

`make PLATFORM=mp1 bootloader` builds the loader and the firmware
(`mk/platform-mp1/bootloader.mk`).
