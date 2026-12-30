#!/bin/sh
# Builds and runs tests/remote-cache-host-test.c: the units and the copies on
# the disk of Remote Files, once with the address and undefined behaviour
# sanitizers and once with the thread sanitizer, then times the opening of
# 20,000 copies without them.
#
#   sh tests/remote-cache-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-cache of the tree when it is not given; it should
# be on a disk, not on tmpfs.  The last line is "remote-cache: PASS" or
# "remote-cache: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-cache}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}

FLAGS="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -O1 -pthread -Wl,--wrap=statvfs"
DIR=$ROOT/userland/desktop/remotefiles
SOURCES="$ROOT/tests/remote-cache-host-test.c $DIR/cache.c $DIR/cache-map.c $DIR/units.c"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" $SOURCES -o "$OUT/remote-cache-asan"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=thread -I"$ROOT" $SOURCES -o "$OUT/remote-cache-tsan"

# shellcheck disable=SC2086
"$CC" $FLAGS -I"$ROOT" $SOURCES -o "$OUT/remote-cache-plain"

failed=0
timeout 300 "$OUT/remote-cache-asan" "$OUT" || failed=$((failed + 1))
TSAN_OPTIONS=halt_on_error=1 timeout 300 "$OUT/remote-cache-tsan" "$OUT" || failed=$((failed + 1))
timeout 300 "$OUT/remote-cache-plain" "$OUT" many || failed=$((failed + 1))

if [ "$failed" -ne 0 ]; then
	echo "remote-cache: FAIL ($failed)"
	exit 1
fi
echo "remote-cache: PASS"
