#!/usr/bin/env python3

# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Checks the directories of licenses of a root tree.

  rootfs-licenses.py --root ROOT

Every directory of ROOT/usr/share/licenses/ must hold an index named
+LICENSE whose items name the license texts of that directory
(licenses(5) is the form; the reader of the desktop's Settings,
userland/desktop/settings/licenses.c, is the other side of it).  Settings
shows a text even when its index is wrong; this check refuses the fault, so
that a root is never made with one.  The examples of tests/license-index/
are read by both.

A fault is a line "PATH: reason" and the exit status 1: a directory with no
index or an unusable one, a wrong line or item, a license line that does not
follow the grammar of SPDX's expressions (whether an identifier is on SPDX's
list is not looked at), a text that is named but cannot be shown or is empty,
and a file, directory or link that no item names.  A key the manual does not list and
a value with spaces at either end are warnings, which do not fail.  A file
directly under licenses/ is a fault too.
"""

from __future__ import annotations

import argparse
import os
import re
import stat
import sys

INDEX_NAME = "+LICENSE"
LINE_MAX = 1023
INDEX_MAX = 65536
ITEM_MAX = 256

KNOWN_KEYS = ("name", "version", "license", "www", "note", "files", "extra")

# A license of SPDX's list, with "or later" written as +, or one of our own.
LICENSE_ID = re.compile(r"(DocumentRef-[A-Za-z0-9.-]+:)?LicenseRef-[A-Za-z0-9.-]+|[A-Za-z0-9][A-Za-z0-9.-]*\+?")
EXCEPTION_ID = re.compile(r"[A-Za-z0-9][A-Za-z0-9.-]*")
OPERATORS = ("AND", "OR", "WITH")


class Faults:
    """What is wrong with one directory: errors, and warnings."""

    def __init__(self):
        self.errors = []
        self.warnings = []


def shown(name):
    """A name as it can be printed in a line."""
    if name.isprintable():
        return name
    return name.encode("unicode_escape", "backslashreplace").decode("ascii")


def expression_valid(text):
    """Whether text is an SPDX license expression."""
    tokens = re.findall(r"\(|\)|[^ ()]+", text)

    def operand(position):
        if position >= len(tokens):
            return None
        token = tokens[position]
        if token == "(":
            position = alternatives(position + 1)
            if position is None or position >= len(tokens) or tokens[position] != ")":
                return None
            return position + 1
        if token in OPERATORS or not LICENSE_ID.fullmatch(token):
            return None
        position += 1
        if position < len(tokens) and tokens[position] == "WITH":
            position += 1
            if position >= len(tokens) or tokens[position] in OPERATORS or not EXCEPTION_ID.fullmatch(tokens[position]):
                return None
            position += 1
        return position

    def terms(position):
        position = operand(position)
        while position is not None and position < len(tokens) and tokens[position] == "AND":
            position = operand(position + 1)
        return position

    def alternatives(position):
        position = terms(position)
        while position is not None and position < len(tokens) and tokens[position] == "OR":
            position = terms(position + 1)
        return position

    return alternatives(0) == len(tokens)


def kind_of(path):
    """What a name of a directory of licenses is, without following a link."""
    try:
        mode = os.lstat(path).st_mode
    except OSError:
        return "unreadable"
    if stat.S_ISLNK(mode):
        return "link"
    if stat.S_ISDIR(mode):
        return "directory"
    if not stat.S_ISREG(mode):
        return "special"
    try:
        with open(path, "rb"):
            pass
    except OSError:
        return "unreadable"
    return "file"


def index_lines(path, kinds, faults, index_path=None):
    """The lines of a directory's index, or None when it cannot be used at all."""
    if index_path is None:
        kind = kinds.get(INDEX_NAME)
        if kind is None:
            faults.errors.append(f"no index ({INDEX_NAME})")
            return None
        if kind != "file":
            faults.errors.append(f"{INDEX_NAME} is not a file that can be read ({kind})")
            return None
        index_path = os.path.join(path, INDEX_NAME)
    else:
        if not os.path.lexists(index_path):
            faults.errors.append(f"no index ({INDEX_NAME})")
            return None
        kind = kind_of(index_path)
        if kind != "file":
            faults.errors.append(f"{INDEX_NAME} is not a file that can be read ({kind})")
            return None
    with open(index_path, "rb") as stream:
        data = stream.read(INDEX_MAX + 1)
    if len(data) > INDEX_MAX:
        faults.errors.append(f"{INDEX_NAME} is longer than {INDEX_MAX} bytes")
        return None
    if b"\0" in data:
        faults.errors.append(f"{INDEX_NAME} holds a NUL byte")
        return None
    if data.startswith(b"\xef\xbb\xbf"):
        faults.errors.append(f"{INDEX_NAME} begins with a byte order mark")
        return None
    try:
        data.decode("utf-8")
    except UnicodeDecodeError:
        faults.errors.append(f"{INDEX_NAME} is not UTF-8")
        return None
    return data.split(b"\n")


