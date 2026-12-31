#!/bin/sh
# Builds tests/calendar-model-host-test.c over Calendar's model (model.c),
# store and core, and runs it on folders of its own.  It checks the turns of
# each day of repeating and long events, the hidden calendar, the cap on
# turns and the files another program changes.
#
#   sh tests/calendar-model-host-test.sh [WORKDIR] [time]
#
# The last line is `calendar-model-host-test: PASS` or a failure; exits 2 if
# it cannot build.  With `time` it only reports how long 5,000 files take.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/calendar-model}
CC=${CC:-cc}

mkdir -p "$WORK/inc/truetype" "$WORK/inc/keiland" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$WORK/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$WORK/inc/keiland/" || exit 2

C=$ROOT/userland/desktop/calendar
$CC -std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror \
	-I"$WORK/inc" -I"$ROOT" -I"$C" -I"$ROOT/userland/desktop/libkeiland/ui" \
	"$ROOT/tests/calendar-model-host-test.c" "$C/model.c" "$C/store.c" "$C/date.c" \
	"$C/core/event.c" "$C/core/event-ics.c" "$C/core/folder.c" "$C/core/copy.c" "$C/core/alarm.c" "$C/core/ical.c" "$C/core/recur.c" \
	"$C/core/zone.c" "$C/core/zone-data.c" "$C/core/windows-zones.c" -pthread -o "$WORK/calendar-model-host-test" || exit 2

folder=$(mktemp -d "$WORK/data.XXXXXX") || exit 2
if [ $# -ge 2 ]; then
	exec "$WORK/calendar-model-host-test" "$folder" "$2"
fi
exec "$WORK/calendar-model-host-test" "$folder"
