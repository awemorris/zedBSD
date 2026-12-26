#!/usr/bin/python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Builds the Moonphaser boot loader's stage 1 and probe stage 2, tests sd.c
against a model (tests/mp1-sd-host-test.c) and tests
bootloader/mp1/tools/mp1-stage.py.

    /usr/bin/python3 tests/mp1-stage-host-test.py [WORKDIR]

Without WORKDIR a new directory is made under build/tmp; nothing is removed.
The build uses build/llvm (clang) and build/zcc (made by "make toolchain-zcc").
The last line is PASS, FAIL, or SKIP (exit status 77) when a toolchain is
missing.  The addresses and the card layout below are
written here again from the specification, not taken from the sources under test.
"""

import importlib.util
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCE = os.path.join(ROOT, "bootloader", "mp1")
TOOL = os.path.join(SOURCE, "tools", "mp1-stage.py")
LLVM = os.path.join(ROOT, "build", "llvm", "bin")
ZCC = os.path.join(ROOT, "build", "zcc", "bin")

FLAGS = ["-march=rv64ima_zicsr_zifencei", "-mabi=lp64", "-mcmodel=medany",
         "-ffreestanding", "-fno-pic", "-Os", "-Wall", "-Wextra", "-Werror"]

COMMON_C = ["sd", "uart", "crc32", "stop"]
STAGE_OBJECTS = {
    "stage1": ["stage1-entry", "stage1"],
    "stage2": ["stage2-entry", "stage2-probe"],
}

# The card layout, in 512-byte blocks.  The ROM loads 32 blocks from block 64:
# a copy of the header and then stage 1.  Stage 2's slots are 960 blocks each.
BLOCK = 512
STAGE1_START_LBA = 64
STAGE1_SECTORS = 32
HEADER_COPY_LBA = 64
STAGE1_LBA = 65
STAGE1_MAX = 15872
STAGE2_LBA = 96
STAGE2_COPY_LBA = 1056
STAGE2_SLOT = 960
STAGE2_MAX = 491520
PARTITION_LBA = 2048
IMAGE_BLOCKS = 4096

# A GPT of 128 entries: the table's blocks, the type of a partition of FAT32
# (basic data) and of another one (zedBSD's), as the table stores them.
GPT_TABLE_BLOCKS = 32
TYPE_BASIC_DATA = bytes.fromhex("a2a0d0ebe5b9334487c068b6b72699c7")
TYPE_OTHER = bytes.fromhex("b67c6e51cf6ed6118ff800022d09712b")

# The header the ROM reads: magic, first block, blocks, load and entry.
ROM_HEADER = struct.pack("<7I", 0x5442504D, STAGE1_START_LBA, STAGE1_SECTORS, 0xBF000000, 0, 0xBF000200, 0)

failures = []
checks = 0


def expect(condition, message):
    """Counts one check and records a failure."""
    global checks
    checks += 1
    if not condition:
        failures.append(message)
        print("FAIL: " + message)


def run(command, what):
    """Runs a command that must succeed and print nothing."""
    result = subprocess.run(command, capture_output=True, text=True, timeout=300)
    output = result.stdout + result.stderr
    expect(result.returncode == 0 and output == "",
           "%s: status %d\n%s\n%s" % (what, result.returncode, " ".join(command), output))
    return result.returncode == 0


def capture(command):
    """Returns the standard output of a command that must succeed."""
    result = subprocess.run(command, capture_output=True, text=True, timeout=300)
    expect(result.returncode == 0, "%s: %s" % (" ".join(command), result.stderr))
    return result.stdout


def tool(*arguments):
    """Runs mp1-stage.py and returns its status, output and error text."""
    result = subprocess.run([sys.executable, TOOL] + list(arguments),
                            capture_output=True, text=True, timeout=300)
    return result.returncode, result.stdout, result.stderr


def read(path):
    """Returns the bytes of a file."""
    with open(path, "rb") as stream:
        return stream.read()


def write(path, data):
    """Writes a file."""
    with open(path, "wb") as stream:
        stream.write(data)


def symbols(elf):
    """Returns the addresses of the symbols of a linked file."""
    table = {}
    for line in capture([os.path.join(LLVM, "llvm-nm"), elf]).splitlines():
        parts = line.split()
        if len(parts) == 3:
            table[parts[2]] = int(parts[0], 16)
    return table


def build_rvcscan(work):
    """Builds the compressed-instruction scanner for the host."""
    scanner = os.path.join(work, "rvcscan")
    source = os.path.join(ROOT, "userland", "base", "cc", "tests", "rvcscan.c")
    run(["cc", "-O1", "-o", scanner, source], "build rvcscan")
    return scanner


def build(name, work, scanner):
    """Builds both stages with one toolchain and checks the result."""
    out = os.path.join(work, name)
    os.makedirs(out, exist_ok=True)
    if name == "clang":
        compile_command = [os.path.join(LLVM, "clang"), "--target=riscv64-unknown-elf"]
        link = [os.path.join(LLVM, "ld.lld")]
        objcopy = os.path.join(LLVM, "llvm-objcopy")
    else:
        # zcc carries no headers of its own; the tree's are those of its sysroot.
        compile_command = [os.path.join(ZCC, "cc"), "--target=riscv64-unknown-zedbsd",
                           "-nostdinc", "-isystem", os.path.join(ROOT, "include", "libc")]
        link = [os.path.join(ZCC, "ld"), "-m", "elf64lriscv"]
        objcopy = os.path.join(ZCC, "objcopy")

    units = [(unit, unit + ".c") for unit in COMMON_C]
    units += [("stage1", "stage1.c"), ("stage2-probe", "stage2-probe.c"),
              ("stage1-entry", "stage1.S"), ("stage2-entry", "stage2.S")]
    for unit, source in units:
        run(compile_command + FLAGS + ["-c", os.path.join(SOURCE, source),
                                        "-o", os.path.join(out, unit + ".o")],
            "%s: compile %s" % (name, source))

    built = {}
    for stage in ("stage1", "stage2"):
        elf = os.path.join(out, stage + ".elf")
        flat = os.path.join(out, stage + ".bin")
        objects = [os.path.join(out, unit + ".o") for unit in STAGE_OBJECTS[stage] + COMMON_C]
        if not run(link + ["-T", os.path.join(SOURCE, stage + ".ld"), "-o", elf] + objects,
                   "%s: link %s" % (name, stage)):
            return None
        run([objcopy, "-O", "binary", elf, flat], "%s: flatten %s" % (name, stage))

        undefined = capture([os.path.join(LLVM, "llvm-nm"), "-u", elf]).strip()
        expect(undefined == "", "%s: %s has undefined symbols: %s" % (name, stage, undefined))
        result = subprocess.run([scanner, "--linked", elf], capture_output=True, text=True, timeout=300)
        expect(result.returncode == 0, "%s: rvcscan %s: %s%s" % (name, stage, result.stdout, result.stderr))
        built[stage] = (elf, flat)

    check_layout(name, built)
    return built


def check_layout(name, built):
    """Checks the entry, bss and stack addresses of the linked stages."""
    ranges = {
        "stage1": (0xBF000200, 0xBF004000, 0xBF00F000, 0xBF010000),
        "stage2": (0xBF020040, 0xBF020040, 0xBF100000, 0xBF110000),
    }
    for stage, (entry, bss_low, bss_high, stack) in ranges.items():
        elf, flat = built[stage]
        table = symbols(elf)
        expect(table.get("_start") == entry, "%s: %s: _start is %#x" % (name, stage, table.get("_start", 0)))
        expect(table.get("__bss_start", 0) >= bss_low and table.get("__bss_end", bss_high + 1) <= bss_high,
               "%s: %s: bss %#x..%#x" % (name, stage, table.get("__bss_start", 0), table.get("__bss_end", 0)))
        expect(table.get("__stack_top") == stack, "%s: %s: stack top" % (name, stage))

        listing = capture([os.path.join(LLVM, "llvm-objdump"), "-d", "--no-show-raw-insn", elf])
        first = re.search(r"^\s*([0-9a-f]+):", listing[listing.find("<_start>:"):], re.M)
        expect(first is not None and int(first.group(1), 16) == entry,
               "%s: %s: the first instruction of _start" % (name, stage))
        expect(re.search(r"\bgp\b", listing) is None, "%s: %s uses gp" % (name, stage))
        start = listing[listing.find("<_start>:"):listing.find("<trap_entry>:")]
        expect("\tsd\tzero" in start, "%s: %s: _start clears bss" % (name, stage))
        expect(0 <= start.find("\tsd\tzero") < start.find("mtvec"),
               "%s: %s: the trap vector is set before bss is clear" % (name, stage))
        print("%s: %s is %d bytes, entry %#x, bss %#x..%#x" %
              (name, stage, os.path.getsize(flat), entry, table.get("__bss_start", 0), table.get("__bss_end", 0)))

    expect(os.path.getsize(built["stage1"][1]) <= STAGE1_MAX, "%s: stage 1 is too large" % name)
    expect(read(built["stage2"][1])[:64] == bytes(64), "%s: stage 2 has no empty header place" % name)


def test_crc32(work):
    """Compares crc32.c with zlib's CRC-32."""
    harness = os.path.join(work, "crc32-harness.c")
    write(harness, b'#include <stdio.h>\n#include "mp1.h"\n'
                   b"static unsigned char data[5000];\n"
                   b"int main(void)\n{\n\tsize_t size;\n\tsize = fread(data, 1, sizeof(data), stdin);\n"
                   b'\tprintf("%08x\\n", (unsigned)mp1_crc32(data, size));\n\treturn 0;\n}\n')
    program = os.path.join(work, "crc32-harness")
    run(["cc", "-O1", "-Wall", "-Wextra", "-Werror", "-I", SOURCE, harness,
         os.path.join(SOURCE, "crc32.c"), "-o", program], "build the crc32 harness")

    generator = random.Random(1)
    samples = [b"", b"123456789"]
    samples += [bytes(generator.randrange(256) for _ in range(size)) for size in (1, 2, 3, 59, 60, 511, 4096)]
    for sample in samples:
        result = subprocess.run([program], input=sample, capture_output=True, timeout=60)
        expect(result.stdout.strip() == b"%08x" % zlib.crc32(sample), "crc32 of %d bytes" % len(sample))
    expect(zlib.crc32(b"123456789") == 0xCBF43926, "zlib's check value")


