#!/bin/sh
# Host test of unzip: what it lists, tests and extracts, and above all that it
# never writes outside the destination and never replaces a file unasked.
#
#   sh tests/unzip-host-test.sh [WORKDIR]
#
# Builds unzip for the host from this tree (with the tree's libz) under ASan
# and UBSan in WORKDIR (default: a new directory under build/tmp, whose path
# is printed), then runs tests/unzip-host-archives.py, which writes the
# archives and checks the results.  Nothing of WORKDIR is removed.
#
# Prints PASS or FAIL per check and exits 1 if one failed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/unzip-test.XXXXXX")}
mkdir -p "$WORK/bin"
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR

# include/libc comes after the host's headers: only zlib/zlib.h is taken from it.
$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" -idirafter "$ROOT/include/libc" \
    "$ROOT"/userland/base/unzip/*.c \
    "$ROOT"/userland/base/libz/inflate.c "$ROOT"/userland/base/libz/inflate-huffman.c \
    "$ROOT"/userland/base/libz/deflate.c "$ROOT"/userland/base/libz/checksum.c \
    -o "$WORK/bin/unzip" >"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}

exec /usr/bin/python3 -I "$ROOT/tests/unzip-host-archives.py" "$WORK/bin/unzip" "$WORK"
