#!/bin/sh
# Builds and runs tests/calendar-change-host-test.c against Calendar's changes
# made from the user's operations (core/change.c).
#
#   sh tests/calendar-change-host-test.sh [OUTDIR]
#
# The last line is `calendar-change: PASS` or `calendar-change: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendar-change}
CC=${CC:-cc}
CORE=$ROOT/userland/desktop/calendar/core
ONLINE=$ROOT/userland/desktop/libonline

mkdir -p "$OUT" || exit 2
export TMPDIR="$OUT"

# include/libc is searched last: only <sha2.h> is found there.
$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/calendar-change-host-test.c" \
	"$CORE/change.c" \
	"$CORE/compare.c" \
	"$CORE/item-group.c" \
	"$CORE/item.c" \
	"$CORE/record.c" \
	"$CORE/event.c" \
	"$CORE/event-ics.c" \
	"$CORE/ical.c" \
	"$CORE/recur.c" \
	"$CORE/zone.c" \
	"$CORE/zone-data.c" \
	"$CORE/windows-zones.c" \
	"$ONLINE/queue.c" \
	"$ONLINE/db.c" \
	"$ONLINE/words.c" \
	"$ONLINE/stall.c" \
	"$ONLINE/detail.c" \
	"$ONLINE/sync-core.c" \
	"$ONLINE/json.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	-pthread -o "$OUT/calendar-change-host-test" || exit 2

exec timeout 300 "$OUT/calendar-change-host-test"