def test_sd_model(work):
    """Builds sd.c against the model of the controller and card, and runs it."""
    directory = os.path.join(work, "sd-model")
    os.makedirs(directory, exist_ok=True)
    header = read(os.path.join(SOURCE, "mp1.h")).decode()
    start = header.index("/* The device accesses. */")
    end = header.index("/* The clocks of the SoC. */")
    accesses = ("uint32_t mp1_read32(uintptr_t address);\n"
                "void mp1_write32(uintptr_t address, uint32_t value);\n"
                "uint64_t mp1_time(void);\n\n")
    write(os.path.join(directory, "mp1.h"), (header[:start] + accesses + header[end:]).encode())
    shutil.copyfile(os.path.join(SOURCE, "sd.c"), os.path.join(directory, "sd.c"))

    program = os.path.join(directory, "sd-test")
    if not run(["cc", "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all", "-I", directory, os.path.join(directory, "sd.c"),
                os.path.join(ROOT, "tests", "mp1-sd-host-test.c"), "-o", program], "build the sd model test"):
        return
    result = subprocess.run([program], capture_output=True, text=True, timeout=120)
    print("sd model: " + result.stdout.strip())
    expect(result.returncode == 0, "sd model test: %d %s%s" % (result.returncode, result.stdout, result.stderr))


