#!/usr/bin/env python3
"""split-system-payload.py: splits the installer's system payload into the kernel's part and the root file system's.

Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

    split-system-payload.py --payload DIRECTORY --kernel-dir DIRECTORY --rootfs-dir DIRECTORY

PAYLOAD is what installer-units.py writes (index, boot/ and units/).  Two
directories are made from it, each of the same form, so that the same readers
open a tarball of either:

    KERNEL-DIR   index (the format line and the boot lines), boot/NAME
    ROOTFS-DIR   index (the format line and every line that is not a boot
                 line: unit, setid, license, item), units/NAME.tar.gz

The lines keep the order they have in PAYLOAD's index.  A file that a line
names (boot/NAME of a boot line, units/NAME.tar.gz of a unit line) must be in
PAYLOAD and have the size the line gives, or nothing is made.  The two
directories are for tar to pack as the release's zedbsd-kernel-ARCH.tar and
zedbsd-rootfs-ARCH.tar.
"""
from __future__ import annotations

import argparse
import os
import shutil
import sys

# The fields of the lines this tool reads: the field that is the size in bytes.
BOOT_SIZE_FIELD = 3
UNIT_SIZE_FIELD = 5


def fail(text: str) -> None:
	"""Reports a problem and stops."""
	print(f"split-system-payload: {text}", file=sys.stderr)
	sys.exit(1)


def read_index(payload: str) -> list[str]:
	"""The lines of the payload's index, each with its newline."""
	path = os.path.join(payload, "index")
	try:
		with open(path, encoding="utf-8") as stream:
			lines = stream.readlines()
	except OSError as error:
		fail(f"cannot read {path}: {error}")
	if not lines or lines[0].rstrip("\n").split("\t") != ["format", "1"]:
		fail(f"{path} does not begin with the line 'format 1'")
	return lines


def plain_name(name: str, line: str) -> str:
	"""The name a line gives for a file, which must be one name and not a path."""
	if not name or name in (".", "..") or "/" in name:
		fail(f"not a plain file name ({name!r}) in the line: {line.rstrip()}")
	return name


def needed_file(payload: str, relative: str, size_text: str, line: str) -> str:
	"""The path of a file the payload must have, of the size the line gives."""
	path = os.path.join(payload, relative)
	try:
		size = os.stat(path).st_size
	except OSError:
		fail(f"{relative} is missing from the payload: {line.rstrip()}")
	if not size_text.isdigit() or int(size_text) != size:
		fail(f"{relative} has {size} bytes, not {size_text}: {line.rstrip()}")
	return path


def put(index_lines: list[str], files: list[tuple[str, str]], directory: str) -> None:
	"""Makes the directory with the index and the files, each (source, path below the directory)."""
	os.makedirs(directory, exist_ok=True)
	index = os.path.join(directory, "index")
	for source, relative in files:
		destination = os.path.join(directory, relative)
		os.makedirs(os.path.dirname(destination), exist_ok=True)
		shutil.copyfile(source, destination)
		os.chmod(destination, 0o644)
	with open(index, "w", encoding="utf-8") as stream:
		stream.writelines(index_lines)
	os.chmod(index, 0o644)


def main() -> int:
	parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
	parser.add_argument("--payload", required=True, help="installer-units.py's output")
	parser.add_argument("--kernel-dir", required=True, help="where the kernel's part is made")
	parser.add_argument("--rootfs-dir", required=True, help="where the root file system's part is made")
	arguments = parser.parse_args()

	kernel_lines = ["format\t1\n"]
	rootfs_lines = ["format\t1\n"]
	kernel_files: list[tuple[str, str]] = []
	rootfs_files: list[tuple[str, str]] = []
	seen: set[str] = set()
	for line in read_index(arguments.payload)[1:]:
		fields = line.rstrip("\n").split("\t")
		if fields[0] == "boot":
			if len(fields) < 5:
				fail(f"a boot line needs 5 fields: {line.rstrip()}")
			name = plain_name(fields[1], line)
			relative = f"boot/{name}"
			if relative in seen:
				fail(f"{relative} is named twice")
			seen.add(relative)
			kernel_files.append((needed_file(arguments.payload, relative, fields[BOOT_SIZE_FIELD], line), relative))
			kernel_lines.append(line)
			continue
		if fields[0] == "unit":
			if len(fields) < 10:
				fail(f"a unit line needs 10 fields: {line.rstrip()}")
			name = plain_name(fields[1], line)
			relative = f"units/{name}.tar.gz"
			if relative in seen:
				fail(f"{relative} is named twice")
			seen.add(relative)
			rootfs_files.append((needed_file(arguments.payload, relative, fields[UNIT_SIZE_FIELD], line), relative))
		rootfs_lines.append(line)

	if not kernel_files:
		fail("the index has no boot line")
	if not rootfs_files:
		fail("the index has no unit line")

	for directory in (arguments.kernel_dir, arguments.rootfs_dir):
		if os.path.exists(os.path.join(directory, "index")):
			fail(f"{directory} has an index already")
	put(kernel_lines, kernel_files, arguments.kernel_dir)
	put(rootfs_lines, rootfs_files, arguments.rootfs_dir)
	print(f"split-system-payload: {len(kernel_files)} boot files, {len(rootfs_files)} units")
	return 0


if __name__ == "__main__":
	sys.exit(main())
