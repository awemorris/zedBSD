#!/bin/sh
# Builds and runs tests/calendar-account-read-host-test.c against Calendar's
# reading of an account for showing (userland/desktop/calendar/account-read.c).
#
#   sh tests/calendar-account-read-host-test.sh [OUTDIR]
#
# The last line is `calendar-account-read: PASS` or
# `calendar-account-read: FAIL (N)`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendar-account-read}
CC=${CC:-cc}
CALENDAR=$ROOT/userland/desktop/calendar
CORE=$CALENDAR/core
ONLINE=$ROOT/userland/desktop/libonline

mkdir -p "$OUT" || exit 2
export TMPDIR="$OUT"

# include/libc is searched last: only <sha2.h> is found there.
$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/calendar-account-read-host-test.c" \
	"$CALENDAR/account-read.c" \
	"$CORE/change.c" \
	"$CORE/overlay.c" \
	"$CORE/join.c" \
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
	"$ONLINE/pending.c" \
	"$ONLINE/queue.c" \
	"$ONLINE/db.c" \
	"$ONLINE/words.c" \
	"$ONLINE/stall.c" \
	"$ONLINE/detail.c" \
	"$ONLINE/sync-core.c" \
	"$ONLINE/sync.c" \
	"$ONLINE/json.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	-pthread -o "$OUT/calendar-account-read-host-test" || exit 2

RUN=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
exec timeout 600 "$OUT/calendar-account-read-host-test" "$RUN"
