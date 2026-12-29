#!/bin/sh
# Builds and runs tests/calendar-item-host-test.c against Calendar's items of
# accounts' events (core/item.c).
#
#   sh tests/calendar-item-host-test.sh [OUTDIR]
#
# The last line is `calendar-item: PASS` or `calendar-item: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendar-item}
CC=${CC:-cc}
CORE=$ROOT/userland/desktop/calendar/core

mkdir -p "$OUT" || exit 2

# include/libc is searched last: only <sha2.h> is found there.
$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/calendar-item-host-test.c" \
	"$CORE/item.c" \
	"$CORE/record.c" \
	"$CORE/event.c" \
	"$CORE/event-ics.c" \
	"$CORE/ical.c" \
	"$CORE/recur.c" \
	"$CORE/zone.c" \
	"$CORE/zone-data.c" \
	"$CORE/windows-zones.c" \
	"$ROOT/userland/desktop/libonline/json.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	-pthread -o "$OUT/calendar-item-host-test" || exit 2

exec timeout 300 "$OUT/calendar-item-host-test"
