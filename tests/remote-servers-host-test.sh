#!/bin/sh
# Builds and runs tests/remote-servers-host-test.c: the list of servers of
# Remote Files and the words between the parent and a child, once with the
# address and undefined behaviour sanitizers and once with the thread
# sanitizer.
#
#   sh tests/remote-servers-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-servers of the tree when it is not given.  The
# last line is "remote-servers: PASS" or "remote-servers: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-servers}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}

FLAGS="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -O1"
DIR=$ROOT/userland/desktop/remotefiles
# The test includes wire.c, to look at its buffers.
SOURCES="$ROOT/tests/remote-servers-host-test.c $DIR/servers.c $DIR/names.c"
SOURCES="$SOURCES $ROOT/userland/desktop/libonline/json.c $ROOT/userland/desktop/mediastorage/json.c"
INCLUDES="-I$ROOT -I$ROOT/apps/keiland/include"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all $INCLUDES $SOURCES -o "$OUT/remote-servers-asan"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=thread $INCLUDES $SOURCES -o "$OUT/remote-servers-tsan"

failed=0
for kind in asan tsan; do
	mkdir -p "$OUT/$kind"
	RUN=$(mktemp -d "$OUT/$kind/r.XXXXXX")
	if ! TSAN_OPTIONS=halt_on_error=1 timeout 300 "$OUT/remote-servers-$kind" "$RUN"; then
		failed=$((failed + 1))
	fi
done

if [ "$failed" -ne 0 ]; then
	echo "remote-servers: FAIL ($failed)"
	exit 1
fi
echo "remote-servers: PASS"
