#!/usr/bin/env python3

# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Builds the initial ramdisk of the Moonphaser SoC v1 SD card.

  make-mp1-image.py tree --from ROOT --list LIST OUTDIR
      Copies what LIST names from the staged root ROOT to the new directory
      OUTDIR.
  make-mp1-image.py ramdisk --root IMG --size-mib N OUT
      Writes the initial ramdisk's image: a GPT with the root IMG as its one
      partition.

The card itself is written and checked by moonphaser-soc's mp1-card.py.

Errors are one line on the standard error and exit status 1, the output is
left as it was and no half-written file stays.
"""

from __future__ import annotations

import argparse
import os
import shutil
import stat
import struct
import sys
import uuid
import zlib
from pathlib import Path
from typing import NamedTuple

SECTOR = 512
MIB = 1024 * 1024
SECTORS_PER_MIB = MIB // SECTOR

# The GPT of the ramdisk's image: the root starts 1 MiB in, and the backup
# table ends the disk.
PARTITION_LBA = 2048
GPT_ENTRY_COUNT = 128
GPT_ENTRY_SIZE = 128
GPT_ENTRY_SECTORS = GPT_ENTRY_COUNT * GPT_ENTRY_SIZE // SECTOR
GPT_PRIMARY_SECTORS = 2 + GPT_ENTRY_SECTORS
GPT_BACKUP_SECTORS = GPT_ENTRY_SECTORS + 1
ROOT_TYPE = uuid.UUID("516e7cb6-6ecf-11d6-8ff8-00022d09712b")
RAMDISK_GUID = uuid.UUID("7a656442-5244-4b76-a172-6d703172616d")
RAMDISK_ROOT_GUID = uuid.UUID("7a656442-5244-4b76-a172-6d7031727431")
RAMDISK_ROOT_LABEL = "zedBSD-root"


class ToolError(Exception):
    """A failure that is reported as one line."""


class Partition(NamedTuple):
    """One partition of a GPT."""

    type: uuid.UUID
    guid: uuid.UUID
    label: str
    first: int
    sectors: int


def input_size(path: Path, what: str) -> int:
    """Returns the size of an input file, refusing an empty one."""
    try:
        status = os.stat(path)
    except OSError as error:
        raise ToolError("%s: %s: %s" % (path, what, error.strerror))
    if not stat.S_ISREG(status.st_mode):
        raise ToolError("%s: %s is not a regular file" % (path, what))
    if status.st_size == 0:
        raise ToolError("%s: %s is empty" % (path, what))
    return status.st_size


def replace_output(output: Path) -> Path:
    """Returns the file an output is written to before it takes its name."""
    if os.path.lexists(output) and not stat.S_ISREG(os.lstat(output).st_mode):
        raise ToolError("%s: not a regular file, not written" % output)
    output.parent.mkdir(parents=True, exist_ok=True)
    partial = output.with_name(output.name + ".partial")
    if os.path.lexists(partial) and not stat.S_ISREG(os.lstat(partial).st_mode):
        raise ToolError("%s: not a regular file, not written" % partial)
    return partial


def copy_into(image, path: Path, size: int, offset: int) -> None:
    """Writes into the open image at offset the size bytes of the file path,
    which was measured to have them, refusing one that has grown or shrunk
    since."""
    image.seek(offset)
    with path.open("rb") as payload:
        left = size
        while left and (chunk := payload.read(min(MIB, left))):
            image.write(chunk)
            left -= len(chunk)
        if left or os.fstat(payload.fileno()).st_size != size:
            raise ToolError("%s: the file changed its size while it was read" % path)


# tree: the small root of the ramdisk.


def read_list(path: Path) -> list[tuple[str, str]]:
    """Reads the list of what the small root takes: (kind, relative path)."""
    entries = []
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        if not line.startswith("/"):
            raise ToolError("%s:%d: %s does not start with /" % (path, number, line))
        parts = [part for part in line.split("/") if part not in ("", ".")]
        if ".." in parts:
            raise ToolError("%s:%d: %s has .. in it" % (path, number, line))

        # "/a/**" is everything below a, "/a/" the directory alone, "/a" one file.
        kind = "entry"
        if parts and parts[-1] == "**":
            kind = "all"
            parts = parts[:-1]
        elif line.endswith("/"):
            kind = "directory"
        entries.append((kind, "/".join(parts)))
    return entries


def find_missing(source: Path, kind: str, relative: str) -> str | None:
    """Returns why the listed path is not in the root, or None."""
    parts = relative.split("/") if relative else []

    # Every directory on the way is a directory itself, not a link to one.
    path = source
    for index, part in enumerate(parts):
        path = path / part
        try:
            mode = os.lstat(path).st_mode
        except OSError:
            return "/%s is not there" % relative
        if index + 1 < len(parts) and not stat.S_ISDIR(mode):
            return "/%s is not below a directory" % relative
    mode = os.lstat(path).st_mode
    if kind == "entry" and not (stat.S_ISREG(mode) or stat.S_ISLNK(mode)):
        return "/%s is not a file or a symbolic link" % relative
    if kind != "entry" and not stat.S_ISDIR(mode):
        return "/%s is not a directory" % relative
    return None


def collect(source: Path, relative: str, kind: str, directories: set, files: set) -> None:
    """Adds one listed path, and the directories above it, to what is copied."""
    parts = relative.split("/") if relative else []
    for depth in range(1, len(parts)):
        directories.add("/".join(parts[:depth]))

    if kind == "entry":
        files.add(relative)
        return
    if relative:
        directories.add(relative)
    if kind != "all":
        return
    with os.scandir(source / relative) as children:
        for child in children:
            name = relative + "/" + child.name if relative else child.name
            mode = child.stat(follow_symlinks=False).st_mode
            if stat.S_ISDIR(mode):
                collect(source, name, "all", directories, files)
            elif stat.S_ISREG(mode) or stat.S_ISLNK(mode):
                files.add(name)
            else:
                raise ToolError("/%s is not a file, a link or a directory" % name)


def make_tree(args: argparse.Namespace) -> None:
    """Copies what the list names from the root to a new directory."""
    source = args.source
    output = args.output
    if not source.is_dir():
        raise ToolError("%s: not a directory" % source)
    if os.path.lexists(output):
        raise ToolError("%s: exists already" % output)

    # Everything listed is looked for before anything is written.
    entries = read_list(args.list)
    missing = []
    for kind, relative in entries:
        reason = find_missing(source, kind, relative)
        if reason is not None:
            missing.append(reason)
    if missing:
        raise ToolError("%s: %s" % (source, "; ".join(missing)))

    directories: set = set()
    files: set = set()
    for kind, relative in entries:
        collect(source, relative, kind, directories, files)

    # Makes the directories from the top down and copies into them.
    os.mkdir(output)
    for relative in sorted(directories):
        os.mkdir(output / relative)
    for relative in sorted(files):
        original = source / relative
        target = output / relative
        mode = os.lstat(original).st_mode
        if stat.S_ISLNK(mode):
            os.symlink(os.readlink(original), target)
        else:
            shutil.copyfile(original, target)
            os.chmod(target, stat.S_IMODE(mode))

    # The directories take their modes last, as one may forbid writing.
    for relative in sorted(directories, reverse=True):
        os.chmod(output / relative, stat.S_IMODE(os.lstat(source / relative).st_mode))
    os.chmod(output, stat.S_IMODE(os.stat(source).st_mode))


# The GPT of the ramdisk's image.


def gpt_header(disk_guid: uuid.UUID, current: int, backup: int, first: int, last: int,
               entries_lba: int, entries_crc: int) -> bytes:
    """Returns a GPT header block."""

    def pack(crc: int) -> bytes:
        return struct.pack("<8sIIIIQQQQ16sQIII", b"EFI PART", 0x00010000, 92,
                           crc, 0, current, backup, first, last,
                           disk_guid.bytes_le, entries_lba, GPT_ENTRY_COUNT,
                           GPT_ENTRY_SIZE, entries_crc)

    return pack(zlib.crc32(pack(0))).ljust(SECTOR, b"\0")


def gpt_blocks(total: int, disk_guid: uuid.UUID, first_usable: int,
               partitions: list[Partition]) -> tuple[bytes, bytes]:
    """Returns the two ends of a disk of total blocks with these partitions:
    blocks 0 to 33 (the protective MBR, the primary header and its entries) and
    the last 33 blocks (the backup entries and header)."""
    backup_header = total - 1
    backup_entries = backup_header - GPT_ENTRY_SECTORS
    last_usable = backup_entries - 1

    entries = bytearray(GPT_ENTRY_COUNT * GPT_ENTRY_SIZE)
    for index, partition in enumerate(partitions):
        struct.pack_into("<16s16sQQQ72s", entries, index * GPT_ENTRY_SIZE,
                         partition.type.bytes_le, partition.guid.bytes_le, partition.first,
                         partition.first + partition.sectors - 1, 0,
                         partition.label.encode("utf-16-le"))
    entries_crc = zlib.crc32(bytes(entries))

    # The protective MBR covers the disk after block 0, as far as 32 bits go.
    mbr = bytearray(SECTOR)
    mbr[0x1BE:0x1CE] = struct.pack("<B3sB3sII", 0, b"\x00\x02\x00", 0xEE, b"\xff\xff\xff",
                                   1, min(total - 1, 0xFFFFFFFF))
    mbr[510:512] = b"\x55\xaa"

    primary = bytes(mbr) + gpt_header(disk_guid, 1, backup_header, first_usable, last_usable,
                                      2, entries_crc) + bytes(entries)
    backup = bytes(entries) + gpt_header(disk_guid, backup_header, 1, first_usable, last_usable,
                                         backup_entries, entries_crc)
    return primary, backup


# ramdisk: a GPT disk that holds the small root.


def make_ramdisk(args: argparse.Namespace) -> None:
    """Writes the ramdisk's image around the root image."""
    size = input_size(args.root, "the root image")
    if size % MIB:
        raise ToolError("%s: the root image is not a whole number of MiB" % args.root)

    # One MiB of partition table at each end.
    needed = size // MIB + 2
    if args.size_mib != needed:
        raise ToolError("--size-mib is %d, but a %d MiB root needs %d" % (args.size_mib, size // MIB, needed))

    total = args.size_mib * SECTORS_PER_MIB
    root = Partition(ROOT_TYPE, RAMDISK_ROOT_GUID, RAMDISK_ROOT_LABEL, PARTITION_LBA, size // SECTOR)
    primary, backup = gpt_blocks(total, RAMDISK_GUID, GPT_PRIMARY_SECTORS, [root])

    partial = replace_output(args.output)
    # Writing the root itself, by either name, would destroy it.
    for written in (args.output, partial):
        if os.path.exists(written) and os.path.samefile(written, args.root):
            raise ToolError("%s: the same file as --root, not written" % written)
    try:
        with partial.open("wb") as image:
            image.truncate(total * SECTOR)

            # The primary table, the root, and the backup table at the end.
            image.write(primary)
            copy_into(image, args.root, size, root.first * SECTOR)
            image.seek((total - GPT_BACKUP_SECTORS) * SECTOR)
            image.write(backup)
        os.replace(partial, args.output)
    finally:
        partial.unlink(missing_ok=True)


def main(arguments: list[str]) -> int:
    """Runs one command and returns the exit status."""
    parser = argparse.ArgumentParser(prog="make-mp1-image.py", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    tree = commands.add_parser("tree")
    tree.add_argument("--from", dest="source", type=Path, required=True)
    tree.add_argument("--list", type=Path, required=True)
    tree.add_argument("output", type=Path)

    ramdisk = commands.add_parser("ramdisk")
    ramdisk.add_argument("--root", type=Path, required=True)
    ramdisk.add_argument("--size-mib", type=int, required=True)
    ramdisk.add_argument("output", type=Path)

    options = parser.parse_args(arguments)
    actions = {"tree": make_tree, "ramdisk": make_ramdisk}
    try:
        actions[options.command](options)
    except (ToolError, OSError, UnicodeDecodeError) as error:
        print("make-mp1-image.py: %s: %s" % (options.command, error), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
