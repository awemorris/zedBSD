#!/usr/bin/python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Puts the Moonphaser SoC v1 boot loader on a card image.

  mp1-stage.py seal IN OUT
      Writes OUT: the flat stage 2 image IN with its 64-byte header filled in.
  mp1-stage.py install --stage1 S1 --stage2 S2 IMAGE
      Writes the two stages into the card image IMAGE (a regular file with a
      GPT or an MBR that names partitions, all starting at block 2048 or
      later).  Blocks that already hold what would be written are left alone.
  mp1-stage.py check IMAGE
      Checks IMAGE the way the boot ROM and stage 1 would, and reports the
      copy of the header and the partition table.

The layout, in 512-byte blocks: block 0 starts with the ROM's header and holds
the MBR, a GPT of 128 entries takes blocks 1 to 33, block 64 holds a copy of
the header, blocks 65 to 95 stage 1, blocks 96 to 1055 stage 2 and blocks 1056
to 2015 its copy.

Errors are one line on the standard error and exit status 1.
"""

import argparse
import os
import stat
import struct
import sys
import zlib

# The card is made of 512-byte blocks.
BLOCK = 512

# The header of the boot ROM, "MPBT": the first 28 bytes of block 0.
MPBT_MAGIC = 0x5442504D
MPBT_BYTES = 28
STAGE1_START_LBA = 64
STAGE1_SECTORS = 32
STAGE1_LOAD = 0xBF000000
STAGE1_ENTRY = 0xBF000200

# The DDR the ROM accepts a load inside.
ROM_DDR_BASE = 0x80000000
ROM_DDR_END = 0xC0000000
ROM_MAX_SECTORS = (ROM_DDR_END - ROM_DDR_BASE) // BLOCK

# The ROM loads blocks 64 to 95.  Block 64 holds a copy of the header, which the
# ROM does not look at, and blocks 65 to 95 are stage 1.  Its first instruction,
# "csrw mie, zero", tells it from an ELF file or other data.
HEADER_COPY_LBA = 64
STAGE1_LBA = 65
STAGE1_MAX = 31 * BLOCK
STAGE1_FIRST_WORD = struct.pack("<I", 0x30401073)

# Stage 2 and its copy.
STAGE2_LBA = 96
STAGE2_COPY_LBA = 1056
STAGE2_MAX = 491520
STAGE2_MAGIC = 0x3253504D
STAGE2_VERSION = 1
STAGE2_HEADER = 64
STAGE2_LOAD = 0xBF020000

# The first block a partition may use.
PARTITION_LBA = 2048

# The loader's blocks, which no partition table may lie over, are from here to
# the block before LOADER_END.
LOADER_LBA = HEADER_COPY_LBA
LOADER_END = STAGE2_COPY_LBA + STAGE2_MAX // BLOCK

# The MBR's partition type of a GPT disk, and the shape of a GPT: the version,
# the sizes its header may have, and the limits of its table.
MBR_PROTECTIVE = 0xEE
GPT_REVISION = 0x00010000
GPT_HEADER_MIN = 92
GPT_ENTRY_MIN = 128
GPT_ENTRY_MAX = 4096
GPT_COUNT_MAX = 4096
GPT_TABLE_MAX = 1024 * 1024

# What the loader asks of a GPT beyond that (bootloader/common/gpt-read.c):
# the blocks left for the entries before the usable ones, the attribute bits
# that must be zero (3 to 47), the used entries it takes and the last block
# an SD command can name.
GPT_TABLE_MIN_ROOM = 32
GPT_RESERVED_ATTRIBUTES = 0x0000FFFFFFFFFFF8
GPT_USED_MAX = 16
LBA_32_MAX = 0xFFFFFFFF


class ToolError(Exception):
    """A failure that is reported as one line."""


class Parser(argparse.ArgumentParser):
    """A parser whose usage errors are one line with status 1, like the rest."""

    def error(self, message):
        raise ToolError(message)


def read_input(path, limit, what):
    """Reads a whole input file, refusing one larger than limit before reading it."""
    try:
        with open(path, "rb") as stream:
            size = os.fstat(stream.fileno()).st_size
            if size > limit:
                raise ToolError("%s: %s is %d bytes, at most %d" % (path, what, size, limit))
            data = stream.read(limit + 1)
    except OSError as error:
        raise ToolError("%s: %s" % (path, error.strerror))
    if len(data) > limit:
        raise ToolError("%s: %s is larger than %d bytes" % (path, what, limit))
    return data


def open_for_writing(path, flags):
    """Opens a file that will be written, which must be a regular file."""
    try:
        if os.path.exists(path) and not stat.S_ISREG(os.stat(path).st_mode):
            raise ToolError("%s: not a regular file, not written" % path)
        descriptor = os.open(path, flags | os.O_NONBLOCK, 0o644)
        if not stat.S_ISREG(os.fstat(descriptor).st_mode):
            os.close(descriptor)
            raise ToolError("%s: not a regular file, not written" % path)
    except OSError as error:
        raise ToolError("%s: %s" % (path, error.strerror))
    return descriptor


def write_at(descriptor, offset, data):
    """Writes all of data at offset."""
    while data:
        count = os.pwrite(descriptor, data, offset)
        data = data[count:]
        offset += count


def stage2_problem(data):
    """Returns why the stage 2 image at the start of data is bad, or None.

    The order of the checks is the one stage 1 uses.
    """
    if len(data) < STAGE2_HEADER:
        return "bad header checksum"
    magic, version, size, entry, load_low, load_high, payload_crc = struct.unpack_from("<7I", data, 0)
    header_crc = struct.unpack_from("<I", data, 60)[0]
    if zlib.crc32(data[:60]) != header_crc:
        return "bad header checksum"
    if magic != STAGE2_MAGIC:
        return "bad magic"
    if version != STAGE2_VERSION:
        return "unknown version"
    if size <= STAGE2_HEADER or size > STAGE2_MAX:
        return "bad size"
    if entry < STAGE2_HEADER or entry % 4 != 0 or entry >= size:
        return "bad entry"
    if load_low != STAGE2_LOAD or load_high != 0:
        return "bad load address"
    if len(data) < size:
        return "image ends before its size"
    if zlib.crc32(data[STAGE2_HEADER:size]) != payload_crc:
        return "bad image checksum"
    return None


def stage1_problem(data):
    """Returns why data cannot be stage 1, or None."""
    if data[:4] != STAGE1_FIRST_WORD:
        return "does not start with stage 1's first instruction"
    return None


def seal(source, target):
    """Writes target: source with its header filled in."""
    if os.path.exists(target) and os.path.samefile(source, target):
        raise ToolError("%s: the output is the input" % target)
    data = read_input(source, STAGE2_MAX, "stage 2 image")
    if len(data) <= STAGE2_HEADER:
        raise ToolError("%s: stage 2 image is only %d bytes" % (source, len(data)))

    # The place of the header must be empty, or hold a header from before.
    head = data[:STAGE2_HEADER]
    if head != bytes(STAGE2_HEADER) and struct.unpack_from("<I", head, 0)[0] != STAGE2_MAGIC:
        raise ToolError("%s: its first %d bytes are not the header's place" % (source, STAGE2_HEADER))

    header = struct.pack("<7I", STAGE2_MAGIC, STAGE2_VERSION, len(data), STAGE2_HEADER,
                         STAGE2_LOAD, 0, zlib.crc32(data[STAGE2_HEADER:]))
    header += bytes(60 - len(header))
    header += struct.pack("<I", zlib.crc32(header))

    descriptor = open_for_writing(target, os.O_WRONLY | os.O_CREAT)
    try:
        os.ftruncate(descriptor, 0)
        write_at(descriptor, 0, header + data[STAGE2_HEADER:])
    finally:
        os.close(descriptor)


class Gpt:
    """One checked copy of a GPT: its header's fields and its table."""

    def __init__(self, alternate, first_usable, last_usable, disk_guid, table_lba, count, entry_bytes, table):
        self.alternate = alternate
        self.first_usable = first_usable
        self.last_usable = last_usable
        self.disk_guid = disk_guid
        self.table_lba = table_lba
        self.count = count
        self.entry_bytes = entry_bytes
        self.table = table


