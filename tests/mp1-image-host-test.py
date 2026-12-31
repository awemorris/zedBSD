#!/usr/bin/env python3

# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Tests the ramdisk of the Moonphaser SoC v1 card on the host:
mk/platform-mp1/tools/make-mp1-image.py, and what the kernel's GPT readers
find on a card moonphaser-soc's mp1-card.py makes with zedBSD's partitions.

    /usr/bin/python3 -I tests/mp1-image-host-test.py WORKDIR

moonphaser-soc's source is taken from MP1_SOC_DIR, or from the cache of the
build (make PLATFORM=mp1 firmware).  WORKDIR is made if it is missing and
nothing is removed from it: each run makes a directory of its own in it.  The
test makes every input itself and checks the images against block numbers and
values written here by hand; the root and the swap are given to mp1-card.py as
mk/platform-mp1/image.mk gives them.  No file it or the tools write can grow past
2 GiB.  The last line is PASS or FAIL; the status is 77 when a tool or the
source is missing.  It needs gcc, dtc, mtools, sfdisk and /usr/bin/python3.
"""

import os
import random
import re
import resource
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "mk/platform-mp1/tools/make-mp1-image.py"
PYTHON = "/usr/bin/python3"
SFDISK = "/usr/sbin/sfdisk"
SGDISK = "/usr/sbin/sgdisk"
MIB = 1048576

# The most any file may grow to while the test runs.
FILE_LIMIT = 2 << 30


def soc_directory():
    """Returns where moonphaser-soc's source is: MP1_SOC_DIR, or the build's
    cache of the commit firmware.mk names."""
    named = os.environ.get("MP1_SOC_DIR")
    if named:
        return Path(named).resolve()
    text = (ROOT / "mk/platform-mp1/firmware.mk").read_text()
    revision = re.search(r"^override MP1_SOC_REVISION := ([0-9a-f]{40})$", text, re.MULTILINE).group(1)
    return ROOT / "build/sources/firmware/moonphaser-soc" / revision


SOC = soc_directory()
STAGE_TOOL = SOC / "fw/mp1-bootloader/tools/mp1-stage.py"
CARD_TOOL = SOC / "fw/mp1-bootloader/tools/mp1-card.py"

# GUIDs as their 16 bytes lie in a GPT: the first three fields little-endian.
TYPE_UFS = "b67c6e51cf6ed6118ff800022d09712b"
TYPE_SWAP = "b57c6e51cf6ed6118ff800022d09712b"
RAMDISK_DISK = "4264657a4452764ba1726d703172616d"
RAMDISK_ROOT = "4264657a4452764ba1726d7031727431"

# The names the kernel finds the root and the swap by, on the card after the
# boot partition.
ROOT_NAME = "zedBSD-root-sd"
SWAP_NAME = "zedBSD-swap"

FAILURES = []
CHECKS = [0]


def check(condition, what):
    """Counts one check and notes it when it fails."""
    CHECKS[0] += 1
    if not condition:
        FAILURES.append(what)
        print("FAIL: %s" % what)


def run(command, timeout=600):
    """Runs a command and returns its result."""
    return subprocess.run([str(part) for part in command], capture_output=True, timeout=timeout)


def tool(*arguments):
    """Runs the ramdisk's tool."""
    return run([PYTHON, "-I", TOOL, *arguments])


def card(*arguments):
    """Runs moonphaser-soc's card tool."""
    return run([PYTHON, "-I", CARD_TOOL, *arguments])


def expect_status(result, status, what):
    """Checks a command's exit status."""
    check(result.returncode == status,
          "%s: status %d, not %d: %s" % (what, result.returncode, status,
                                        result.stderr.decode(errors="replace").strip()))


def write(path, data):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(data)
    return path


def crc32(data):
    """The CRC-32 of a GPT, bit by bit."""
    crc = 0xFFFFFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = (crc >> 1) ^ (0xEDB88320 if crc & 1 else 0)
    return crc ^ 0xFFFFFFFF


