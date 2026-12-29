#!/bin/sh
# Builds and runs tests/calendar-alarm-host-test.c against Calendar's alarms
# (userland/desktop/calendar/core/alarm.c) and the core it reads events with,
# under AddressSanitizer and UndefinedBehaviorSanitizer on folders of its own.
#
#   sh tests/calendar-alarm-host-test.sh [WORKDIR]
#
# The last line is `calendar-alarm: PASS` or `calendar-alarm: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/calendar-alarm}
CC=${CC:-cc}
CORE=$ROOT/userland/desktop/calendar/core

mkdir -p "$WORK" || exit 2
$CC -std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-I"$ROOT" \
	"$ROOT/tests/calendar-alarm-host-test.c" \
	"$CORE/alarm.c" "$CORE/event.c" "$CORE/event-ics.c" "$CORE/folder.c" "$CORE/ical.c" "$CORE/recur.c" \
	"$CORE/zone.c" "$CORE/zone-data.c" "$CORE/windows-zones.c" \
	-pthread -o "$WORK/calendar-alarm-host-test" || exit 2

folder=$(mktemp -d "$WORK/data.XXXXXX") || exit 2
exec timeout 300 "$WORK/calendar-alarm-host-test" "$folder"