def stage2_header(body, **changes):
    """Builds a sealed stage 2 from the header table; changes override fields."""
    fields = {"magic": 0x3253504D, "version": 1, "size": 64 + len(body), "entry": 64,
              "load_low": 0xBF020000, "load_high": 0, "payload_crc": zlib.crc32(body)}
    fields.update(changes)
    head = struct.pack("<7I", fields["magic"], fields["version"], fields["size"], fields["entry"],
                       fields["load_low"], fields["load_high"], fields["payload_crc"])
    head += bytes(32)
    head += struct.pack("<I", zlib.crc32(head))
    return head + body


def mbr_image(start=PARTITION_LBA, signature=True, blocks=IMAGE_BLOCKS):
    """Builds a card image with an MBR, one FAT32 partition and a marked rest."""
    generator = random.Random(2)
    image = bytearray(blocks * BLOCK)
    for offset in range(PARTITION_LBA * BLOCK, len(image)):
        image[offset] = generator.randrange(256)
    # Bytes of block 0 between the ROM's header and the disk signature.
    for offset in range(28, 440):
        image[offset] = offset & 0xFF
    image[440:444] = struct.pack("<I", 0x5EED1234)
    image[446 + 4] = 0x0C
    image[446 + 8:446 + 16] = struct.pack("<II", start, max(blocks - start, 1))
    if signature:
        image[510:512] = b"\x55\xaa"
    return bytes(image)


def gpt_image(partitions=((PARTITION_LBA, PARTITION_LBA + 1023, TYPE_BASIC_DATA),), first_usable=PARTITION_LBA,
              table_lba=2, blocks=IMAGE_BLOCKS):
    """Builds a card image with a GPT: the protective MBR, both copies, and every other block marked."""
    generator = random.Random(3)
    image = bytearray(generator.randrange(256) for _ in range(blocks * BLOCK))
    last_usable = blocks - 2 - GPT_TABLE_BLOCKS
    entries = bytearray(GPT_TABLE_BLOCKS * BLOCK)
    for index, (first, last, kind) in enumerate(partitions):
        entry = kind + bytes([index + 1] * 16) + struct.pack("<QQ", first, last)
        entries[128 * index:128 * index + len(entry)] = entry

    def header(own, other, table):
        fields = struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x10000, 92, 0, 0, own, other, first_usable,
                             last_usable, bytes(range(16, 32)), table, 128, 128, zlib.crc32(entries))
        fields = fields[:16] + struct.pack("<I", zlib.crc32(fields)) + fields[20:]
        return fields + bytes(BLOCK - len(fields))

    backup_table = blocks - 1 - GPT_TABLE_BLOCKS
    block0 = bytearray(BLOCK)
    block0[446 + 4] = 0xEE
    block0[446 + 8:446 + 16] = struct.pack("<II", 1, blocks - 1)
    block0[510:512] = b"\x55\xaa"
    image[0:BLOCK] = block0
    image[BLOCK:2 * BLOCK] = header(1, blocks - 1, table_lba)
    image[table_lba * BLOCK:(table_lba + GPT_TABLE_BLOCKS) * BLOCK] = entries
    image[backup_table * BLOCK:(blocks - 1) * BLOCK] = entries
    image[(blocks - 1) * BLOCK:] = header(blocks - 1, 1, backup_table)
    return bytes(image)


def test_seal(work, flat_stage2):
    """Tests the seal command."""
    source = read(flat_stage2)
    body = source[64:]
    sealed = os.path.join(work, "stage2.sealed")
    status, _, error = tool("seal", flat_stage2, sealed)
    expect(status == 0, "seal: %s" % error)
    expected = stage2_header(body)
    expect(read(sealed) == expected, "seal: the header differs from the specified one")

    again = os.path.join(work, "stage2.sealed-again")
    expect(tool("seal", sealed, again)[0] == 0 and read(again) == expected, "seal: sealing twice")

    largest = os.path.join(work, "largest.in")
    write(largest, bytes(STAGE2_MAX))
    expect(tool("seal", largest, os.path.join(work, "largest.out"))[0] == 0, "seal: the largest image")

    same = os.path.join(work, "same.bin")
    shutil.copyfile(flat_stage2, same)
    status, _, error = tool("seal", same, same)
    expect(status == 1 and read(same) == source, "seal onto the input: %d %r" % (status, error))

    for label, data in (("too large", bytes(STAGE2_MAX + 1)), ("only a header", bytes(64)),
                        ("header place in use", b"\x01" + bytes(200))):
        bad = os.path.join(work, "seal-bad.in")
        out = os.path.join(work, "seal-bad-%s.out" % label.replace(" ", "-"))
        write(bad, data)
        status, _, error = tool("seal", bad, out)
        expect(status == 1 and error.count("\n") == 1, "seal: %s: status %d %r" % (label, status, error))
        expect(not os.path.exists(out), "seal: %s wrote an output" % label)

    status, _, error = tool("seal", flat_stage2, "/dev/null")
    expect(status == 1 and "not a regular file" in error, "seal: a device as output: %r" % error)
    status, _, error = tool("frobnicate")
    expect(status == 1 and error.count("\n") == 1, "usage error: %d %r" % (status, error))
    return sealed


