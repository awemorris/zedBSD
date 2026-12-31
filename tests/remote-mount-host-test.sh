#!/bin/sh
# Builds and runs tests/remote-mount-host-test.c: the mount of Remote Files
# against the fake backend of tests/remote-backend-fake.c and the fake kernel of
# tests/cloud-kernel-fake.c, once with the address and undefined behaviour
# sanitizers and once with the thread sanitizer, then one list of 300,000 names
# without a sanitizer, whose time and memory are printed.
#
#   sh tests/remote-mount-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-mount of the tree when it is not given.  The last
# line is "remote-mount: PASS" or "remote-mount: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-mount}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}

mkdir -p "$OUT/shim/uapi"
printf '#include <sys/ioctl.h>\n' > "$OUT/shim/uapi/ioctl.h"
printf '#include "%s/include/uapi/userfs.h"\n' "$ROOT" > "$OUT/shim/uapi/userfs.h"

FLAGS="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -O1 -pthread -I$ROOT -I$OUT/shim -Wl,--wrap=userfs_session_open,--wrap=userfs_session_close"
DIR=$ROOT/userland/desktop/remotefiles
SOURCES="$ROOT/tests/remote-mount-host-test.c $ROOT/tests/remote-backend-fake.c $ROOT/tests/cloud-kernel-fake.c
	$DIR/mount.c $DIR/content.c $DIR/folder.c $DIR/server.c $DIR/work.c $DIR/node.c $DIR/cache.c $DIR/cache-map.c
	$DIR/units.c $DIR/call.c $DIR/names.c $DIR/edit.c $DIR/change.c $DIR/change-send.c $DIR/change-file.c $DIR/change-units.c $DIR/change-reconcile.c $DIR/edit-hash.c
	$ROOT/userland/base/libcrypto/cryc-sha2.c $ROOT/userland/base/libcrypto/cryc-util.c"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all $SOURCES -o "$OUT/remote-mount-asan"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=thread $SOURCES -o "$OUT/remote-mount-tsan"

# shellcheck disable=SC2086
"$CC" $FLAGS -O2 $SOURCES -o "$OUT/remote-mount-plain"

failed=0
timeout 300 "$OUT/remote-mount-asan" "$OUT" || failed=$((failed + 1))
TSAN_OPTIONS=halt_on_error=1 timeout 300 "$OUT/remote-mount-tsan" "$OUT" || failed=$((failed + 1))
timeout 300 "$OUT/remote-mount-plain" "$OUT" --big || failed=$((failed + 1))

if [ "$failed" -ne 0 ]; then
	echo "remote-mount: FAIL ($failed)"
	exit 1
fi
echo "remote-mount: PASS"