def expected_gpt(total, disk, first_usable, partitions):
    """Returns blocks 0 to 33 and the last 33 blocks of a disk of total blocks,
    as the UEFI specification lays them out.  partitions are (type, GUID,
    first block, last block, name)."""
    mbr = bytearray(512)
    mbr[446:462] = b"\x00\x00\x02\x00\xee\xff\xff\xff" + struct.pack("<II", 1, total - 1)
    mbr[510:512] = b"\x55\xaa"

    entries = bytearray(128 * 128)
    for index, (kind, guid, first, last, name) in enumerate(partitions):
        entries[128 * index:128 * index + 128] = (
            bytes.fromhex(kind) + bytes.fromhex(guid) + struct.pack("<QQQ", first, last, 0)
            + name.encode("utf-16-le").ljust(72, b"\0"))

    def header(current, alternate, table):
        block = bytearray(b"EFI PART" + b"\x00\x00\x01\x00" + struct.pack("<IIIQQQQ", 92, 0, 0, current,
                                                                           alternate, first_usable, total - 34)
                          + bytes.fromhex(disk) + struct.pack("<QIII", table, 128, 128, crc32(entries)))
        block[16:20] = struct.pack("<I", crc32(block))
        return bytes(block).ljust(512, b"\0")

    primary = bytes(mbr) + header(1, total - 1, 2) + bytes(entries)
    backup = bytes(entries) + header(total - 1, 1, total - 33)
    return primary, backup


def verify_with_tools(image, name):
    """Checks that sfdisk and, when it is there, sgdisk find no fault."""
    result = run([SFDISK, "--verify", image], 60)
    check(result.returncode == 0 and b"No errors detected" in result.stdout,
          "%s: sfdisk --verify: %r" % (name, result.stdout))
    if shutil.which(SGDISK) is None:
        print("skipped: %s: no sgdisk" % name)
        return
    result = run([SGDISK, "-v", image], 60)
    check(result.returncode == 0 and b"No problems found" in result.stdout,
          "%s: sgdisk -v: %r" % (name, result.stdout))


# The inputs.


def make_dtb(work, name, bootargs, start, end):
    """Compiles a small tree with the given command line and ramdisk range."""
    lines = ["/dts-v1/;", "/ {", "\t#address-cells = <2>;", "\t#size-cells = <2>;", "\tchosen {",
             "\t\tbootargs = [%s];" % " ".join("%02x" % byte for byte in bootargs),
             "\t\tlinux,initrd-start = <0x%x 0x%x>;" % (start >> 32, start & 0xffffffff),
             "\t\tlinux,initrd-end = <0x%x 0x%x>;" % (end >> 32, end & 0xffffffff),
             "\t};", "\tmemory@80000000 {", "\t\tdevice_type = \"memory\";",
             "\t\treg = <0x0 0x80000000 0x0 0x40000000>;", "\t};", "};", ""]
    source = write(work / (name + ".dts"), "\n".join(lines).encode())
    target = work / (name + ".dtb")
    result = run(["dtc", "-q", "-I", "dts", "-O", "dtb", "-o", target, source], 60)
    if result.returncode != 0:
        raise SystemExit("dtc failed: %s" % result.stderr.decode())
    return target


def make_kernel(work, generator):
    """Writes a 1,000,000 byte ELF kernel with one segment at 0x80200000."""
    base = 0xffffffff80000000
    image = bytearray(generator.randbytes(1000000))
    header = struct.pack("<4sBBBB8xHHIQQQIHHHHHH", b"\x7fELF", 2, 1, 1, 0, 2, 243, 1,
                         base, 64, 0, 0, 64, 56, 1, 0, 0, 0)
    table = struct.pack("<IIQQQQQQ", 1, 5, 0x1000, base, 0x80200000, 0x5000, 0x5000, 0x1000)
    image[:len(header + table)] = header + table
    return write(work / "vmunix", bytes(image))