def test_install(work, stage1_path, stage1_elf, sealed):
    """Tests the install command on a good image and on refusals."""
    stage1 = read(stage1_path)
    stage2 = read(sealed)
    image = os.path.join(work, "card.img")
    before = mbr_image()
    write(image, before)
    status, _, error = tool("install", "--stage1", stage1_path, "--stage2", sealed, image)
    expect(status == 0, "install: %s" % error)
    after = read(image)

    expect(len(after) == len(before), "install changed the size")
    check_installed("MBR", before, after, stage1, stage2)

    status, output, error = tool("check", image)
    expect(status == 0 and "MPBT: ok" in output and output.count(": ok") == 5,
           "check of a good image: %d %r %r" % (status, output, error))

    # A GPT card, one with the table's entries just clear of the loader's
    # blocks on each side and first usable at 34, takes the loader without a
    # byte of its partition table changing.
    for label, content in (("GPT", gpt_image()),
                           ("GPT with first usable 34", gpt_image(first_usable=34)),
                           ("GPT with entries at block 32", gpt_image(table_lba=32, first_usable=64)),
                           ("GPT with entries at block 2016", gpt_image(table_lba=2016, first_usable=2048))):
        card = os.path.join(work, "gpt.img")
        write(card, content)
        status, _, error = tool("install", "--stage1", stage1_path, "--stage2", sealed, card)
        expect(status == 0, "install: %s: %s" % (label, error))
        installed = read(card)
        check_installed(label, content, installed, stage1, stage2)
        status, output, error = tool("check", card)
        expect(status == 0 and output.count(": ok") == 5,
               "check: %s: %d %r %r" % (label, status, output, error))

    # A card of the previous layout: stage 1 from block 1, stage 2 at 32 and
    # 1024, and a header whose first block is 0.
    old = bytearray(mbr_image())
    old[0:28] = struct.pack("<7I", 0x5442504D, 0, 32, 0xBF000000, 0, 0xBF000200, 0)
    old[BLOCK:BLOCK + len(stage1)] = stage1
    for lba in (32, 1024):
        old[lba * BLOCK:lba * BLOCK + len(stage2)] = stage2
    card = os.path.join(work, "old-layout.img")
    write(card, bytes(old))
    status, _, error = tool("check", card)
    expect(status == 1 and "does not load blocks 64 to 95" in error, "check: the previous layout: %r" % error)
    status, _, error = tool("install", "--stage1", stage1_path, "--stage2", sealed, card)
    expect(status == 0, "install over the previous layout: %s" % error)
    check_installed("previous layout", bytes(old), read(card), stage1, stage2)
    expect(tool("check", card)[0] == 0, "check: after the previous layout")

    # What check says of the copy of the header and of the partition table.
    card = os.path.join(work, "gpt.img")
    write(card, gpt_image())
    expect(tool("install", "--stage1", stage1_path, "--stage2", sealed, card)[0] == 0, "install: GPT again")
    installed = read(card)
    last = (IMAGE_BLOCKS - 1) * BLOCK
    for label, offset, line in (
            ("the header copy", HEADER_COPY_LBA * BLOCK + 40, "header copy at block 64: differs"),
            ("the backup header", last + 56, "partition table: the backup GPT is damaged or differs"),
            ("the backup table", last - 5 * BLOCK, "partition table: the backup GPT is damaged or differs"),
            ("the primary header", BLOCK + 56, "partition table: the primary GPT is damaged; repair it first")):
        write(card, patched(installed, offset, b"\x01\x02\x03\x04"))
        status, output, error = tool("check", card)
        expect(status == 0 and line in output.splitlines(),
               "check: %s: %d %r %r" % (label, status, output, error))

    second = bytearray(mbr_image())
    second[446 + 16 + 4] = 0x83
    second[446 + 16 + 8:446 + 16 + 12] = struct.pack("<I", 100)
    fourth = bytearray(mbr_image())
    fourth[446 + 48 + 4] = 0x82
    fourth[446 + 48 + 8:446 + 48 + 12] = struct.pack("<I", 2047)
    zero1 = os.path.join(work, "zero-stage1")
    write(zero1, bytes(STAGE1_MAX))
    refusals = [
        ("partition at 2047", mbr_image(start=2047), stage1_path, sealed),
        ("second partition early", bytes(second), stage1_path, sealed),
        ("fourth partition early", bytes(fourth), stage1_path, sealed),
        ("stage 1 is the ELF file", mbr_image(), stage1_elf, sealed),
        ("stage 1 all zeros", mbr_image(), zero1, sealed),
        ("partition at block 1", mbr_image(start=1), stage1_path, sealed),
        ("no MBR signature", mbr_image(signature=False), stage1_path, sealed),
        ("small image", mbr_image()[:2047 * BLOCK], stage1_path, sealed),
    ]
    large1 = os.path.join(work, "large-stage1")
    write(large1, bytes(STAGE1_MAX + 1))
    large2 = os.path.join(work, "large-stage2")
    write(large2, stage2_header(bytes(STAGE2_MAX - 63)))
    empty1 = os.path.join(work, "empty-stage1")
    write(empty1, b"")
    unsealed = os.path.join(work, "unsealed-stage2")
    write(unsealed, bytes(600))
    refusals += [
        ("stage 1 too large", mbr_image(), large1, sealed),
        ("stage 1 empty", mbr_image(), empty1, sealed),
        ("stage 2 too large", mbr_image(), stage1_path, large2),
        ("stage 2 not sealed", mbr_image(), stage1_path, unsealed),
    ]
    for label, content, first, second in refusals:
        refused = os.path.join(work, "refused.img")
        write(refused, content)
        status, _, error = tool("install", "--stage1", first, "--stage2", second, refused)
        expect(status == 1 and error.count("\n") == 1, "install: %s: status %d %r" % (label, status, error))
        expect(read(refused) == content, "install: %s wrote to the image" % label)

    # The partition tables install refuses, each with its reason.
    early = ((PARTITION_LBA, PARTITION_LBA + 1023, TYPE_BASIC_DATA), (2047, 2047, TYPE_OTHER))
    bare = bytearray(mbr_image())
    bare[446 + 4] = 0xEE
    bare[446 + 8:446 + 12] = struct.pack("<I", 1)
    # A file system over the whole disk, or a card with only the signature:
    # block 0 ends with 55 AA and its table names no partition.
    whole = bytearray(mbr_image())
    whole[0:446] = (b"\xeb\x58\x90mkfs.fat" + bytes(range(256)) + bytes(256))[:446]
    whole[446:510] = bytes(64)
    bare_signature = bytearray(mbr_image())
    bare_signature[0:510] = bytes(510)
    unnamed = "block 0 names no partition"
    damaged = "the primary GPT is damaged; repair it first"
    over = "the GPT's entries lie over the loader's blocks"
    tables = [
        ("a FAT32 volume over the whole disk", bytes(whole), unnamed),
        ("only the MBR signature", bytes(bare_signature), unnamed),
        ("a damaged GPT header", patched(gpt_image(), BLOCK + 56, b"\x00"), damaged),
        ("a damaged GPT table", patched(gpt_image(), 2 * BLOCK + 40, b"\x00\x09"), damaged),
        ("a protective entry without a GPT", bytes(bare), damaged),
        ("a GPT partition at 2047", gpt_image(partitions=early, first_usable=34),
         "a partition starts at block 2047, before block 2048"),
        ("GPT entries at block 33", gpt_image(table_lba=33, first_usable=65), over),
        ("GPT entries at block 2015", gpt_image(table_lba=2015, first_usable=2047), over),
    ]
    for label, content, reason in tables:
        refused = os.path.join(work, "refused.img")
        write(refused, content)
        status, _, error = tool("install", "--stage1", stage1_path, "--stage2", sealed, refused)
        expect(status == 1 and error.count("\n") == 1 and reason in error,
               "install: %s: status %d %r" % (label, status, error))
        expect(read(refused) == content, "install: %s wrote to the image" % label)

    status, _, error = tool("install", "--stage1", stage1_path, "--stage2", sealed, "/dev/null")
    expect(status == 1 and "not a regular file" in error, "install to a device: %r" % error)
    device_link = os.path.join(work, "device-link")
    if not os.path.lexists(device_link):
        os.symlink("/dev/null", device_link)
    status, _, error = tool("install", "--stage1", stage1_path, "--stage2", sealed, device_link)
    expect(status == 1 and "not a regular file" in error, "install through a link to a device: %r" % error)
    target = os.path.join(work, "linked.img")
    write(target, mbr_image())
    file_link = os.path.join(work, "file-link")
    if not os.path.lexists(file_link):
        os.symlink(target, file_link)
    status, _, error = tool("install", "--stage1", stage1_path, "--stage2", sealed, file_link)
    expect(status == 0 and os.path.islink(file_link) and tool("check", target)[0] == 0,
           "install through a link to a file: %d %r" % (status, error))
    status, _, error = tool("install", "--stage1", stage1_path, "--stage2", sealed,
                            os.path.join(work, "missing.img"))
    expect(status == 1 and not os.path.exists(os.path.join(work, "missing.img")), "install to no image")

    # The largest stage 2 fills both slots exactly.
    big = os.path.join(work, "big-stage2")
    write(big, stage2_header(os.urandom(STAGE2_MAX - 64)))
    full = os.path.join(work, "full.img")
    write(full, mbr_image())
    expect(tool("install", "--stage1", stage1_path, "--stage2", big, full)[0] == 0, "install: largest stage 2")
    expect(tool("check", full)[0] == 0, "check: largest stage 2")
    return image


