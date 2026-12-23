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
sysroot/usr/include in BUILD.  The removal itself does not use that path
again: it opens BUILD, goes down one directory at a time without following
a symbolic link, and removes a name only in a directory it holds open, so
that a link put in the place of a directory meanwhile leads it nowhere
else.  An empty or an unexpected value, a directory that cannot be read and
a file that cannot be removed are errors: the exit status is 1 and LIST
stays as it was, so that the next build tries again.
"""

from __future__ import annotations

import argparse
import os
import stat
import sys

# A directory itself, never what a symbolic link of its name leads to.
OPEN_DIRECTORY = os.O_RDONLY | os.O_DIRECTORY | os.O_NOFOLLOW

# Where the headers are in the build directory.
INCLUDE = ("sysroot", "usr", "include")


class HeadersError(Exception):
    """A failure that is reported in a line and ends the run."""


def checked_build(build, include):
    """The resolved path of the build directory, or an error when include is not its sysroot's usr/include."""
    if not build.strip() or not include.strip():
        raise HeadersError(f"the build directory ({build!r}) or the directory of the headers ({include!r}) is empty")
    top = os.path.realpath(build)
    if top == os.path.sep:
        raise HeadersError(f"the build directory ({build!r}) is the root of the file system")
    expected = os.path.join(top, *INCLUDE)
    directory = os.path.realpath(include)
    if directory != expected:
        raise HeadersError(f"the directory of the headers is {directory}, not {expected}; nothing is removed")
    return top


def checked_headers(headers):
    """The headers as a set, or an error when there is none or one leads out of the directory."""
    if not headers:
        raise HeadersError("no header is given; nothing is removed")
    for header in headers:
        if os.path.isabs(header) or os.path.normpath(header) != header or header.split(os.path.sep)[0] in (".", ".."):
            raise HeadersError(f"{header!r} is not a path below the directory of the headers; nothing is removed")
    return set(headers)


def leading_directories(headers):
    """The directories that lead to a header, relative to the directory of the headers."""
    directories = set()
    for header in headers:
        parent = os.path.dirname(header)
        while parent:
            directories.add(parent)
            parent = os.path.dirname(parent)
    return directories


def open_include(top):
    """The directory of the headers held open, or None when the build has no sysroot yet."""
    try:
        directory = os.open(top, OPEN_DIRECTORY)
    except FileNotFoundError:
        return None
    for name in INCLUDE:
        try:
            below = os.open(name, OPEN_DIRECTORY, dir_fd=directory)
        except FileNotFoundError:
            return None
        finally:
            os.close(directory)
        directory = below
    return directory


def remove_others(directory, path, headers, kept):
    """Removes from an open directory what is no header and leads to none; path is its own, "" for the first one."""
    for name in sorted(os.listdir(directory)):
        relative = os.path.join(path, name)
        try:
            if not stat.S_ISDIR(os.stat(name, dir_fd=directory, follow_symlinks=False).st_mode):
                # A symbolic link is a file here, and only the link goes.
                if relative not in headers:
                    os.unlink(name, dir_fd=directory)
                continue
            below = os.open(name, OPEN_DIRECTORY, dir_fd=directory)
        except FileNotFoundError:
            # Another make that takes the same headers away was first.
            continue
        try:
            remove_others(below, relative, headers, kept)
        finally:
            os.close(below)

        # A directory that leads to a header stays, also when it is empty:
        # another make may just have made it to put the header in.
        if relative not in kept:
            try:
                os.rmdir(name, dir_fd=directory)
            except FileNotFoundError:
                pass


def main():
    parser = argparse.ArgumentParser(description="Removes the headers the tree no longer has from the sysroot.")
    parser.add_argument("--build", required=True)
    parser.add_argument("--include", required=True)
    parser.add_argument("--list", required=True)
    parser.add_argument("headers", nargs="*")
    options = parser.parse_args()

    top = checked_build(options.build, options.include)
    headers = checked_headers(options.headers)
    text = "".join(f"{header}\n" for header in sorted(headers))
    try:
        with open(options.list, encoding="utf-8") as stream:
            if stream.read() == text:
                return
    except FileNotFoundError:
        pass

    directory = open_include(top)
    if directory is not None:
        try:
            remove_others(directory, "", headers, leading_directories(headers))
        finally:
            os.close(directory)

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
