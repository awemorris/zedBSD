#!/bin/sh
# Builds and runs tests/calendar-event-host-test.c against Calendar's
# events and series (core/event.c, core/event-ics.c).
#
#   sh tests/calendar-event-host-test.sh [OUTDIR]
#
# The last line is `calendar-event: PASS` or `calendar-event: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendar-event}
CC=${CC:-cc}
CORE=$ROOT/userland/desktop/calendar/core

mkdir -p "$OUT" || exit 2

$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" \
	"$ROOT/tests/calendar-event-host-test.c" \
	"$CORE/event.c" \
	"$CORE/event-ics.c" \
	"$CORE/ical.c" \
	"$CORE/recur.c" \
	"$CORE/zone.c" \
	"$CORE/zone-data.c" \
	"$CORE/windows-zones.c" \
	-pthread -o "$OUT/calendar-event-host-test" || exit 2

exec timeout 300 "$OUT/calendar-event-host-test"
