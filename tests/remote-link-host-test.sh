#!/bin/sh
# Builds and runs tests/remote-link-host-test.c: the network thread of Remote
# Files (userland/desktop/remotefiles/link.c) against a small server of the
# test's own on 127.0.0.1, once with the address and undefined behaviour
# sanitizers and once with the thread sanitizer.
#
#   sh tests/remote-link-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-link of the tree when it is not given.  The last
# line is "remote-link: PASS" or "remote-link: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-link}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}

FLAGS="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -O1 -pthread -Wl,--wrap=getaddrinfo"
DIR=$ROOT/userland/desktop/remotefiles
SOURCES="$ROOT/tests/remote-link-host-test.c $DIR/link.c $DIR/call.c"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all -I"$ROOT" $SOURCES -o "$OUT/remote-link-asan"

# shellcheck disable=SC2086
"$CC" $FLAGS -fsanitize=thread -I"$ROOT" $SOURCES -o "$OUT/remote-link-tsan"

failed=0
timeout 300 "$OUT/remote-link-asan" || failed=$((failed + 1))
TSAN_OPTIONS=halt_on_error=1 timeout 300 "$OUT/remote-link-tsan" || failed=$((failed + 1))

if [ "$failed" -ne 0 ]; then
	echo "remote-link: FAIL ($failed)"
	exit 1
fi
echo "remote-link: PASS"
