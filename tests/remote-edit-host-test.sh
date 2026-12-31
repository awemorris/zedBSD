#!/bin/sh
# Builds and runs tests/remote-edit-host-test.c: the unsent changes on the disk
# of Remote Files (userland/desktop/remotefiles/edit.c) with the cache, once
# with the address and undefined behaviour sanitizers and once with the thread
# sanitizer.
#
#   sh tests/remote-edit-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-edit of the tree when it is not given; it should
# be on a disk, not on tmpfs.  The last line is "remote-edit: PASS" or
# "remote-edit: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-edit}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}

DIR=$ROOT/userland/desktop/remotefiles
ONLINE=$ROOT/userland/desktop/libonline
FLAGS="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -O1 -pthread -ffunction-sections -fdata-sections"
INCLUDES="-I$ROOT -I$ROOT/apps/keiland/include"

# The calls the test stops or fails are wrapped.  requests.c is linked only for
# the parent's count of what was not sent; --gc-sections leaves the rest of it
# and its needs out.
WRAP=-Wl,--wrap=open,--wrap=write,--wrap=fsync,--wrap=rename,--wrap=unlink,--wrap=ftruncate,--gc-sections
CRYPTO=$ROOT/userland/base/libcrypto
SOURCES="$ROOT/tests/remote-edit-host-test.c $DIR/edit.c $DIR/edit-hash.c $DIR/cache.c $DIR/cache-map.c $DIR/units.c $DIR/names.c $DIR/requests.c
	$CRYPTO/cryc-sha2.c $CRYPTO/cryc-util.c"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all $INCLUDES $SOURCES $WRAP -o "$OUT/remote-edit-asan"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=thread $INCLUDES $SOURCES $WRAP -o "$OUT/remote-edit-tsan"

failed=0
for kind in asan tsan; do
	RUN=$(mktemp -d "$OUT/run-$kind.XXXXXX")
	if ! TSAN_OPTIONS=halt_on_error=1 timeout 600 "$OUT/remote-edit-$kind" "$RUN"; then
		failed=$((failed + 1))
	fi
done

if [ "$failed" -ne 0 ]; then
	echo "remote-edit: FAIL ($failed)"
	exit 1
fi
echo "remote-edit: PASS"
