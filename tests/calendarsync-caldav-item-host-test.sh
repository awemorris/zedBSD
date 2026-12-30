#!/bin/sh
# Builds and runs tests/calendarsync-caldav-item-host-test.c against the reader
# of one CalDAV object (calendarsync/caldav-item.c), with the address and
# undefined behaviour sanitizers.
#
#   sh tests/calendarsync-caldav-item-host-test.sh [OUTDIR]
#
# The last line is `calendarsync-caldav-item: PASS` or
# `calendarsync-caldav-item: FAIL (N)`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendarsync-caldav-item}
CC=${CC:-cc}
CORE=$ROOT/userland/desktop/calendar/core

mkdir -p "$OUT" || exit 2

# include/libc is searched last: only <sha2.h> is found there.
$CC -std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$ROOT" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/calendarsync-caldav-item-host-test.c" \
	"$ROOT/userland/desktop/calendarsync/caldav-item.c" \
	"$CORE/compare.c" \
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
	"$ROOT/userland/desktop/libonline/json.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	-pthread -o "$OUT/calendarsync-caldav-item-host-test" || exit 2

exec timeout 600 "$OUT/calendarsync-caldav-item-host-test"
