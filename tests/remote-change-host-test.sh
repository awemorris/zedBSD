#!/bin/sh
# Builds and runs tests/remote-change-host-test.c: the sending of changed files
# of Remote Files (userland/desktop/remotefiles/change.c) with the cache, the
# edits and the connection's keeper over the fake backend, once with the
# address and undefined behaviour sanitizers and once with the thread
# sanitizer, which leaves out the file of 1 GiB.
#
#   sh tests/remote-change-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-change of the tree when it is not given; it should
# be on a disk, not on tmpfs.  The last line is "remote-change: PASS" or
# "remote-change: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-change}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}

DIR=$ROOT/userland/desktop/remotefiles
CRYPTO=$ROOT/userland/base/libcrypto
BASE="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -pthread"
FLAGS="$BASE -O1"
SOURCES="$ROOT/tests/remote-change-host-test.c $ROOT/tests/remote-backend-fake.c $ROOT/tests/remote-disk-fake.c $DIR/change.c $DIR/change-send.c $DIR/change-file.c $DIR/change-units.c $DIR/change-reconcile.c $DIR/edit-hash.c $DIR/edit.c
	$DIR/cache.c $DIR/cache-map.c $DIR/units.c $DIR/names.c $DIR/server.c $DIR/call.c"

# The hashes of a file of 1 GiB are computed without a sanitizer's checks.
# shellcheck disable=SC2086
"$CC" $BASE -O2 -I"$ROOT" -c "$CRYPTO/cryc-sha2.c" -o "$OUT/cryc-sha2.o"
# shellcheck disable=SC2086
"$CC" $BASE -O2 -I"$ROOT" -c "$CRYPTO/cryc-util.c" -o "$OUT/cryc-util.o"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" $SOURCES "$OUT/cryc-sha2.o" "$OUT/cryc-util.o" -Wl,--wrap=open,--wrap=close,--wrap=fsync,--wrap=pread,--wrap=unlink -o "$OUT/remote-change-asan"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=thread -I"$ROOT" $SOURCES "$OUT/cryc-sha2.o" "$OUT/cryc-util.o" -Wl,--wrap=open,--wrap=close,--wrap=fsync,--wrap=pread,--wrap=unlink -o "$OUT/remote-change-tsan"

failed=0
RUN=$(mktemp -d "$OUT/run-asan.XXXXXX")
timeout 3600 "$OUT/remote-change-asan" "$RUN" || failed=$((failed + 1))
RUN=$(mktemp -d "$OUT/run-tsan.XXXXXX")
TSAN_OPTIONS=halt_on_error=1 timeout 3600 "$OUT/remote-change-tsan" "$RUN" --small || failed=$((failed + 1))

if [ "$failed" -ne 0 ]; then
	echo "remote-change: FAIL ($failed)"
	exit 1
fi
echo "remote-change: PASS"
