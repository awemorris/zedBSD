#!/bin/sh
# Builds and runs tests/remote-write-host-test.c: writing files through Remote
# Files against the fake backend of tests/remote-backend-fake.c and the fake
# kernel of tests/cloud-kernel-fake.c, without a sanitizer with every random
# run, then with the address and undefined behaviour sanitizers and with the
# thread sanitizer with fewer of them.  The daemon's times are divided by 20.
#
#   sh tests/remote-write-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-write of the tree when it is not given.  The copies
# and changes are made in it, so it must be on a disk.  The last line is
# "remote-write: PASS" or "remote-write: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-write}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}

mkdir -p "$OUT/shim/uapi"
printf '#include <sys/ioctl.h>\n' > "$OUT/shim/uapi/ioctl.h"
printf '#include "%s/include/uapi/userfs.h"\n' "$ROOT" > "$OUT/shim/uapi/userfs.h"

DIR=$ROOT/userland/desktop/remotefiles
CRYPTO=$ROOT/userland/base/libcrypto
BASE="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -pthread -I$ROOT"
FLAGS="$BASE -O1 -I$OUT/shim -DRF_TIME_DIV=20 -Wl,--wrap=userfs_session_close,--wrap=rename"
SOURCES="$ROOT/tests/remote-write-host-test.c $ROOT/tests/remote-backend-fake.c $ROOT/tests/cloud-kernel-fake.c
	$DIR/mount.c $DIR/content.c $DIR/folder.c $DIR/server.c $DIR/work.c $DIR/node.c $DIR/cache.c $DIR/cache-map.c
	$DIR/units.c $DIR/call.c $DIR/names.c $DIR/edit.c $DIR/change.c $DIR/change-send.c $DIR/change-file.c $DIR/change-units.c $DIR/change-reconcile.c $DIR/edit-hash.c"

# shellcheck disable=SC2086
"$CC" $BASE -O2 -c "$CRYPTO/cryc-sha2.c" -o "$OUT/cryc-sha2.o"
# shellcheck disable=SC2086
"$CC" $BASE -O2 -c "$CRYPTO/cryc-util.c" -o "$OUT/cryc-util.o"

# shellcheck disable=SC2086
"$CC" $FLAGS -O2 $SOURCES "$OUT/cryc-sha2.o" "$OUT/cryc-util.o" -o "$OUT/remote-write-plain"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all $SOURCES "$OUT/cryc-sha2.o" "$OUT/cryc-util.o" -o "$OUT/remote-write-asan"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=thread $SOURCES "$OUT/cryc-sha2.o" "$OUT/cryc-util.o" -o "$OUT/remote-write-tsan"

failed=0
timeout 3600 "$OUT/remote-write-plain" "$OUT" 2000 || failed=$((failed + 1))
timeout 1200 "$OUT/remote-write-asan" "$OUT" 200 || failed=$((failed + 1))
TSAN_OPTIONS=halt_on_error=1 timeout 1200 "$OUT/remote-write-tsan" "$OUT" 100 || failed=$((failed + 1))

if [ "$failed" -ne 0 ]; then
	echo "remote-write: FAIL ($failed)"
	exit 1
fi
echo "remote-write: PASS"
