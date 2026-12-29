#!/bin/sh
# Builds and runs tests/calendar-recur-host-test.c against Calendar's
# recurrence rules (userland/desktop/calendar/core/recur.c).
#
#   sh tests/calendar-recur-host-test.sh [OUTDIR]
#
# The last line is `calendar-recur: PASS` or `calendar-recur: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendar-recur}
CC=${CC:-cc}
CORE=$ROOT/userland/desktop/calendar/core

mkdir -p "$OUT" || exit 2

$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" \
	"$ROOT/tests/calendar-recur-host-test.c" \
	"$CORE/recur.c" \
	"$CORE/zone.c" \
	"$CORE/zone-data.c" \
	"$CORE/windows-zones.c" \
	-pthread -o "$OUT/calendar-recur-host-test" || exit 2

exec timeout 300 "$OUT/calendar-recur-host-test"
