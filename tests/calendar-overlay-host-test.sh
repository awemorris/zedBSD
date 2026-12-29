#!/bin/sh
# Builds and runs tests/calendar-overlay-host-test.c against the waiting
# changes Calendar lays over events (core/overlay.c).
#
#   sh tests/calendar-overlay-host-test.sh [OUTDIR]
#
# The last line is `calendar-overlay: PASS` or `calendar-overlay: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendar-overlay}
CC=${CC:-cc}
CORE=$ROOT/userland/desktop/calendar/core
ONLINE=$ROOT/userland/desktop/libonline

mkdir -p "$OUT" || exit 2
export TMPDIR="$OUT"

# include/libc is searched last: only <sha2.h> is found there.
$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/calendar-overlay-host-test.c" \
	"$CORE/change.c" \
	"$CORE/overlay.c" \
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
	-pthread -o "$OUT/calendar-overlay-host-test" || exit 2

exec timeout 300 "$OUT/calendar-overlay-host-test"