def read_blocks(lines, faults):
    """The items of an index with their lines' keys and values; reports the wrong lines."""
    blocks = []
    block = None
    for number, raw in enumerate(lines, 1):
        if not raw:
            block = None
            continue
        where = f"{INDEX_NAME} line {number}"
        wrong = False
        if len(raw) > LINE_MAX:
            faults.errors.append(f"{where} is longer than {LINE_MAX} bytes")
            wrong = True
        if any(byte < 0x20 or byte == 0x7f for byte in raw):
            faults.errors.append(f"{where} holds a control character")
            wrong = True
        if raw.startswith(b"#"):
            continue
        if block is None:
            block = {"line": number, "pairs": [], "wrong": False}
            blocks.append(block)
        key, equals, value = raw.decode("utf-8").partition("=")
        if not equals or not key:
            faults.errors.append(f"{where} is not key=value")
            wrong = True
        else:
            # A wrong line's key still counts, so that one fault is not also reported as a missing key.
            block["pairs"].append((number, key, value))
        if wrong:
            block["wrong"] = True
    return blocks


def check_item(block, kinds, empty, faults, named):
    """Checks one item and returns its parsed fields.  named collects the files that the items name."""
    where = f"{INDEX_NAME} item at line {block['line']}"
    values = {}
    for number, key, value in block["pairs"]:
        if key in values:
            faults.errors.append(f"{INDEX_NAME} line {number} gives {shown(key)} a second time")
        values[key] = value
        if key not in KNOWN_KEYS:
            faults.warnings.append(f"{INDEX_NAME} line {number} has the unknown key {shown(key)}")
        if value.strip(" ") and value != value.strip(" "):
            faults.warnings.append(f"{INDEX_NAME} line {number} has spaces at an end of its value")

    for key in ("name", "license", "files"):
        if key not in values:
            faults.errors.append(f"{where} has no {key}")
    for key in ("name", "license", "note"):
        if key in values and not values[key].strip(" "):
            faults.errors.append(f"{where} has an empty {key}")
    license_text = values.get("license", "")
    if not block["wrong"] and license_text.strip(" ") and not expression_valid(license_text):
        faults.errors.append(f"{where}: the license is not an SPDX expression: {shown(license_text)}")

    given = set()
    parsed_files = {"files": [], "extra": []}
    for key in ("files", "extra"):
        for name in values.get(key, "").split(" "):
            if not name:
                continue
            named.add(name)
            parsed_files[key].append(name)
            if "/" in name or name in (".", "..", INDEX_NAME):
                faults.errors.append(f"{where} may not name {shown(name)}")
            elif name in given:
                faults.errors.append(f"{where} names {shown(name)} twice")
            elif kinds is not None and name not in kinds:
                faults.errors.append(f"{where} names {shown(name)}, which is not there")
            elif kinds is not None and kinds[name] != "file":
                faults.errors.append(f"{where} names {shown(name)}, which cannot be shown ({kinds[name]})")
            elif key == "files" and name in empty:
                faults.errors.append(f"{where} names {shown(name)}, which is empty")
            given.add(name)

    return {
        "line": block["line"],
        "name": values.get("name", ""),
        "version": values.get("version", ""),
        "license": values.get("license", ""),
        "www": values.get("www", ""),
        "note": values.get("note", ""),
        "files": parsed_files["files"],
        "extra": parsed_files["extra"],
        "values": values,
        "wrong": block["wrong"],
    }