def check_installed(label, before, after, stage1, stage2):
    """Checks every block of an image after install against the image before it."""
    expect(len(after) == len(before), "install: %s changed the size" % label)
    expect(after[:28] == ROM_HEADER, "install: %s: the ROM's header" % label)
    expect(after[28:HEADER_COPY_LBA * BLOCK] == before[28:HEADER_COPY_LBA * BLOCK],
           "install: %s: blocks 0 to 63 beyond the header changed" % label)
    expect(after[HEADER_COPY_LBA * BLOCK:STAGE1_LBA * BLOCK] == ROM_HEADER + bytes(BLOCK - 28),
           "install: %s: the header's copy at block 64" % label)
    expect(after[STAGE1_LBA * BLOCK:STAGE1_LBA * BLOCK + STAGE1_MAX] == stage1 + bytes(STAGE1_MAX - len(stage1)),
           "install: %s: stage 1" % label)
    padded = stage2 + bytes(-len(stage2) % BLOCK)
    for lba in (STAGE2_LBA, STAGE2_COPY_LBA):
        end = (lba + STAGE2_SLOT) * BLOCK
        expect(after[lba * BLOCK:lba * BLOCK + len(padded)] == padded, "install: %s: stage 2 at %d" % (label, lba))
        expect(after[lba * BLOCK + len(padded):end] == before[lba * BLOCK + len(padded):end],
               "install: %s: the rest of the slot at %d changed" % (label, lba))
    expect(after[2016 * BLOCK:] == before[2016 * BLOCK:], "install: %s: blocks from 2016 on changed" % label)


def load_tool():
    """Loads mp1-stage.py as a module."""
    spec = importlib.util.spec_from_file_location("mp1_stage", TOOL)
    module = importlib.util.module_from_spec(spec)
    sys.dont_write_bytecode = True
    spec.loader.exec_module(module)
    return module


