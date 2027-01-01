#!/bin/sh
# Host test of sysinst upgrade with a package file: the installed package is
# changed to the file's version, and what install says of another version
# leads there.
#
#   sh tests/sysinst-upgrade-file-host-test.sh [WORKDIR]
#
# Builds sysinst for the host, as the image build does, and runs it on a
# scratch root in WORKDIR (default: a new directory under build/tmp).  The
# last line is `sysinst-upgrade-file: PASS` or a failure.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/sysinst-upgrade-file.XXXXXX")}
CC=${CC:-cc}
mkdir -p "$WORK/include" || exit 2
# The headers of the tree's libraries that the host may not have.
for name in crypto ssl png zlib webp jpeglib.h gif_lib.h; do
	ln -sfn "$ROOT/include/libc/$name" "$WORK/include/$name"
done
$CC -std=gnu99 -g -O1 -Wall -D_GNU_SOURCE -I"$ROOT" -I"$ROOT/userland/base/sysinst" -I"$WORK/include" \
    "$ROOT"/userland/base/sysinst/*.c -o "$WORK/sysinst" || exit 2
/usr/bin/python3 -I "$ROOT/tests/sysinst-upgrade-file-host-test.py" "$WORK/sysinst" "$WORK"