def read_gpt(read, size, lba):
    """Returns the Gpt whose header is at block lba of an image of size bytes, or None if damaged."""
    if (lba + 1) * BLOCK > size:
        return None
    header = read(lba * BLOCK, BLOCK)
    if len(header) != BLOCK or header[:8] != b"EFI PART":
        return None
    revision, header_size, header_crc = struct.unpack_from("<3I", header, 8)
    if revision != GPT_REVISION or header_size < GPT_HEADER_MIN or header_size > BLOCK:
        return None
    if zlib.crc32(header[:16] + bytes(4) + header[20:header_size]) != header_crc:
        return None
    self_lba, alternate, first_usable, last_usable = struct.unpack_from("<4Q", header, 24)
    if self_lba != lba:
        return None
    table_lba, count, entry_bytes, table_crc = struct.unpack_from("<QIII", header, 72)
    if entry_bytes < GPT_ENTRY_MIN or entry_bytes > GPT_ENTRY_MAX or entry_bytes & (entry_bytes - 1):
        return None
    if count == 0 or count > GPT_COUNT_MAX or count * entry_bytes > GPT_TABLE_MAX:
        return None
    if table_lba * BLOCK + count * entry_bytes > size:
        return None
    table = read(table_lba * BLOCK, count * entry_bytes)
    if len(table) != count * entry_bytes or zlib.crc32(table) != table_crc:
        return None
    return Gpt(alternate, first_usable, last_usable, header[56:72], table_lba, count, entry_bytes, table)


