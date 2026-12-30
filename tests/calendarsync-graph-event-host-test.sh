#!/bin/sh
# Builds and runs tests/calendarsync-graph-event-host-test.c against the reader
# of Microsoft Graph's events and calendars (calendarsync/graph-event.c).
#
#   sh tests/calendarsync-graph-event-host-test.sh [OUTDIR]
#
# The last line is `calendarsync-graph-event: PASS` or
# `calendarsync-graph-event: FAIL (N)`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendarsync-graph-event}
CC=${CC:-cc}
CORE=$ROOT/userland/desktop/calendar/core
ONLINE=$ROOT/userland/desktop/libonline

mkdir -p "$OUT" || exit 2

# include/libc is searched last: only <sha2.h> is found there.
$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/calendarsync-graph-event-host-test.c" \
	"$ROOT/userland/desktop/calendarsync/graph-event.c" \
	"$ROOT/userland/desktop/calendarsync/graph-rule.c" \
	"$ROOT/userland/desktop/calendarsync/notes.c" \
	"$CORE/item.c" \
	"$CORE/item-group.c" \
	"$CORE/record.c" \
	"$CORE/event.c" \
	"$CORE/event-ics.c" \
	"$CORE/ical.c" \
	"$CORE/recur.c" \
	"$CORE/zone.c" \
	"$CORE/zone-data.c" \
	"$CORE/windows-zones.c" \
	"$ONLINE/db.c" \
	"$ONLINE/json.c" \
	"$ONLINE/sync-core.c" \
	"$ONLINE/queue.c" \
	"$ONLINE/words.c" \
	"$ONLINE/pending.c" \
	"$ONLINE/detail.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	-pthread -o "$OUT/calendarsync-graph-event-host-test" || exit 2

exec timeout 300 "$OUT/calendarsync-graph-event-host-test"
