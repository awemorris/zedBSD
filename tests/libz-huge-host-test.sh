#!/bin/sh
# Checks libz with lengths beyond 32 bits: uncompress() with a source and an
# output of more than 4 GiB (libz-inflate-huge.c), and compress2() with an
# input of more than 4 GiB and a room given as more than 4 GiB
# (libz-deflate-huge.c).  It takes a few minutes and needs a 64-bit host, so
# libz-host-test.sh does not run it.
#
#   sh tests/libz-huge-host-test.sh [WORKDIR]
#
# WORKDIR defaults to build/tmp/libz-huge and is reused.  The last line is
# `libz-huge-host-test: PASS` or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/libz-huge}
LIB=$ROOT/userland/base/libz
mkdir -p "$WORK/inc" "$WORK/data" || exit 2
WORK=$(cd "$WORK" && pwd)
ln -sfn "$ROOT/include/libc/zlib" "$WORK/inc/zlib" || exit 2
TMPDIR=$WORK
export TMPDIR

SOURCES="$LIB/inflate.c $LIB/inflate-huffman.c $LIB/deflate.c $LIB/checksum.c"
WARNINGS="-std=c99 -Wall -Wextra -Wpedantic -Werror -I$WORK/inc -I$LIB"
failed=0

# run SECONDS COMMAND...: a failure is counted, not fatal.
run() {
	seconds=$1
	shift
	timeout "$seconds" "$@" && return 0
	echo "FAILED: $*"
	failed=1
	return 1
}

for name in inflate-huge deflate-huge; do
	echo "== $name"
	# The sources and flag lists are split into words on purpose.
	# shellcheck disable=SC2086
	if run 300 gcc $WARNINGS -O2 "$ROOT/tests/libz-$name.c" $SOURCES -o "$WORK/$name"; then
		run 900 "$WORK/$name" "$WORK/data"
	fi
done

if [ "$failed" -ne 0 ]; then
	echo "libz-huge-host-test: FAIL"
	exit 1
fi
echo "libz-huge-host-test: PASS"