def partition_problem(read, size):
    """Returns why the loader cannot share the disk with its partition table, or None.

    read(offset, length) returns the image's bytes; size is the image's.
    """
    mbr = read(0, BLOCK)
    if mbr[510:512] != b"\x55\xaa":
        return "block 0 has no MBR signature"
    entries = [mbr[446 + 16 * index:462 + 16 * index] for index in range(4)]

    # An MBR without a protective entry is the disk's table itself.  A block
    # with the signature but no partition may be the start of a file system
    # that covers the whole disk, which must not be written over.
    if all(entry[4] != MBR_PROTECTIVE for entry in entries):
        if all(entry[4] == 0 for entry in entries):
            return "block 0 names no partition"
        for entry in entries:
            start = struct.unpack_from("<I", entry, 8)[0]
            if entry[4] != 0 and start < PARTITION_LBA:
                return "a partition starts at block %d, before block %d" % (start, PARTITION_LBA)
        return None

    gpt = read_gpt(read, size, 1)
    if gpt is None:
        return "the primary GPT is damaged; repair it first"
    for offset in range(0, len(gpt.table), gpt.entry_bytes):
        kind = gpt.table[offset:offset + 16]
        start = struct.unpack_from("<Q", gpt.table, offset + 32)[0]
        if kind != bytes(16) and start < PARTITION_LBA:
            return "a partition starts at block %d, before block %d" % (start, PARTITION_LBA)
    table_end = gpt.table_lba + (len(gpt.table) + BLOCK - 1) // BLOCK
    if gpt.table_lba < LOADER_END and table_end > LOADER_LBA:
        return "the GPT's entries lie over the loader's blocks"
    return None


def loader_problem(read, size):
    """Returns why the loader would not take a disk's primary GPT, or None.

    The checks are those of bootloader/common/gpt-read.c that partition_problem()
    does not make.  It is called for a disk whose partition_problem() is None.
    """
    mbr = read(0, BLOCK)
    records = [mbr[446 + 16 * index:462 + 16 * index] for index in range(4)]
    protective = [record for record in records if record[4] == MBR_PROTECTIVE]
    if not protective:
        return None
    if len(protective) != 1:
        return "block 0 has more than one protective entry"
    start, blocks = struct.unpack_from("<2I", protective[0], 8)
    if protective[0][0] != 0 or start != 1 or blocks == 0:
        return "the protective entry is bootable, does not start at block 1 or has no size"

    header = read(BLOCK, BLOCK)
    gpt = read_gpt(read, size, 1)
    if struct.unpack_from("<I", header, 20)[0] != 0 or header[GPT_HEADER_MIN:] != bytes(BLOCK - GPT_HEADER_MIN):
        return "the GPT header's reserved bytes are not zero"
    if gpt.disk_guid == bytes(16):
        return "the disk has no GUID"

    table_blocks = (len(gpt.table) + BLOCK - 1) // BLOCK
    if gpt.first_usable < 2 or gpt.first_usable > gpt.last_usable:
        return "the usable blocks are empty or start too early"
    if gpt.table_lba < 2 or gpt.first_usable - gpt.table_lba < max(table_blocks, GPT_TABLE_MIN_ROOM):
        return "the GPT's entries do not lie between the header and the usable blocks"
    if gpt.alternate <= gpt.last_usable:
        return "the backup GPT is inside the usable blocks"
    if gpt.table_lba + table_blocks > LBA_32_MAX + 1:
        return "the GPT's entries lie past the block numbers of an SD card"
    return entries_problem(gpt)


