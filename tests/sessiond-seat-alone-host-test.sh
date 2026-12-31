#!/bin/sh
# Builds and runs, from the top of the tree, the host test of which
# compositor's input devices sessiond makes its only open:
# tests/sessiond-seat-alone-host-test.c with sessiond's real seat.c.
#
#   sh tests/sessiond-seat-alone-host-test.sh [BUILD_DIR]
#
# SEAT_ALONE_SESSIOND_DIR names another copy of userland/desktop/sessiond.
# Last line: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 1
top=$(pwd)
out=${1:-build/tmp/sessiond-seat-alone}
sessiond=${SEAT_ALONE_SESSIOND_DIR:-userland/desktop/sessiond}

mkdir -p "$out/include" || exit 1
out=$(cd "$out" && pwd) || exit 1
[ -e "$out/include/uapi" ] || ln -s "$top/include/uapi" "$out/include/uapi" || exit 1
TMPDIR=$out
export TMPDIR

CC=${CC:-cc}
$CC -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -I. -I"$out/include" -I"$sessiond" \
	-DSEAT_ALONE_SEAT_C="\"$sessiond/seat.c\"" tests/sessiond-seat-alone-host-test.c -o "$out/test" ||
	{ echo "FAIL (build)"; exit 1; }
if ! timeout 30 "$out/test"; then
	echo "FAIL"
	exit 1
fi
echo "PASS"
