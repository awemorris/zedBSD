#!/bin/sh
# Builds and runs tests/remote-child-host-test.c: a child of Remote Files
# (userland/desktop/remotefiles/child.c) as its parent sees it, over the wire and
# through the children (children.c), with the fake backend of
# tests/remote-backend-fake.c, the fake kernel of tests/cloud-kernel-fake.c and a
# secret store of files.  Once with the address and undefined behaviour
# sanitizers and once with the thread sanitizer.  The waits of the children and
# their parent are a fiftieth of the real ones.
#
#   sh tests/remote-child-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-child of the tree when it is not given.  The last
# line is "remote-child: PASS" or "remote-child: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-child}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}

mkdir -p "$OUT/shim/uapi"
printf '#include <sys/ioctl.h>\n' > "$OUT/shim/uapi/ioctl.h"
printf '#include "%s/include/uapi/userfs.h"\n' "$ROOT" > "$OUT/shim/uapi/userfs.h"

FLAGS="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -O1 -DRF_TIME_DIV=50LL -DRF_KILL_MS=5000LL -pthread"
FLAGS="$FLAGS -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim -Wl,--wrap=rf_mount_busy,--wrap=userfs_session_open,--wrap=userfs_session_close"
DIR=$ROOT/userland/desktop/remotefiles
SOURCES="$ROOT/tests/remote-child-host-test.c $ROOT/tests/remote-backend-fake.c $ROOT/tests/cloud-kernel-fake.c
	$DIR/child.c $DIR/children.c $DIR/servers.c $DIR/wire.c $DIR/names.c $DIR/target.c $DIR/mount.c $DIR/folder.c
	$DIR/server.c $DIR/work.c $DIR/node.c $DIR/call.c $DIR/content.c $DIR/cache.c $DIR/cache-map.c $DIR/units.c
	$DIR/edit.c $DIR/change.c $DIR/change-send.c $DIR/change-file.c $DIR/change-units.c $DIR/change-reconcile.c $DIR/edit-hash.c
	$ROOT/userland/base/libcrypto/cryc-sha2.c $ROOT/userland/base/libcrypto/cryc-util.c
	$ROOT/userland/desktop/libonline/json.c $ROOT/userland/desktop/mediastorage/json.c"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all $SOURCES -o "$OUT/remote-child-asan"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=thread $SOURCES -o "$OUT/remote-child-tsan"

mkdir -p "$ROOT/build/tmp"
failed=0
for kind in asan tsan; do
	RUN=$(mktemp -d "$ROOT/build/tmp/c.XXX")
	if ! TSAN_OPTIONS=halt_on_error=1 timeout 300 "$OUT/remote-child-$kind" "$RUN"; then
		failed=$((failed + 1))
	fi
done

if [ "$failed" -ne 0 ]; then
	echo "remote-child: FAIL ($failed)"
	exit 1
fi
echo "remote-child: PASS"