def _read_blocks_and_check(lines, kinds, empty, faults):
    """Parses blocks from lines, checks items and unlisted entries, and returns the item list."""
    blocks = read_blocks(lines, faults)
    if len(blocks) > ITEM_MAX:
        faults.errors.append(f"{INDEX_NAME} has more than {ITEM_MAX} items")
        return []
    if not blocks:
        faults.errors.append(f"{INDEX_NAME} has no item")

    items = []
    named = set()
    for block in blocks:
        items.append(check_item(block, kinds, empty, faults, named))

    if kinds is not None:
        for name in sorted(kinds):
            if name != INDEX_NAME and name not in named:
                slash = "/" if kinds[name] == "directory" else ""
                faults.errors.append(f"{shown(name)}{slash} is named by no item")
    return items


def read_index_file(index_path, kinds=None, empty=None):
    """Reads and checks one +LICENSE file; returns (items, Faults)."""
    faults = Faults()
    lines = index_lines(None, kinds or {}, faults, index_path=index_path)
    if lines is None:
        return [], faults
    items = _read_blocks_and_check(lines, kinds, empty or set(), faults)
    return items, faults


def read_directory(path):
    """Reads and checks one directory of licenses; returns (items, Faults)."""
    faults = Faults()
    try:
        names = os.listdir(path)
    except OSError as error:
        faults.errors.append(f"cannot be read: {error.strerror}")
        return [], faults
    kinds = {name: kind_of(os.path.join(path, name)) for name in names}
    empty = {name for name in names if kinds[name] == "file" and os.lstat(os.path.join(path, name)).st_size == 0}

    lines = index_lines(path, kinds, faults)
    if lines is None:
        return [], faults
    items = _read_blocks_and_check(lines, kinds, empty, faults)
    return items, faults


def check_directory(path):
    """The faults of one directory of licenses."""
    _, faults = read_directory(path)
    return faults


def check_root(root):
    """The faults of every directory of licenses of a root: (path, Faults) pairs."""
    licenses = os.path.join(root, "usr", "share", "licenses")
    if not os.path.lexists(licenses):
        return []
    if kind_of(licenses) != "directory":
        faults = Faults()
        faults.errors.append("is not a directory")
        return [("/usr/share/licenses", faults)]
    results = []
    for name in sorted(os.listdir(licenses)):
        path = os.path.join(licenses, name)
        where = f"/usr/share/licenses/{shown(name)}"
        if kind_of(path) != "directory":
            faults = Faults()
            faults.errors.append("is not a directory: each license has a directory of its own")
        else:
            faults = check_directory(path)
        results.append((where, faults))
    return results


def main():
    parser = argparse.ArgumentParser(description="Checks the directories of licenses of a root tree.")
    parser.add_argument("--root", required=True)
    options = parser.parse_args()

    if not os.path.isdir(options.root):
        print(f"rootfs-licenses: no root tree at {options.root}", file=sys.stderr)
        return 1
    failed = 0
    for where, faults in check_root(options.root):
        for warning in faults.warnings:
            print(f"rootfs-licenses: warning: {where}: {warning}", file=sys.stderr)
        for error in faults.errors:
            print(f"rootfs-licenses: {where}: {error}", file=sys.stderr)
            failed = 1
    if failed:
        print("rootfs-licenses: see licenses(5) for the form of the index", file=sys.stderr)
    return failed


if __name__ == "__main__":
    try:
        sys.exit(main())
    except OSError as error:
        print(f"rootfs-licenses: {error}", file=sys.stderr)
        sys.exit(1)
