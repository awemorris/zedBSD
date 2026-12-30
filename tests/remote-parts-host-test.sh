#!/bin/sh
# Builds and runs tests/remote-parts-host-test.c against the parts of
# userland/desktop/remotefiles that need no server: call.c, names.c, target.c
# and node.c.  It builds them once with the address and undefined behaviour
# sanitizers and runs every test, and once without and measures the node tree
# with 250,000 nodes.
#
#   sh tests/remote-parts-host-test.sh [OUTDIR]
#
# OUTDIR is build/tmp/remote-parts of the tree when it is not given.  The last
# line is "remote-parts: PASS" or "remote-parts: FAIL (number)".
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -eu

ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUTDIR=${1:-$ROOT/build/tmp/remote-parts}
mkdir -p "$OUTDIR"
OUT=$(cd "$OUTDIR" && pwd -P)
TMPDIR=$OUT
export TMPDIR
CC=${CC:-cc}

FLAGS="-std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -g -O1"
SANITIZE="-fsanitize=address,undefined -fno-sanitize-recover=all"
DIR=$ROOT/userland/desktop/remotefiles
SOURCES="$ROOT/tests/remote-parts-host-test.c $DIR/call.c $DIR/names.c $DIR/target.c $DIR/node.c"

# shellcheck disable=SC2086
"$CC" $FLAGS $SANITIZE -I"$ROOT" $SOURCES -o "$OUT/remote-parts-host-test"

# shellcheck disable=SC2086
"$CC" -std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Werror -O2 -I"$ROOT" $SOURCES -o "$OUT/remote-parts-time-test"

# shellcheck disable=SC2086

failed=0
timeout 300 "$OUT/remote-parts-host-test" || failed=$((failed + 1))
timeout 120 "$OUT/remote-parts-time-test" time || failed=$((failed + 1))

if [ "$failed" -ne 0 ]; then
	echo "remote-parts: FAIL ($failed)"
	exit 1
fi
echo "remote-parts: PASS"
