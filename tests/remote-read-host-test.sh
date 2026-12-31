#!/bin/sh
# Builds and runs tests/remote-read-host-test.c: reading files through Remote
# Files against the fake backend of tests/remote-backend-fake.c and the fake
# kernel of tests/cloud-kernel-fake.c, once with the address and undefined
# behaviour sanitizers and once with the thread sanitizer, then without one.
# A long file over a slow server is timed with the read-ahead and without it.
#
#   sh tests/remote-read-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-read of the tree when it is not given.  The copies
# are made in it, so it must be on a disk.  The last line is "remote-read: PASS"
# or "remote-read: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-read}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}

mkdir -p "$OUT/shim/uapi"
printf '#include <sys/ioctl.h>\n' > "$OUT/shim/uapi/ioctl.h"
printf '#include "%s/include/uapi/userfs.h"\n' "$ROOT" > "$OUT/shim/uapi/userfs.h"

FLAGS="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -O1 -pthread -I$ROOT -I$OUT/shim -Wl,--wrap=userfs_session_close,--wrap=statvfs"
DIR=$ROOT/userland/desktop/remotefiles
SOURCES="$ROOT/tests/remote-read-host-test.c $ROOT/tests/remote-backend-fake.c $ROOT/tests/cloud-kernel-fake.c
	$DIR/mount.c $DIR/content.c $DIR/folder.c $DIR/server.c $DIR/work.c $DIR/node.c $DIR/cache.c $DIR/cache-map.c
	$DIR/units.c $DIR/call.c $DIR/names.c $DIR/edit.c $DIR/change.c $DIR/change-send.c $DIR/change-file.c $DIR/change-units.c $DIR/change-reconcile.c $DIR/edit-hash.c
	$ROOT/userland/base/libcrypto/cryc-sha2.c $ROOT/userland/base/libcrypto/cryc-util.c"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all $SOURCES -o "$OUT/remote-read-asan"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=thread $SOURCES -o "$OUT/remote-read-tsan"

# shellcheck disable=SC2086
"$CC" $FLAGS -O2 $SOURCES -o "$OUT/remote-read-plain"

# shellcheck disable=SC2086
"$CC" $FLAGS -O2 -DRF_CONTENTS_AHEAD_MOST=0 $SOURCES -o "$OUT/remote-read-noahead"

failed=0
timeout 600 "$OUT/remote-read-asan" "$OUT" || failed=$((failed + 1))
TSAN_OPTIONS=halt_on_error=1 timeout 600 "$OUT/remote-read-tsan" "$OUT" || failed=$((failed + 1))
timeout 600 "$OUT/remote-read-plain" "$OUT" || failed=$((failed + 1))

# The read-ahead must make the long file over a slow server faster.
with=$(timeout 600 "$OUT/remote-read-plain" "$OUT" --speed) || failed=$((failed + 1))
without=$(timeout 600 "$OUT/remote-read-noahead" "$OUT" --speed) || failed=$((failed + 1))
echo "with read-ahead: $with"
echo "without read-ahead: $without"
fast=$(printf '%s\n' "$with" | sed -n 's/^speed: \([0-9]*\) KiB\/s$/\1/p')
slow=$(printf '%s\n' "$without" | sed -n 's/^speed: \([0-9]*\) KiB\/s$/\1/p')
if [ -z "$fast" ] || [ -z "$slow" ] || [ "$fast" -le "$slow" ]; then
	echo "remote-read: the read-ahead is not faster"
	failed=$((failed + 1))
fi

if [ "$failed" -ne 0 ]; then
	echo "remote-read: FAIL ($failed)"
	exit 1
fi
echo "remote-read: PASS"