def entries_problem(gpt):
    """Returns why the loader would not take a GPT's entries, or None."""
    used = []
    for offset in range(0, len(gpt.table), gpt.entry_bytes):
        entry = gpt.table[offset:offset + gpt.entry_bytes]
        number = offset // gpt.entry_bytes + 1
        if entry[128:] != bytes(len(entry) - 128):
            return "entry %d has bytes after its 128" % number
        if entry[:16] == bytes(16):
            continue

        guid = entry[16:32]
        first, last, attributes = struct.unpack_from("<3Q", entry, 32)
        if guid == bytes(16):
            return "entry %d has no GUID" % number
        if attributes & GPT_RESERVED_ATTRIBUTES:
            return "entry %d has a reserved attribute" % number
        if first < gpt.first_usable or last > gpt.last_usable or first > last:
            return "entry %d is not inside the usable blocks" % number

        # The name is UTF-16 up to its first zero unit.
        units = struct.unpack_from("<36H", entry, 56)
        length = units.index(0) if 0 in units else len(units)
        try:
            entry[56:56 + 2 * length].decode("utf-16-le")
        except UnicodeDecodeError:
            return "entry %d has a name that is not UTF-16" % number

        if len(used) == GPT_USED_MAX:
            return "more than %d entries are used" % GPT_USED_MAX
        for other_number, other_guid, other_first, other_last in used:
            if guid == other_guid:
                return "entries %d and %d have one GUID" % (other_number, number)
            if first <= other_last and other_first <= last:
                return "entries %d and %d overlap" % (other_number, number)
        used.append((number, guid, first, last))
    return None


def table_problem(read, size):
    """Returns what check says of the partition table, or None when it is good."""
    problem = partition_problem(read, size)
    if problem is not None:
        return problem
    problem = loader_problem(read, size)
    if problem is not None:
        return "the loader does not take the primary GPT: " + problem
    return backup_problem(read, size)


def backup_problem(read, size):
    """Returns why a GPT's backup does not match its good primary, or None.

    A disk without a GPT, or with a damaged primary, has nothing to compare.
    """
    mbr = read(0, BLOCK)
    if all(mbr[446 + 16 * index + 4] != MBR_PROTECTIVE for index in range(4)):
        return None
    primary = read_gpt(read, size, 1)
    if primary is None:
        return None
    backup = read_gpt(read, size, primary.alternate)
    if (backup is None or backup.disk_guid != primary.disk_guid or backup.first_usable != primary.first_usable
            or backup.last_usable != primary.last_usable or backup.count != primary.count
            or backup.entry_bytes != primary.entry_bytes or backup.table != primary.table):
        return "the backup GPT is damaged or differs"
    return None


def update(descriptor, lba, data):
    """Writes data at block lba and keeps it on the disk, unless it is there already."""
    if os.pread(descriptor, len(data), lba * BLOCK) == data:
        return
    write_at(descriptor, lba * BLOCK, data)
    os.fsync(descriptor)


def install(stage1_path, stage2_path, image):
    """Writes the two stages into the image."""
    stage1 = read_input(stage1_path, STAGE1_MAX, "stage 1 image")
    if not stage1:
        raise ToolError("%s: stage 1 image is empty" % stage1_path)
    problem = stage1_problem(stage1)
    if problem is not None:
        raise ToolError("%s: %s" % (stage1_path, problem))
    stage2 = read_input(stage2_path, STAGE2_MAX, "stage 2 image")
    problem = stage2_problem(stage2)
    if problem is not None:
        raise ToolError("%s: %s" % (stage2_path, problem))

    descriptor = open_for_writing(image, os.O_RDWR)
    try:
        size = os.fstat(descriptor).st_size
        if size < PARTITION_LBA * BLOCK:
            raise ToolError("%s: the image is smaller than %d blocks" % (image, PARTITION_LBA))
        problem = partition_problem(lambda offset, length: os.pread(descriptor, length, offset), size)
        if problem is not None:
            raise ToolError("%s: %s" % (image, problem))

        # The slot that holds a good stage 2 is written last, so that one good
        # copy is there all along: normally the copy, then stage 2.
        order = (STAGE2_COPY_LBA, STAGE2_LBA)
        if stage2_problem(os.pread(descriptor, STAGE2_MAX, STAGE2_LBA * BLOCK)) is not None:
            order = (STAGE2_LBA, STAGE2_COPY_LBA)

        # Everything has been checked; write both stage 2, stage 1, the copy
        # of the header and then block 0, each only where it differs.
        stage2_blocks = stage2 + bytes(-len(stage2) % BLOCK)
        for lba in order:
            update(descriptor, lba, stage2_blocks)
        update(descriptor, STAGE1_LBA, stage1 + bytes(STAGE1_MAX - len(stage1)))
        header = struct.pack("<7I", MPBT_MAGIC, STAGE1_START_LBA, STAGE1_SECTORS,
                             STAGE1_LOAD, 0, STAGE1_ENTRY, 0)
        update(descriptor, HEADER_COPY_LBA, header + bytes(BLOCK - len(header)))

        # Only the ROM's header changes in block 0; the MBR stays.
        update(descriptor, 0, header)
    finally:
        os.close(descriptor)