def make_inputs(work):
    """Makes the files of a card, and a 3 MiB root and a 1.5 MiB swap."""
    generator = random.Random(488)
    files = work / "inputs"
    inputs = {}
    inputs["stage1"] = write(files / "stage1.bin", struct.pack("<I", 0x30401073) + generator.randbytes(5000))
    raw = write(files / "stage2.raw", bytes(64) + generator.randbytes(20000))
    inputs["stage2"] = files / "stage2.bin"
    result = run([PYTHON, "-I", STAGE_TOOL, "seal", raw, inputs["stage2"]], 60)
    if result.returncode != 0:
        raise SystemExit("seal failed: %s" % result.stderr.decode())
    inputs["sbi"] = write(files / "sbi.bin", generator.randbytes(4096))
    inputs["dtb"] = make_dtb(files, "mp1", bytes(3072), 0, 0)
    inputs["kernel"] = make_kernel(files, generator)
    inputs["config"] = write(files / "zedbsd.cfg",
                             b"kernel=vmunix\nrootpart=PARTLABEL=zedBSD-root\ncpus=1\n")
    inputs["root"] = write(files / "root.img", generator.randbytes(3 * MIB))
    inputs["ramdisk-root"] = write(files / "ramdisk-root.img", generator.randbytes(2 * MIB))
    inputs["swap"] = write(files / "swap.img", generator.randbytes(3 * MIB // 2))
    return inputs


# tree


def listing(directory):
    """Returns every path below a directory with its mode or link target."""
    found = {}
    for path, directories, names in os.walk(directory):
        for name in directories + names:
            full = os.path.join(path, name)
            relative = os.path.relpath(full, directory)
            status = os.lstat(full)
            if os.path.islink(full):
                found[relative] = ("link", os.readlink(full))
            elif os.path.isdir(full):
                found[relative] = ("directory", status.st_mode & 0o7777)
            else:
                found[relative] = ("file", status.st_mode & 0o7777)
    return found


def test_tree(work):
    source = work / "tree-source"
    for name, mode in (("bin", 0o755), ("etc", 0o755), ("tmp", 0o1777), ("usr", 0o755),
                       ("usr/share", 0o755), ("usr/share/licenses", 0o755),
                       ("usr/share/licenses/a", 0o755), ("var", 0o755), ("root", 0o700)):
        (source / name).mkdir(parents=True, exist_ok=True)
        os.chmod(source / name, mode)
    for name, data, mode in (("bin/sh", b"shell", 0o755), ("etc/shadow", b"secret", 0o600),
                             ("etc/passwd", b"users", 0o644), ("tmp/left", b"left", 0o644),
                             ("usr/share/licenses/a/LICENSE", b"zlib", 0o644)):
        write(source / name, data)
        os.chmod(source / name, mode)
    os.symlink("sh", source / "bin/[")
    os.symlink("../run", source / "var/run")
    os.chmod(source, 0o755)

    names = write(work / "tree.list", (b"# The small root.\n\n/bin/\n/etc/\n/tmp/\n/root/\n"
                                       b"/usr/share/licenses/**\n/bin/sh\n/bin/[\n/etc/shadow\n/var/run\n"))
    target = work / "tree-output"
    expect_status(tool("tree", "--from", source, "--list", names, target), 0, "tree")

    # What the list names, and the directories above it; nothing else.
    expected = {
        "bin": ("directory", 0o755), "bin/sh": ("file", 0o755), "bin/[": ("link", "sh"),
        "etc": ("directory", 0o755), "etc/shadow": ("file", 0o600),
        "tmp": ("directory", 0o1777), "root": ("directory", 0o700),
        "usr": ("directory", 0o755), "usr/share": ("directory", 0o755),
        "usr/share/licenses": ("directory", 0o755), "usr/share/licenses/a": ("directory", 0o755),
        "usr/share/licenses/a/LICENSE": ("file", 0o644),
        "var": ("directory", 0o755), "var/run": ("link", "../run"),
    }
    found = listing(target)
    check(found == expected, "tree: the output is %r" % found)
    check((target / "bin/sh").read_bytes() == b"shell", "tree: bin/sh's contents")
    check((target / "etc/shadow").read_bytes() == b"secret", "tree: etc/shadow's contents")

    result = tool("tree", "--from", source, "--list", names, target)
    expect_status(result, 1, "tree into an existing directory")

    missing = write(work / "missing.list", b"/bin/sh\n/nope\n/bin/nothing\n")
    result = tool("tree", "--from", source, "--list", missing, work / "tree-missing")
    expect_status(result, 1, "tree with missing files")
    text = result.stderr.decode()
    check("/nope" in text and "/bin/nothing" in text, "tree: both missing names: %s" % text)
    check(not (work / "tree-missing").exists(), "tree: no output when files are missing")

    dots = write(work / "dots.list", b"/bin/../etc/passwd\n")
    expect_status(tool("tree", "--from", source, "--list", dots, work / "tree-dots"), 1, "tree with ..")


# ramdisk


def test_ramdisk(work, inputs):
    output = work / "ramdisk.img"
    expect_status(tool("ramdisk", "--root", inputs["ramdisk-root"], "--size-mib", 4, output), 0, "ramdisk")

    # The whole image: the GPT of one partition zedBSD-root at block 2048, the
    # first usable block 34, the root and zeros.
    primary, backup = expected_gpt(8192, RAMDISK_DISK, 34,
                                   [(TYPE_UFS, RAMDISK_ROOT, 2048, 6143, "zedBSD-root")])
    root = inputs["ramdisk-root"].read_bytes()
    expected = bytearray(4 * MIB)
    expected[:len(primary)] = primary
    expected[MIB:MIB + len(root)] = root
    expected[-len(backup):] = backup
    check(output.read_bytes() == bytes(expected), "ramdisk: every byte")
    verify_with_tools(output, "ramdisk")

    wrong = work / "ramdisk-wrong.img"
    expect_status(tool("ramdisk", "--root", inputs["ramdisk-root"], "--size-mib", 5, wrong), 1,
                  "ramdisk with a wrong size")
    check(not wrong.exists(), "ramdisk: no output on a wrong size")
    return output


def test_refusals(work):
    """A root that cannot be read, or that the output is, leaves both as they
    were."""
    files = work / "refusals"
    files.mkdir()
    locked = write(files / "locked.img", bytes(MIB))
    os.chmod(locked, 0)
    if os.geteuid() != 0:
        output = write(files / "ramdisk.img", b"untouched")
        result = tool("ramdisk", "--root", locked, "--size-mib", 3, output)
        expect_status(result, 1, "ramdisk of a root that cannot be read")
        check(output.read_bytes() == b"untouched", "refusals: the ramdisk is unchanged")
        check(not (files / "ramdisk.img.partial").exists(), "refusals: no partial ramdisk")

    # The root by its own name, or the file written first as another name of it.
    contents = bytes(range(256)) * (MIB // 256)
    root = write(files / "root.img", contents)
    result = tool("ramdisk", "--root", root, "--size-mib", 3, root)
    expect_status(result, 1, "ramdisk onto its root")
    check("the same file as --root" in result.stderr.decode(), "refusals: %s" % result.stderr.decode())
    check(root.read_bytes() == contents, "refusals: the root written onto")
    os.link(root, files / "linked.img.partial")
    result = tool("ramdisk", "--root", root, "--size-mib", 3, files / "linked.img")
    expect_status(result, 1, "ramdisk through a link of its root")
    check(root.read_bytes() == contents, "refusals: the root linked")
    check(not (files / "linked.img").exists(), "refusals: no ramdisk through a link")


# the card


def image_partition(variable):
    """Returns the name and the GPT type mk/platform-mp1/image.mk gives a
    partition, as mp1-card.py takes them."""
    text = (ROOT / "mk/platform-mp1/image.mk").read_text()
    match = re.search(r"^%s = ([^,\n]+,[^,\n]+),\$\(\w+\)$" % variable, text, re.MULTILINE)
    if match is None:
        raise SystemExit("FAIL: mk/platform-mp1/image.mk has no %s line" % variable)
    return match.group(1)


def card_arguments(inputs, ramdisk):
    """The options the build gives mp1-card.py, with a 129 MiB boot
    partition."""
    arguments = []
    for option in ("stage1", "stage2", "sbi", "dtb", "kernel", "config"):
        arguments += ["--" + option, inputs[option]]
    arguments += ["--ramdisk", ramdisk,
                  "--partition", "%s,%s" % (image_partition("MP1_ROOT_PARTITION"), inputs["root"]),
                  "--partition", "%s,%s" % (image_partition("MP1_SWAP_PARTITION"), inputs["swap"]),
                  "--volume-label", "ZEDBSD", "--boot-mib", 129]
    return arguments


def make_card(work, inputs, ramdisk):
    image = work / "card.img"
    arguments = card_arguments(inputs, ramdisk)
    expect_status(card("disk", *arguments, image), 0, "disk")
    expect_status(card("check", *arguments, image), 0, "check")
    return image


def test_card_entries(image):
    """The entries of the root and the swap in the card's GPT have zedBSD's
    types and names."""
    with image.open("rb") as stream:
        stream.seek(1024)
        entries = stream.read(3 * 128)
    for index, name, kind in ((1, ROOT_NAME, TYPE_UFS), (2, SWAP_NAME, TYPE_SWAP)):
        entry = entries[128 * index:128 * (index + 1)]
        check(entry[:16].hex() == kind, "card: partition %d has type %s, not %s" % (index + 1, entry[:16].hex(), kind))
        found = entry[56:].decode("utf-16-le", errors="replace").rstrip("\0")
        check(found == name, "card: partition %d is named %r, not %r" % (index + 1, found, name))


PARTITION_PROGRAM = r"""
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <drivers/disklabel/disklabel.h>
#include <drivers/kapi/disk.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/partition.h>

static FILE *image;

int disk_read(struct disk *disk, uint64_t lba, uint32_t blocks, void *buffer)
{
	(void)disk;
	if (fseek(image, (long)(lba * 512U), SEEK_SET) != 0)
		return -1;
	return fread(buffer, 512U, blocks, image) == blocks ? 0 : -1;
}

void disk_set_table(struct disk *disk, const char *table) { (void)disk; (void)table; }

void *kern_malloc(size_t bytes) { return malloc(bytes); }
void *kern_calloc(size_t count, size_t size) { return calloc(count, size); }
void kern_free(void *memory) { free(memory); }

void kern_logf(const char *format, ...)
{
	va_list arguments;

	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
}

int main(int argc, char **argv)
{
	struct partition entries[16];
	struct disk *disk;
	int count, index;
	long size;

	if (argc != 2)
		return 2;
	image = fopen(argv[1], "rb");
	if (image == NULL || fseek(image, 0, SEEK_END) != 0)
		return 1;
	size = ftell(image);
	disk = calloc(1, sizeof(*disk));
	disk->d_block_size = 512U;
	disk->d_block_count = (uint64_t)size / 512U;
	memset(entries, 0, sizeof(entries));
	count = drv_partition_scheme_pcat_auto.scan(&drv_partition_scheme_pcat_auto, disk, entries, 16);
	printf("count %d\n", count);
	for (index = 0; index < count; index++)
		if (entries[index].p_block_count != 0)
			printf("%llu %llu %s %s\n", (unsigned long long)entries[index].p_start_block,
			       (unsigned long long)entries[index].p_block_count, entries[index].p_uuid,
			       entries[index].p_label);
	free(disk);
	fclose(image);
	return 0;
}
"""


def build_partitions(work):
    """Builds the program that reads a card with the kernel's pcat, GPT and MBR
    readers."""
    source = write(work / "partitions.c", PARTITION_PROGRAM.encode())
    program = work / "partitions"
    result = run(["gcc", "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                  "-fno-sanitize-recover=all", "-I", ROOT / "include", source,
                  ROOT / "src/drivers/disklabel/pcat.c", ROOT / "src/drivers/disklabel/gpt.c",
                  ROOT / "src/drivers/disklabel/mbr.c", "-o", program], 600)
    check(result.returncode == 0, "partitions: builds: %s" % result.stderr.decode(errors="replace"))
    return program if result.returncode == 0 else None


# What the kernel finds on the card with the swap.
CARD_PARTITIONS = ["count 3",
                   "2048 264192 7a656442-5244-4b76-a172-6d7031707431 mp1-boot",
                   "266240 6144 7a656442-5244-4b76-a172-6d7031707432 " + ROOT_NAME,
                   "272384 4096 7a656442-5244-4b76-a172-6d7031707433 " + SWAP_NAME]


def check_partitions(program, image, name):
    """Checks the partitions the kernel finds on a card."""
    result = run([program, image], 60)
    expect_status(result, 0, name)
    found = result.stdout.decode().splitlines()
    check(found == CARD_PARTITIONS, "%s: %r %s" % (name, found, result.stderr.decode(errors="replace")))


def copy_card(image, target, extra=0):
    """Copies the card and grows it by extra bytes, as writing the image to a
    larger card does.  The copy stays sparse."""
    with image.open("rb") as source, target.open("wb") as stream:
        offset = 0
        while chunk := source.read(MIB):
            if chunk.count(0) != len(chunk):
                stream.seek(offset)
                stream.write(chunk)
            offset += len(chunk)
        stream.truncate(offset + extra)
    return target


def damage(image, offset):
    with image.open("r+b") as stream:
        stream.seek(offset)
        byte = stream.read(1)
        stream.seek(offset)
        stream.write(bytes([byte[0] ^ 0xff]))


def test_partitions(work, image):
    """Reads the card, one with a broken primary GPT and one that has grown with
    the kernel's readers."""
    files = work / "partitions-test"
    files.mkdir()
    program = build_partitions(files)
    if program is None:
        return
    broken = copy_card(image, files / "broken.img")
    damage(broken, 512 + 40)
    grown = copy_card(image, files / "grown.img", 100 * MIB)
    for name, written in (("made", image), ("broken-primary", broken), ("grown", grown)):
        check_partitions(program, written, "partitions, %s" % name)


def main():
    if len(sys.argv) != 2:
        print("usage: %s WORKDIR" % sys.argv[0], file=sys.stderr)
        return 2
    for name in ("gcc", "dtc", "mformat", "mcopy", "mdir", SFDISK, PYTHON):
        if shutil.which(name) is None:
            print("SKIP: no %s" % name)
            return 77
    if not (SOC / "fw/mp1-bootloader").is_dir():
        print("SKIP: no moonphaser-soc source in %s; run \"make PLATFORM=mp1 firmware\" or set MP1_SOC_DIR" % SOC)
        return 77

    # Every file the test and the tools write is limited.
    hard = resource.getrlimit(resource.RLIMIT_FSIZE)[1]
    limit = FILE_LIMIT if hard == resource.RLIM_INFINITY else min(FILE_LIMIT, hard)
    resource.setrlimit(resource.RLIMIT_FSIZE, (limit, limit))

    top = Path(sys.argv[1]).resolve()
    top.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="run-", dir=top))
    os.environ["TMPDIR"] = str(work)
    os.umask(0o022)

    inputs = make_inputs(work)
    test_tree(work)
    ramdisk = test_ramdisk(work, inputs)
    test_refusals(work)
    image = make_card(work, inputs, ramdisk)
    test_card_entries(image)
    test_partitions(work, image)

    print("%d checks in %s" % (CHECKS[0], work))
    if FAILURES:
        print("FAIL: %d checks failed" % len(FAILURES))
        return 1
    print("PASS")
    return 0


if __name__ == "__main__":
    sys.exit(main())
