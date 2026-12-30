#!/bin/sh
# Builds tests/calendar-meeting-host-test.c over Calendar's people of a
# meeting (meeting.c) and the core.  It checks the host, the counts of the
# others' answers, their order, rooms, people without a name and a long list.
#
#   sh tests/calendar-meeting-host-test.sh [WORKDIR]
#
# The last line is `calendar-meeting: PASS` or a failure; exits 2 if it
# cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/calendar-meeting}
CC=${CC:-cc}

mkdir -p "$WORK/inc/truetype" "$WORK/inc/keiland" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$WORK/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$WORK/inc/keiland/" || exit 2

C=$ROOT/userland/desktop/calendar
$CC -std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror \
	-I"$WORK/inc" -I"$ROOT" -I"$C" -I"$ROOT/userland/desktop/libkeiland/ui" \
	"$ROOT/tests/calendar-meeting-host-test.c" "$C/meeting.c" \
	"$C/core/event.c" "$C/core/event-ics.c" "$C/core/folder.c" "$C/core/alarm.c" "$C/core/ical.c" "$C/core/recur.c" \
	"$C/core/zone.c" "$C/core/zone-data.c" "$C/core/windows-zones.c" -pthread -o "$WORK/calendar-meeting-host-test" || exit 2

exec "$WORK/calendar-meeting-host-test"
