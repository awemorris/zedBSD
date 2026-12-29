#!/bin/sh
# Builds and runs tests/calendar-accounts-host-test.c: the entry of Calendar's
# menu (userland/desktop/calendar/main.c) that opens the online accounts.  The
# parts of main.c that the test does not reach are left out by the linker.
#
#   sh tests/calendar-accounts-host-test.sh [WORKDIR]
#
# The last line is `calendar-accounts: PASS` or `calendar-accounts: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
WORK=${1:-$ROOT/build/tmp/calendar-accounts}
CC=${CC:-cc}

mkdir -p "$WORK/inc/keiland" || exit 2
cp "$ROOT"/include/libc/keiland/keiland*.h "$WORK/inc/keiland/" || exit 2
$CC -std=c11 -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -ffunction-sections -fdata-sections -Wl,--gc-sections \
	-I"$WORK/inc" -I"$ROOT" -I"$ROOT/userland/desktop/calendar" \
	"$ROOT/tests/calendar-accounts-host-test.c" -o "$WORK/calendar-accounts-host-test" || exit 2
exec timeout 60 "$WORK/calendar-accounts-host-test"
