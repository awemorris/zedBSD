#!/bin/sh
# Builds tests/calendar-store-host-test.c over Calendar's store (store.c and
# date.c) and runs it under AddressSanitizer and UndefinedBehaviorSanitizer
# on a folder of its own.  It checks that the store keeps the files other
# programs put in its folders without losing or doubling an event.
#
#   sh tests/calendar-store-host-test.sh [WORKDIR]
#
# The last line is `calendar-store-host-test: PASS` or a failure; exits 2 if
# it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/calendar-store}
CC=${CC:-cc}

mkdir -p "$WORK/inc/truetype" "$WORK/inc/keiland" || exit 2
cp "$ROOT/include/libc/truetype/truetype.h" "$WORK/inc/truetype/" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$WORK/inc/keiland/" || exit 2

C=$ROOT/userland/desktop/calendar
$CC -std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=undefined \
	-I"$WORK/inc" -I"$ROOT" -I"$ROOT/userland/desktop/libkeiland/ui" \
	"$ROOT/tests/calendar-store-host-test.c" "$C/store.c" "$C/date.c" \
	"$C/core/event.c" "$C/core/event-ics.c" "$C/core/folder.c" "$C/core/ical.c" "$C/core/recur.c" \
	"$C/core/zone.c" "$C/core/zone-data.c" "$C/core/windows-zones.c" "$C/core/copy.c" -pthread -o "$WORK/calendar-store-host-test" || exit 2

folder=$(mktemp -d "$WORK/data.XXXXXX") || exit 2
exec "$WORK/calendar-store-host-test" "$folder"
