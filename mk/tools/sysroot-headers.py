#!/usr/bin/env python3

# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Takes the headers the tree no longer has out of the build's sysroot.

  sysroot-headers.py --build BUILD --include DIRECTORY --list LIST HEADER...

The headers are the ones the sysroot should have, relative to DIRECTORY,
which is the sysroot's usr/include.  LIST keeps them from one build to the
next: when it already says the same nothing is done, and otherwise every
other file of DIRECTORY is removed, then every directory that leads to no
header of the list, and LIST is written.

Nothing is removed unless DIRECTORY is, with every symbolic link resolved,
sysroot/usr/include in BUILD.  An empty or an unexpected value, a directory
that cannot be read and a file that cannot be removed are errors: the exit
status is 1 and LIST stays as it was, so that the next build tries again.
"""

from __future__ import annotations

import argparse
import os
import sys


class HeadersError(Exception):
    """A failure that is reported in a line and ends the run."""


def checked_directory(build, include):
    """The resolved path of the sysroot's headers, or an error when include is any other place."""
    if not build.strip() or not include.strip():
        raise HeadersError(f"the build directory ({build!r}) or the directory of the headers ({include!r}) is empty")
    top = os.path.realpath(build)
    if top == os.path.sep:
        raise HeadersError(f"the build directory ({build!r}) is the root of the file system")
    expected = os.path.join(top, "sysroot", "usr", "include")
    directory = os.path.realpath(include)
    if directory != expected:
        raise HeadersError(f"the directory of the headers is {directory}, not {expected}; nothing is removed")
    return directory


def checked_headers(headers):
    """The headers as a set, or an error when there is none or one leads out of the directory."""
    if not headers:
        raise HeadersError("no header is given; nothing is removed")
    for header in headers:
        if os.path.isabs(header) or os.path.normpath(header) != header or header.split(os.path.sep)[0] in (".", ".."):
            raise HeadersError(f"{header!r} is not a path below the directory of the headers; nothing is removed")
    return set(headers)


def stop(error):
    """Ends a walk at a directory that cannot be read."""
    raise error


def remove_others(directory, headers):
    """Removes from directory, a checked path, the files that are not headers and the directories without any."""
    # The directories that lead to a header stay, also when they are empty:
    # another make may just have made one to put its header in.
    kept = set()
    for header in headers:
        parent = os.path.dirname(header)
        while parent:
            kept.add(parent)
            parent = os.path.dirname(parent)

    # The directories below come first, so that each is empty when its turn comes.
    for path, directories, files in os.walk(directory, topdown=False, onerror=stop):
        links = [name for name in directories if os.path.islink(os.path.join(path, name))]
        for name in files + links:
            victim = os.path.join(path, name)
            if os.path.relpath(victim, directory) not in headers:
                remove(os.remove, victim)
        if path != directory and os.path.relpath(path, directory) not in kept:
            remove(os.rmdir, path)


def remove(function, victim):
    """Removes one file or one empty directory, which another make may have removed already."""
    try:
        function(victim)
    except FileNotFoundError:
        pass


def main():
    parser = argparse.ArgumentParser(description="Removes the headers the tree no longer has from the sysroot.")
    parser.add_argument("--build", required=True)
    parser.add_argument("--include", required=True)
    parser.add_argument("--list", required=True)
    parser.add_argument("headers", nargs="*")
    options = parser.parse_args()

    directory = checked_directory(options.build, options.include)
    headers = checked_headers(options.headers)
    text = "".join(f"{header}\n" for header in sorted(headers))
    try:
        with open(options.list, encoding="utf-8") as stream:
            if stream.read() == text:
                return
    except FileNotFoundError:
        pass

    if os.path.isdir(directory):
        remove_others(directory, headers)

    # The kernel's make and the packages' make run at the same time and both
    # come here, so each writes a file of its own and moves it into place.
    temporary = f"{options.list}.tmp.{os.getpid()}"
    os.makedirs(os.path.dirname(os.path.abspath(options.list)), exist_ok=True)
    with open(temporary, "w", encoding="utf-8") as stream:
        stream.write(text)
    os.replace(temporary, options.list)


if __name__ == "__main__":
    try:
        main()
    except (HeadersError, OSError, ValueError) as error:
        print(f"sysroot-headers: {error}", file=sys.stderr)
        sys.exit(1)
