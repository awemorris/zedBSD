#!/usr/bin/env python3

# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

"""Copies what the packages made for the root into the root's tree.

  rootfs-packages.py --build BUILD --root ROOT PACKAGE...

The packages are the ones the configuration selects.  A package's directory
in the build, BUILD/packages/PACKAGE/, holds two records of it:

  root-files  written by the package's own make (userland/base/package.mk):
                file PATH:MODE:SOURCE[:ORIGIN]
                                        a file of the root, SOURCE relative
                                        to BUILD, and for a file that is only
                                        copied, the ORIGIN it is a copy of
                need PACKAGE            a package that makes a library this
                                        one links
  needs       written by the build of all the packages (mk/userland.mk): the
              names of the packages made before this one

The root gets the files of the selected packages and of the packages they
need, to any depth, which are the packages a build from nothing makes.  Only
what the records list is copied: the build directory may still hold files of
an earlier build (of a package that is gone or no longer selected, or at a
place a program has left), and those stay out of the root.

Two packages may name one path when they copy the same ORIGIN there.  Two
that put different files at one path (two origins, or a file that either of
them makes) are an error, since the build directory holds only the one made
last.  So are a record or a file of a record that is missing, and a path
that leads out of the root or of BUILD: the exit status is 1 and nothing
that needs the root's tree goes on.
"""

from __future__ import annotations

import argparse
import os
import shutil
import sys


class RecordError(Exception):
    """A failure that is reported in a line and ends the run."""


def inside(path):
    """Whether a path, taken below a directory, stays there."""
    return bool(path) and ".." not in path.split("/")


class Package:
    """What the records of one package say."""

    def __init__(self, build, name):
        self.files = []
        self.libraries = []
        directory = os.path.join(build, "packages", name)
        try:
            with open(os.path.join(directory, "root-files"), encoding="utf-8") as stream:
                lines = stream.read().split("\n")
        except FileNotFoundError:
            raise RecordError(f"the package {name} has no record of its files ({directory}/root-files)") from None
        for line in lines:
            if not line:
                continue
            kind, _, value = line.partition(" ")
            if kind == "file":
                path, mode, source, *origin = value.split(":", 3)
                if not path.startswith("/") or not inside(path) or source.startswith("/") or not inside(source):
                    raise RecordError(f"the record of the package {name} has a path that leads elsewhere: {line}")
                # What is no copy is this package's own.
                self.files.append((path, int(mode, 8), source, origin[0] if origin else f"the package {name}"))
            elif kind == "need":
                self.libraries.append(value)
            else:
                raise RecordError(f"the record of the package {name} has an unknown line: {line}")
        # A package only another package's make made has no record of this kind.
        try:
            with open(os.path.join(directory, "needs"), encoding="utf-8") as stream:
                self.needs = stream.read().split()
        except FileNotFoundError:
            self.needs = []


def live_packages(build, selected):
    """The records of the selected packages and of those they need, by name."""
    packages = {}

    def take(name):
        if name not in packages:
            packages[name] = Package(build, name)
        return packages[name]

    # The build of all the packages makes a package's needs before it.
    pending = list(selected)
    made = set()
    while pending:
        name = pending.pop()
        if name in made:
            continue
        made.add(name)
        pending.extend(take(name).needs)

    # A package's own make makes the libraries that are still missing then,
    # and theirs, without looking at the needs.
    pending = [library for name in made for library in packages[name].libraries]
    while pending:
        name = pending.pop()
        if name in made:
            continue
        made.add(name)
        pending.extend(take(name).libraries)
    return packages


def main():
    parser = argparse.ArgumentParser(description="Copies the packages' files into the root's tree.")
    parser.add_argument("--build", required=True)
    parser.add_argument("--root", required=True)
    parser.add_argument("packages", nargs="*")
    options = parser.parse_args()

    packages = live_packages(options.build, options.packages)

    # Two packages may name one file (at and batch, /etc/at.deny), but not two.
    chosen = {}
    for name in sorted(packages):
        for path, *file in packages[name].files:
            before, other = chosen.setdefault(path, (file, name))
            if before != file:
                raise RecordError(f"the packages {other} and {name} put different files at {path} "
                                  f"({before[2]}, {file[2]})")

    for path in sorted(chosen):
        (mode, source, _), name = chosen[path]
        made = os.path.join(options.build, source)
        destination = os.path.join(options.root, path.lstrip("/"))
        if not os.path.isfile(made):
            raise RecordError(f"the package {name} lists {path}, which is not in the build ({made})")
        os.makedirs(os.path.dirname(destination), exist_ok=True)
        shutil.copyfile(made, destination)
        os.chmod(destination, mode)


if __name__ == "__main__":
    try:
        main()
    except (RecordError, OSError, ValueError) as error:
        print(f"rootfs-packages: {error}", file=sys.stderr)
        sys.exit(1)
