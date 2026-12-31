#!/bin/sh
# Builds and runs tests/calendar-choices-host-test.c against what the user
# chose for the calendars (userland/desktop/calendar/choices.c).
#
#   sh tests/calendar-choices-host-test.sh [OUTDIR]
#
# The last line is `calendar-choices: PASS` or `calendar-choices: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendar-choices}
CC=${CC:-cc}

mkdir -p "$OUT" || exit 2

$CC -std=c11 -D_DEFAULT_SOURCE -g -O2 -Wall -Wextra -Werror \
	-I"$ROOT" \
	"$ROOT/tests/calendar-choices-host-test.c" \
	"$ROOT/userland/desktop/calendar/choices.c" \
	"$ROOT/userland/desktop/libonline/json.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	-o "$OUT/calendar-choices-host-test" || exit 2

RUN=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
exec timeout 300 "$OUT/calendar-choices-host-test" "$RUN"
