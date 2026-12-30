#!/bin/sh
# Builds and runs tests/calendar-copy-host-test.c against Calendar's copies
# (core/copy.c) and the events they are made from.
#
#   sh tests/calendar-copy-host-test.sh [OUTDIR]
#
# The last line is `calendar-copy: PASS` or `calendar-copy: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendar-copy}
CC=${CC:-cc}
CORE=$ROOT/userland/desktop/calendar/core

mkdir -p "$OUT" || exit 2

# CE_COPY_TEST_READ lets the test give back other bytes than were written.
$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-DCE_COPY_TEST_READ=test_copy_read \
	-I"$ROOT" \
	"$ROOT/tests/calendar-copy-host-test.c" \
	"$CORE/copy.c" \
	"$CORE/event.c" \
	"$CORE/event-ics.c" \
	"$CORE/ical.c" \
	"$CORE/recur.c" \
	"$CORE/zone.c" \
	"$CORE/zone-data.c" \
	"$CORE/windows-zones.c" \
	-pthread -o "$OUT/calendar-copy-host-test" || exit 2

exec timeout 300 "$OUT/calendar-copy-host-test" "$OUT"