def rom_problem(block0):
    """Returns why the boot ROM would not start the image's block 0, or None."""
    if len(block0) < MPBT_BYTES:
        return "the image has no block 0"
    magic, start_lba, sectors, load_low, load_high, entry_low, entry_high = struct.unpack_from("<7I", block0, 0)
    if magic != MPBT_MAGIC:
        return "no MPBT header"
    load = load_low | load_high << 32
    entry = entry_low | entry_high << 32
    if sectors == 0 or sectors > ROM_MAX_SECTORS:
        return "bad sector count %d" % sectors
    if load % 4 != 0 or entry % 4 != 0:
        return "load or entry not aligned"
    if load < ROM_DDR_BASE or load >= ROM_DDR_END or load + sectors * BLOCK > ROM_DDR_END:
        return "load outside the DDR"
    if entry < load or entry >= load + sectors * BLOCK:
        return "entry outside the loaded blocks"

    # The values that make the ROM run stage 1 of this layout.
    if start_lba != STAGE1_START_LBA or sectors != STAGE1_SECTORS:
        return "does not load blocks 64 to 95"
    if load != STAGE1_LOAD or entry != STAGE1_ENTRY:
        return "does not enter stage 1"
    return None


def check(image):
    """Checks the image and prints what each part holds."""
    try:
        with open(image, "rb") as stream:
            block0 = stream.read(BLOCK)
            rom = rom_problem(block0)
            if rom is not None:
                raise ToolError("%s: ROM: %s" % (image, rom))
            size = stream.seek(0, os.SEEK_END)
            if size < (STAGE1_START_LBA + STAGE1_SECTORS) * BLOCK:
                raise ToolError("%s: ROM: the image ends inside stage 1" % image)
            stream.seek(STAGE1_LBA * BLOCK)
            problem = stage1_problem(stream.read(4))
            if problem is not None:
                raise ToolError("%s: stage 1 %s" % (image, problem))

            problems = []
            for lba in (STAGE2_LBA, STAGE2_COPY_LBA):
                stream.seek(lba * BLOCK)
                problems.append(stage2_problem(stream.read(STAGE2_MAX)))

            def read(offset, length):
                stream.seek(offset)
                return stream.read(length)

            stream.seek(HEADER_COPY_LBA * BLOCK)
            copy = stream.read(BLOCK)
            table = table_problem(read, size)
    except OSError as error:
        raise ToolError("%s: %s" % (image, error.strerror))

    print("MPBT: ok")
    for lba, problem in zip((STAGE2_LBA, STAGE2_COPY_LBA), problems):
        print("stage 2 at block %d: %s" % (lba, "ok" if problem is None else problem))
    header_copy_ok = copy == block0[:MPBT_BYTES] + bytes(BLOCK - MPBT_BYTES)
    print("header copy at block %d: %s" % (HEADER_COPY_LBA, "ok" if header_copy_ok else "differs"))
    print("partition table: %s" % ("ok" if table is None else table))
    if problems[0] is not None and problems[1] is not None:
        raise ToolError("%s: stage 2: %s; copy: %s" % (image, problems[0], problems[1]))


def main(arguments):
    """Runs one command and returns the exit status."""
    parser = Parser(prog="mp1-stage.py")
    commands = parser.add_subparsers(dest="command", required=True, parser_class=Parser)
    sealing = commands.add_parser("seal")
    sealing.add_argument("source")
    sealing.add_argument("target")
    installing = commands.add_parser("install")
    installing.add_argument("--stage1", required=True)
    installing.add_argument("--stage2", required=True)
    installing.add_argument("image")
    checking = commands.add_parser("check")
    checking.add_argument("image")
    try:
        options = parser.parse_args(arguments)
        if options.command == "seal":
            seal(options.source, options.target)
        elif options.command == "install":
            install(options.stage1, options.stage2, options.image)
        else:
            check(options.image)
    except (ToolError, OSError) as error:
        print("mp1-stage: %s" % error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
