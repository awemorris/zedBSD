#!/usr/bin/env python3
# zedBSD
# Copyright (C) 2026 Awe Morris
# SPDX-License-Identifier: Zlib
"""Makes the stub headers of apps/keiland/include.

  gen-include.py            write the stubs (and remove the stubs of headers that are gone)
  gen-include.py --check    write nothing; compare the stubs with the headers

The desktop's public headers (the directories and files below) are in
include/libc/, beside the C library's.  A build for another system (Linux,
FreeBSD, Windows, Android) cannot put include/libc/ on its include path:
it would hide the headers of that system's own C library.  Such a build
puts apps/keiland/include/ on its include path instead.  Every header of
the list has a stub there under the same name, and the stub includes the
real header by a path from its own place.  The include guard is the real
header's.

--check exits 0 if the stubs are exactly the ones this script would write,
1 if one is missing, extra or different (each is named on the standard
output), and 2 if a header of the list is not in include/libc/.  To make a
header of a new directory visible to such a build, add the directory to
DIRECTORIES.
"""

import os
import sys

# The directories of include/libc/ whose headers are public to the desktop's programs (every file under them).
DIRECTORIES = ["browser", "keiland", "truetype", "wayland"]

# The headers of include/libc/ itself that go with them.
FILES = [
    "primary-selection-unstable-v1-client-protocol.h",
    "tablet-unstable-v2-client-protocol.h",
    "wayland-client-core.h",
    "wayland-client.h",
    "wayland-client-protocol.h",
    "wayland-egl-core.h",
    "wayland-egl.h",
    "wayland-util.h",
    "xdg-shell-client-protocol.h",
]

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
REAL = os.path.join(ROOT, "include", "libc")
STUBS = os.path.join(ROOT, "apps", "keiland", "include")


def headers():
    """The names (relative to include/libc/) of the headers that have a stub, in sorted order."""
    names = []
    for name in FILES:
        if not os.path.isfile(os.path.join(REAL, name)):
            print("gen-include: include/libc/%s: no such header" % name, file=sys.stderr)
            sys.exit(2)
        names.append(name)
    for directory in DIRECTORIES:
        top = os.path.join(REAL, directory)
        if not os.path.isdir(top):
            print("gen-include: include/libc/%s: no such directory" % directory, file=sys.stderr)
            sys.exit(2)
        for here, _dirs, files in os.walk(top):
            for name in files:
                if name.endswith("~"):
                    continue
                names.append(os.path.relpath(os.path.join(here, name), REAL))
    return sorted(set(names))


def stub_text(name):
    """The text of the stub of a header: one line that names the real header from the stub's own place."""
    depth = name.count("/") + 3
    path = "../" * depth + "include/libc/" + name
    return '/* The real header is in the C library\'s include directory. */\n#include "%s"\n' % path


def existing():
    """The names (relative to apps/keiland/include/) of the files now there."""
    names = []
    for here, _dirs, files in os.walk(STUBS):
        for name in files:
            names.append(os.path.relpath(os.path.join(here, name), STUBS))
    return sorted(names)


def main():
    check = False
    if len(sys.argv) > 2 or (len(sys.argv) == 2 and sys.argv[1] != "--check"):
        print("usage: gen-include.py [--check]", file=sys.stderr)
        return 2
    if len(sys.argv) == 2:
        check = True
    wanted = headers()
    present = existing()
    bad = 0
    for name in present:
        if name not in wanted:
            print("extra: %s" % name)
            bad += 1
            if not check:
                os.remove(os.path.join(STUBS, name))
    for name in wanted:
        want = stub_text(name)
        path = os.path.join(STUBS, name)
        if os.path.isfile(path):
            with open(path) as handle:
                if handle.read() == want:
                    continue
            print("different: %s" % name)
        else:
            print("missing: %s" % name)
        bad += 1
        if not check:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w") as handle:
                handle.write(want)
    if check:
        print("gen-include: %s" % ("FAIL" if bad else "PASS"))
        return 1 if bad else 0
    print("gen-include: wrote %d stubs" % len(wanted))
    return 0


if __name__ == "__main__":
    sys.exit(main())
