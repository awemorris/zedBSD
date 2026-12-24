#!/usr/bin/python3
# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib
"""Writes the examples of license indexes that are not kept in git.

    /usr/bin/python3 -I tests/license-index/generate.py OUT

Makes OUT/CASE/D and OUT/CASE/expect, in the form of the kept examples
(README.md): the limits of a line, of the index and of the number of items,
each at the limit and one past it, and the files that cannot be opened.
Running it again over the same OUT writes the same cases again.  The
unreadable cases have mode 0; a user that can open every file cannot use
them.
"""

import os
import sys

LINE_MAX = 1023
INDEX_MAX = 65536
ITEM_MAX = 256

TEXT = b"The text of a license.\n"
GOOD = ["name=Good", "license=Zlib", "files=LICENSE"]
GOOD_OUT = ["item Good||Zlib", "file LICENSE"]
NO_INDEX = ["noindex", "other +LICENSE", "other LICENSE"]


def lines(rows):
    return "".join(row + "\n" for row in rows).encode("ascii")


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    if os.path.exists(path):
        os.chmod(path, 0o644)
    with open(path, "wb") as out:
        out.write(data)


def case(root, name, files, check, shown):
    for leaf, data in files.items():
        write(os.path.join(root, name, "D", leaf), data)
    write(os.path.join(root, name, "expect"), lines(["check " + check] + shown))


def padded(size):
    """An index of one right item, made exactly size bytes long with comments."""
    index = lines(GOOD + [""])
    while len(index) < size:
        room = size - len(index)
        row = min(room, 1000)
        # Never leaves a rest too short for a comment line ("#" and newline).
        if room - row == 1:
            row -= 1
        index += b"#" + b"x" * (row - 2) + b"\n"
    assert len(index) == size
    return index


def numbered(count):
    """count right items, each naming LICENSE, and what the reader shows of them."""
    rows = []
    shown = []
    for number in range(count):
        rows += ["name=Item %d" % number, "license=Zlib", "files=LICENSE", ""]
        shown += ["item Item %d||Zlib" % number, "file LICENSE"]
    return rows, shown


def main():
    if len(sys.argv) != 2:
        sys.stderr.write("usage: generate.py OUT\n")
        return 2
    root = sys.argv[1]

    # A line of 1023 bytes is right; one of 1024 drops its item.
    for name, length, check, before, after in (
            ("line-1023", LINE_MAX, "ok", ["item Long||Zlib", "file LICENSE"], []),
            ("long-line", LINE_MAX + 1, "error", [], ["dropped 1"])):
        note = "note=" + "n" * (length - len("note="))
        assert len(note) == length
        index = lines(["name=Long", "license=Zlib", "files=LICENSE", note, ""] + GOOD)
        case(root, name, {"+LICENSE": index, "LICENSE": TEXT}, check, before + GOOD_OUT + after)

    # A comment line past the limit is passed over, and is an error to the check.
    index = lines(["#" + "c" * LINE_MAX] + GOOD)
    case(root, "long-comment", {"+LICENSE": index, "LICENSE": TEXT}, "error", GOOD_OUT)

    # An index of 65536 bytes is right; one of 65537 is not used.
    case(root, "size-65536", {"+LICENSE": padded(INDEX_MAX), "LICENSE": TEXT}, "ok", GOOD_OUT)
    case(root, "too-big", {"+LICENSE": padded(INDEX_MAX + 1), "LICENSE": TEXT}, "error", NO_INDEX)

    # 256 items are right, a block of comments not counted; 257 are not used.
    rows, shown = numbered(ITEM_MAX)
    index = lines(["# Only a comment.", ""] + rows)
    case(root, "items-256", {"+LICENSE": index, "LICENSE": TEXT}, "ok", shown)
    rows, shown = numbered(ITEM_MAX + 1)
    case(root, "too-many-items", {"+LICENSE": lines(rows), "LICENSE": TEXT}, "error", NO_INDEX)

    # Wrong items count towards the limit too.
    rows, shown = numbered(ITEM_MAX - 1)
    rows += ["wrong", "", "also wrong", ""]
    case(root, "too-many-blocks", {"+LICENSE": lines(rows), "LICENSE": TEXT}, "error", NO_INDEX)

    # A text that cannot be opened keeps its item; an index that cannot be opened is not used.
    case(root, "unreadable", {"+LICENSE": lines(GOOD), "LICENSE": TEXT}, "error",
         ["item Good||Zlib", "unreadable LICENSE"])
    os.chmod(os.path.join(root, "unreadable", "D", "LICENSE"), 0)
    case(root, "unreadable-index", {"+LICENSE": lines(GOOD), "LICENSE": TEXT}, "error",
         ["noindex", "unreadable +LICENSE", "other LICENSE"])
    os.chmod(os.path.join(root, "unreadable-index", "D", "+LICENSE"), 0)
    return 0


if __name__ == "__main__":
    sys.exit(main())
