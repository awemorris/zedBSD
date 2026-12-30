#!/bin/sh
# Builds and runs tests/remote-server-host-test.c: the workers and the keeper of
# a connection of Remote Files against the fake backend of
# tests/remote-backend-fake.c, once with the address and undefined behaviour
# sanitizers and once with the thread sanitizer.
#
#   sh tests/remote-server-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-server of the tree when it is not given.  The last
# line is "remote-server: PASS" or "remote-server: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-server}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}

FLAGS="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -O1 -pthread"
DIR=$ROOT/userland/desktop/remotefiles
SOURCES="$ROOT/tests/remote-server-host-test.c $ROOT/tests/remote-backend-fake.c $DIR/server.c $DIR/work.c $DIR/call.c $DIR/names.c"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" $SOURCES -o "$OUT/remote-server-asan"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=thread -I"$ROOT" $SOURCES -o "$OUT/remote-server-tsan"

failed=0
timeout 300 "$OUT/remote-server-asan" || failed=$((failed + 1))
TSAN_OPTIONS=halt_on_error=1 timeout 300 "$OUT/remote-server-tsan" || failed=$((failed + 1))

if [ "$failed" -ne 0 ]; then
	echo "remote-server: FAIL ($failed)"
	exit 1
fi
echo "remote-server: PASS"
