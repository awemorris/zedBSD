#!/bin/sh
# Builds and runs tests/calendarsync-notes-host-test.c against the words of an
# event's HTML body (calendarsync/notes.c).
#
#   sh tests/calendarsync-notes-host-test.sh [OUTDIR]
#
# The last line is `calendarsync-notes: PASS` or `calendarsync-notes: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendarsync-notes}
CC=${CC:-cc}

mkdir -p "$OUT" || exit 2

$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" \
	"$ROOT/tests/calendarsync-notes-host-test.c" \
	"$ROOT/userland/desktop/calendarsync/notes.c" \
	-o "$OUT/calendarsync-notes-host-test" || exit 2

exec timeout 300 "$OUT/calendarsync-notes-host-test"
