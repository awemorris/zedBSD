#!/bin/sh
# Host test of the part of unzip that reads an archive through a source, as a
# library does: how many readings an opening takes, placing entries later,
# readings that fail, and the bounds on what is held.
#
#   sh tests/unzip-source-host-test.sh [WORKDIR]
#
# Runs tests/unzip-host-test.sh first for the archives it writes, damaged ones
# included, then builds tests/unzip-source-host-test.c with end.c, directory.c
# and names.c alone under ASan and UBSan in WORKDIR (default: a new directory
# under build/tmp, whose path is printed) and gives it those archives.
# Nothing of WORKDIR is removed.
#
# The last line is "unzip-source: PASS" when every check passed.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
CC=${CC:-cc}
mkdir -p "$ROOT/build/tmp"
WORK=${1:-$(mktemp -d "$ROOT/build/tmp/unzip-source-test.XXXXXX")}
mkdir -p "$WORK/bin"
echo "work directory: $WORK"
TMPDIR=$WORK
export TMPDIR

sh "$ROOT/tests/unzip-host-test.sh" "$WORK/archives" >"$WORK/archives.log" 2>&1 || {
	echo "unzip-host-test.sh FAILED"
	tail -20 "$WORK/archives.log"
	exit 1
}

# The wrapped allocators let the test see the largest piece that is asked for.
$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 -O1 -g -Wall -Wextra -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" -idirafter "$ROOT/include/libc" \
    -Wl,--wrap=malloc -Wl,--wrap=calloc \
    "$ROOT"/tests/unzip-source-host-test.c \
    "$ROOT"/userland/base/unzip/end.c "$ROOT"/userland/base/unzip/directory.c \
    "$ROOT"/userland/base/unzip/names.c "$ROOT"/userland/base/libz/checksum.c \
    -o "$WORK/bin/unzip-source" >"$WORK/build.log" 2>&1 || {
	echo "BUILD FAILED"
	cat "$WORK/build.log"
	exit 1
}

# shellcheck disable=SC2046 # the paths under WORKDIR have no spaces of their own
exec "$WORK/bin/unzip-source" $(find "$WORK/archives" -type f -name '*.zip' | sort)