def test_order(work, stage1_path, sealed):
    """The slot holding a good stage 2 is written last, block 0 last of all, and only what differs."""
    module = load_tool()
    written = []
    original = module.write_at

    def recording(descriptor, offset, data):
        written.append(offset // BLOCK)
        original(descriptor, offset, data)

    module.write_at = recording
    image = os.path.join(work, "order.img")
    good = read(os.path.join(work, "card.img"))
    newer = os.path.join(work, "newer.sealed")
    write(newer, stage2_header(b"\x5a" * 3000))
    for label, content, second, expected in (
            ("an empty card", mbr_image(), sealed, [96, 1056, 65, 64, 0]),
            ("the same again", good, sealed, []),
            ("another stage 2 over a good one", good, newer, [1056, 96]),
            ("another stage 2 over a damaged one",
             patched(good, STAGE2_LBA * BLOCK + 100, b"\x00\xff\x00\xff"), newer, [96, 1056])):
        write(image, content)
        del written[:]
        module.install(stage1_path, second, image)
        expect(written == expected, "install order with %s: %r" % (label, written))


def patched(image, offset, data):
    """Returns a copy of the image with data at offset."""
    copy = bytearray(image)
    copy[offset:offset + len(data)] = data
    return bytes(copy)


def test_check(work, image_path, sealed):
    """Tests the check command on broken images."""
    good = read(image_path)
    body = read(sealed)[64:]
    path = os.path.join(work, "broken.img")

    def check_of(content):
        write(path, content)
        return tool("check", path)

    # The ROM's header.
    for label, offset, value in (("magic", 0, 0), ("start block", 4, 1), ("sector count 0", 8, 0),
                                 ("sector count 31", 8, 31), ("start block 0", 4, 0), ("load unaligned", 12, 0xBF000002),
                                 ("load below the DDR", 12, 0x7FFFF000), ("load high word", 16, 1),
                                 ("entry outside", 20, 0xBF004000), ("entry at the load", 20, 0xBF000000),
                                 ("entry high word", 24, 1)):
        status, _, error = check_of(patched(good, offset, struct.pack("<I", value)))
        expect(status == 1 and "ROM:" in error, "check: ROM %s: %d %r" % (label, status, error))
    expect(check_of(good[:(STAGE1_START_LBA + STAGE1_SECTORS - 1) * BLOCK])[0] == 1,
           "check: an image that ends inside stage 1")
    for label, data in (("all zeros", bytes(STAGE1_MAX)), ("an ELF file", b"\x7fELF" + bytes(60))):
        status, _, error = check_of(patched(good, STAGE1_LBA * BLOCK, data))
        expect(status == 1 and "stage 1" in error, "check: stage 1 %s: %d %r" % (label, status, error))

    # The header of stage 2: each field wrong under a correct header checksum.
    cases = [
        ({"magic": 0x3353504D}, "bad magic"),
        ({"version": 2}, "unknown version"),
        ({"size": 64}, "bad size"),
        ({"size": 0}, "bad size"),
        ({"size": STAGE2_MAX + 1}, "bad size"),
        ({"entry": 60}, "bad entry"),
        ({"entry": 66}, "bad entry"),
        ({"entry": 64 + len(body)}, "bad entry"),
        ({"load_low": 0xBF030000}, "bad load address"),
        ({"load_high": 1}, "bad load address"),
        ({"payload_crc": 0}, "bad image checksum"),
    ]
    damaged = [(stage2_header(body, **changes), reason) for changes, reason in cases]
    head = bytearray(read(sealed))
    head[60] ^= 1
    damaged.append((bytes(head), "bad header checksum"))
    head = bytearray(read(sealed))
    head[24] ^= 1
    damaged.append((bytes(head), "bad header checksum"))
    head = bytearray(read(sealed))
    head[64 + len(body) // 2] ^= 1
    damaged.append((bytes(head), "bad image checksum"))

    for data, reason in damaged:
        first = patched(good, STAGE2_LBA * BLOCK, data)
        status, output, error = check_of(first)
        expect(status == 0 and "block 96: " + reason in output and "block 1056: ok" in output,
               "check: primary %s: %d %r %r" % (reason, status, output, error))
        status, output, error = check_of(patched(good, STAGE2_COPY_LBA * BLOCK, data))
        expect(status == 0 and "block 96: ok" in output and "block 1056: " + reason in output,
               "check: copy %s: %d %r %r" % (reason, status, output, error))
        status, output, error = check_of(patched(first, STAGE2_COPY_LBA * BLOCK, data))
        expect(status == 1 and "stage 2: %s; copy: %s" % (reason, reason) in error,
               "check: both %s: %d %r %r" % (reason, status, output, error))


# The loader's GPT reader on the host: what it makes of a card image.
LOADER_PROGRAM = r"""
#include <stdint.h>
#include <stdio.h>

#include "bootloader/common/gpt-read.h"

static FILE *card;

static int read_card(void *context, uint64_t lba, uint32_t blocks, void *buffer)
{
	(void)context;
	if (lba > 0x7fffffffULL || fseek(card, (long)(lba * 512U), SEEK_SET) != 0)
		return 1;
	return fread(buffer, 512U, blocks, card) == blocks ? 0 : 1;
}

int main(int argc, char **argv)
{
	static struct zbl_gpt gpt;
	static uint32_t block[128];
	enum zbl_fat32_result result;

	if (argc != 2)
		return 2;
	card = fopen(argv[1], "rb");
	if (card == NULL || read_card(NULL, 0U, 1U, block) != 0)
		return 2;
	if (!zbl_gpt_present((const uint8_t *)block)) {
		puts("no GPT");
		return 0;
	}
	result = zbl_gpt_open(&gpt, (const uint8_t *)block, read_card, NULL);
	if (result != ZBL_FAT32_OK)
		puts("refused");
	else
		puts(gpt.backup != 0U ? "backup" : "primary");
	return 0;
}
"""

# Where the two copies of gpt_image()'s GPT lie.
BACKUP_HEADER = IMAGE_BLOCKS - 1
BACKUP_TABLE = IMAGE_BLOCKS - 1 - GPT_TABLE_BLOCKS


def reseal(card, lba):
    """Computes the checksums of the header at block lba and of its table."""
    header = bytearray(card[lba * BLOCK:(lba + 1) * BLOCK])
    size = struct.unpack_from("<I", header, 12)[0]
    table_lba, count, entry_bytes = struct.unpack_from("<QII", header, 72)
    struct.pack_into("<I", header, 88, zlib.crc32(card[table_lba * BLOCK:table_lba * BLOCK + count * entry_bytes]))
    header[16:20] = bytes(4)
    struct.pack_into("<I", header, 16, zlib.crc32(header[:size]))
    card[lba * BLOCK:(lba + 1) * BLOCK] = header


def header_set(card, offset, data, copies=(1, BACKUP_HEADER)):
    """Changes bytes of the headers of the named copies."""
    for lba in copies:
        card[lba * BLOCK + offset:lba * BLOCK + offset + len(data)] = data


def entry_set(card, index, offset, data):
    """Changes bytes of an entry of 128 bytes in both tables."""
    for table in (2, BACKUP_TABLE):
        at = table * BLOCK + 128 * index + offset
        card[at:at + len(data)] = data


# The card with two partitions, built once: its marked blocks take a while.
TWO_PARTITIONS = []


def two_partitions():
    """Returns a card with a FAT32 and another partition."""
    if not TWO_PARTITIONS:
        TWO_PARTITIONS.append(gpt_image(partitions=((2048, 2559, TYPE_BASIC_DATA), (2560, 3071, TYPE_OTHER))))
    return bytearray(TWO_PARTITIONS[0])


def many_partitions(count):
    """Returns a card with count partitions of 64 blocks."""
    return bytearray(gpt_image(partitions=tuple((2048 + 64 * index, 2048 + 64 * index + 63, TYPE_BASIC_DATA)
                                                for index in range(count))))


def wide_entries(tail):
    """Returns a card whose tables hold 64 entries of 256 bytes, the first
    with tail after its 128."""
    card = two_partitions()
    for table in (2, BACKUP_TABLE):
        old = card[table * BLOCK:(table + GPT_TABLE_BLOCKS) * BLOCK]
        new = bytearray(GPT_TABLE_BLOCKS * BLOCK)
        for index in range(2):
            new[256 * index:256 * index + 128] = old[128 * index:128 * index + 128]
        new[128:128 + len(tail)] = tail
        card[table * BLOCK:(table + GPT_TABLE_BLOCKS) * BLOCK] = new
    header_set(card, 80, struct.pack("<II", 64, 256))
    return card


def agreement_cases():
    """Returns (label, card, what the loader makes of it): "primary", "backup"
    or "refused", by the rules of the GPT reader."""
    cases = [("as made", two_partitions(), "primary")]

    def case(label, expected, change, card=None, copies=(1, BACKUP_HEADER)):
        card = two_partitions() if card is None else card
        change(card)
        for lba in copies:
            reseal(card, lba)
        cases.append((label, card, expected))

    def block0(offset, data):
        def change(card):
            card[offset:offset + len(data)] = data
        return change

    def header(offset, data, copies=(1, BACKUP_HEADER)):
        return lambda card: header_set(card, offset, data, copies)

    def entry(index, offset, data):
        return lambda card: entry_set(card, index, offset, data)

    def nothing(card):
        return None

    case("two protective entries", "refused", block0(446 + 16, bytes([0, 0, 0, 0, 0xEE, 0, 0, 0, 1, 0, 0, 0, 9])))
    case("a bootable protective entry", "refused", block0(446, b"\x80"))
    case("a protective entry at block 2", "refused", block0(446 + 8, struct.pack("<I", 2)))
    case("a protective entry of no size", "refused", block0(446 + 12, bytes(4)))
    case("no disk GUID", "refused", header(56, bytes(16)))
    case("a reserved field", "refused", header(20, struct.pack("<I", 1)))
    case("a byte after the header's fields", "refused", header(100, b"\x01"))
    case("overlapping entries", "refused", entry(1, 32, struct.pack("<Q", 2559)))
    case("one GUID twice", "refused", entry(1, 16, bytes([1] * 16)))
    case("attribute bit 3", "refused", entry(0, 48, struct.pack("<Q", 8)))
    case("attribute bit 47", "refused", entry(0, 48, struct.pack("<Q", 1 << 47)))
    case("the other attribute bits", "primary", entry(0, 48, struct.pack("<Q", 7 | 1 << 60 | 1 << 63)))
    case("a used entry without a GUID", "refused", entry(1, 16, bytes(16)))
    case("an entry past the usable blocks", "refused", entry(1, 40, struct.pack("<Q", IMAGE_BLOCKS - 33)))
    case("an entry that ends before it starts", "refused", entry(1, 32, struct.pack("<Q", 3072)))
    case("a lone high surrogate", "refused", entry(0, 56, b"\x00\xd8\x00\x00"))
    case("a lone low surrogate", "refused", entry(0, 56, b"\x00\xdc"))
    case("a surrogate pair", "primary", entry(0, 56, b"\x00\xd8\x00\xdc"))
    case("a high surrogate last", "refused", entry(0, 56, "a".encode("utf-16-le") * 35 + b"\x00\xd8"))
    case("16 used entries", "primary", nothing, many_partitions(16))
    case("17 used entries", "refused", nothing, many_partitions(17))
    case("entries of 256 bytes", "primary", nothing, wide_entries(b""))
    case("a byte after an entry's 128", "refused", nothing, wide_entries(b"\x01"))
    case("first usable 33", "backup", header(40, struct.pack("<Q", 33)))
    case("first usable above last", "refused", header(40, struct.pack("<Q", 4063)))
    case("an alternate inside the usable blocks", "backup", header(32, struct.pack("<Q", 3000), (1,)), copies=(1,))
    case("an alternate of 1", "backup", header(32, struct.pack("<Q", 1), (1,)), copies=(1,))
    return cases


def random_change(generator, card):
    """Makes one change to both copies, near what the loader checks."""
    index = generator.randrange(2)
    pick = generator.randrange(12)
    if pick == 0:
        header_set(card, 20, struct.pack("<I", generator.choice((0, 1))))
    elif pick == 1:
        header_set(card, 56, generator.choice((bytes(16), bytes([9] * 16))))
    elif pick == 2:
        header_set(card, 40, struct.pack("<Q", generator.choice((2, 33, 34, 2048, 2049))))
    elif pick == 3:
        header_set(card, 48, struct.pack("<Q", generator.choice((3000, 3071, 4062, 4063))))
    elif pick == 4:
        header_set(card, generator.randrange(92, 512), bytes([generator.choice((0, 0, 1))]))
    elif pick == 5:
        entry_set(card, index, 16, generator.choice((bytes(16), bytes([1] * 16), bytes([2] * 16), bytes([3] * 16))))
    elif pick == 6:
        entry_set(card, index, 32, struct.pack("<Q", generator.choice((2047, 2048, 2560, 3071, 3072, 4062))))
    elif pick == 7:
        entry_set(card, index, 40, struct.pack("<Q", generator.choice((2048, 2559, 3071, 4062, 4063))))
    elif pick == 8:
        entry_set(card, index, 48, struct.pack("<Q", 1 << generator.randrange(64)))
    elif pick == 9:
        entry_set(card, index, 56 + 2 * generator.randrange(3),
                  struct.pack("<H", generator.choice((0, 0x61, 0xD800, 0xDC00))))
    elif pick == 10:
        card[446 + generator.choice((0, 8, 12, 16 + 4, 16 + 8, 16 + 12))] = generator.choice((0, 1, 2, 0x80, 0xEE))
    else:
        entry_set(card, index, 0, generator.choice((bytes(16), TYPE_BASIC_DATA, TYPE_OTHER)))


def test_agreement(work):
    """A card check calls good is one the loader takes by its primary GPT."""
    directory = os.path.join(work, "agreement")
    os.makedirs(directory, exist_ok=True)
    source = os.path.join(directory, "loader.c")
    write(source, LOADER_PROGRAM.encode())
    program = os.path.join(directory, "loader")
    if not run(["cc", "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                "-fno-sanitize-recover=all", "-I", ROOT, source,
                os.path.join(ROOT, "bootloader", "common", "gpt-read.c"), "-o", program], "build the loader's reader"):
        return
    module = load_tool()
    path = os.path.join(directory, "card.img")

    def both(card):
        write(path, bytes(card))
        said = module.table_problem(lambda offset, length: bytes(card[offset:offset + length]), len(card))
        result = subprocess.run([program, path], capture_output=True, text=True, timeout=60)
        expect(result.returncode == 0, "the loader's reader: %d %s" % (result.returncode, result.stderr))
        return said, result.stdout.strip()

    for label, card, expected in agreement_cases():
        said, loader = both(card)
        expect(loader == expected, "agreement: %s: the loader says %s" % (label, loader))
        expect((said is None) == (expected == "primary"), "agreement: %s: check says %s" % (label, said))

    generator = random.Random(488)
    good = 0
    bad = 0
    for number in range(600):
        card = two_partitions()
        for _ in range(generator.randrange(1, 3)):
            random_change(generator, card)
        for lba in (1, BACKUP_HEADER):
            reseal(card, lba)
        said, loader = both(card)
        if said is None:
            good += 1
            expect(loader == "primary", "agreement: random %d: check ok, the loader says %s" % (number, loader))
        else:
            bad += 1
    expect(good >= 100 and bad >= 100, "agreement: random cards: %d good, %d bad" % (good, bad))
    print("agreement: %d random cards good, %d not" % (good, bad))


def main():
    """Runs the whole test."""
    if len(sys.argv) > 1:
        work = os.path.abspath(sys.argv[1])
        os.makedirs(work, exist_ok=True)
    else:
        os.makedirs(os.path.join(ROOT, "build", "tmp"), exist_ok=True)
        work = tempfile.mkdtemp(prefix="mp1-stage.", dir=os.path.join(ROOT, "build", "tmp"))
    print("work directory: " + work)

    missing = []
    for name, path in (("clang", os.path.join(LLVM, "clang")), ("zcc", os.path.join(ZCC, "cc"))):
        if shutil.which(path) is None:
            missing.append("%s (%s)" % (name, path))
    if missing:
        print("SKIP: no " + ", ".join(missing))
        return 77

    scanner = build_rvcscan(work)
    built = {name: build(name, work, scanner) for name in ("clang", "zcc")}
    test_crc32(work)
    test_sd_model(work)
    for name, stages in built.items():
        if stages is None:
            continue
        part = os.path.join(work, name, "tool")
        os.makedirs(part, exist_ok=True)
        sealed = test_seal(part, stages["stage2"][1])
        image = test_install(part, stages["stage1"][1], stages["stage1"][0], sealed)
        test_order(part, stages["stage1"][1], sealed)
        test_check(part, image, sealed)
    test_agreement(work)

    print("%d checks, %d failed" % (checks, len(failures)))
    print("FAIL" if failures else "PASS")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
