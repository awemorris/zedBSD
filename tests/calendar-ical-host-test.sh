#!/bin/sh
# Builds and runs tests/calendar-ical-host-test.c against Calendar's iCalendar
# core (userland/desktop/calendar/core/ical.c) under AddressSanitizer and
# UndefinedBehaviorSanitizer, including an OOM injection pass.
#
#   sh tests/calendar-ical-host-test.sh [OUTDIR]
#
# The last line is `calendar-ical: PASS` or `calendar-ical: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendar-ical}
CC=${CC:-cc}

mkdir -p "$OUT" || exit 2

$CC -std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$ROOT" \
	"$ROOT/tests/calendar-ical-host-test.c" \
	"$ROOT/userland/desktop/calendar/core/ical.c" \
	-o "$OUT/calendar-ical-host-test" || exit 2

$CC -std=c11 -D_DEFAULT_SOURCE -DTEST_OOM_MODE -g -O1 -Wall -Wextra -Werror \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I"$ROOT" \
	"$ROOT/tests/calendar-ical-host-test.c" \
	-o "$OUT/calendar-ical-oom-test" || exit 2

timeout 60 "$OUT/calendar-ical-oom-test" || exit $?
exec timeout 60 "$OUT/calendar-ical-host-test"
