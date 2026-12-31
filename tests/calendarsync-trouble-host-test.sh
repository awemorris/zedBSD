#!/bin/sh
# Builds and runs tests/calendarsync-trouble-host-test.c against what
# calendarsync says when the synchronization does not work
# (userland/desktop/calendarsync/trouble.c), with the clock given by the test.
#
#   sh tests/calendarsync-trouble-host-test.sh [OUTDIR]
#
# The last line is `calendarsync-trouble: PASS` or
# `calendarsync-trouble: FAIL (N)`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendarsync-trouble}
CC=${CC:-cc}

mkdir -p "$OUT" || exit 2
export TMPDIR="$OUT"

# include/libc is searched last: only <sha2.h> is found there.
$CC -std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror \
	-I"$ROOT" -I"$ROOT/apps/keiland/include" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/calendarsync-trouble-host-test.c" \
	"$ROOT/userland/desktop/calendarsync/trouble.c" \
	"$ROOT/userland/desktop/libonline/json.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	-o "$OUT/calendarsync-trouble-host-test" || exit 2

RUN=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
TZ=UTC exec timeout 60 "$OUT/calendarsync-trouble-host-test" "$RUN"
