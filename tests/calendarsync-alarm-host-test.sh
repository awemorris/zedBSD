#!/bin/sh
# Builds and runs tests/calendarsync-alarm-host-test.c against the alarms
# calendarsync tells (userland/desktop/calendarsync/alarms.c), with the clock
# given by the test.
#
#   sh tests/calendarsync-alarm-host-test.sh [OUTDIR]
#
# The last line is `calendarsync-alarm: PASS` or `calendarsync-alarm: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendarsync-alarm}
CC=${CC:-cc}
CALENDAR=$ROOT/userland/desktop/calendar
CORE=$CALENDAR/core
ONLINE=$ROOT/userland/desktop/libonline
KEILAND=$ROOT/userland/desktop/libkeiland

mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl" || exit 2
export TMPDIR="$OUT"
for header in crypto err x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"

# The daemon's side of the test applies pages with libonline's sync, which
# needs the session and its network parts to link; nothing is sent.
$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -I"$ROOT" -I"$ROOT/apps/keiland/include" \
	-c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix.o" || exit 2
$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -g -O1 -Wall -Wextra -Werror -I"$ROOT" -I"$ROOT/apps/keiland/include" \
	-c "$KEILAND/online-account/connection.c" -o "$OUT/connection.o" || exit 2

# include/libc is searched last: only <sha2.h> is found there.
$CC -std=c11 -D_DEFAULT_SOURCE -g -O1 -Wall -Wextra -Werror -DCS_ALARMS_TEST_CLOCK \
	-I"$ROOT" -I"$ROOT/apps/keiland/include" -I"$OUT/shim" -idirafter "$ROOT/include/libc" \
	"$ROOT/tests/calendarsync-alarm-host-test.c" \
	"$ROOT/userland/desktop/calendarsync/alarms.c" \
	"$CALENDAR/account-read.c" "$CALENDAR/choices.c" \
	"$CORE/alarm.c" "$CORE/change.c" "$CORE/overlay.c" "$CORE/join.c" "$CORE/compare.c" \
	"$CORE/item-group.c" "$CORE/item.c" "$CORE/record.c" "$CORE/event.c" "$CORE/event-ics.c" \
	"$CORE/folder.c" "$CORE/ical.c" "$CORE/recur.c" "$CORE/zone.c" "$CORE/zone-data.c" "$CORE/windows-zones.c" \
	"$ONLINE/pending.c" "$ONLINE/queue.c" "$ONLINE/db.c" "$ONLINE/words.c" "$ONLINE/stall.c" \
	"$ONLINE/detail.c" "$ONLINE/sync-core.c" "$ONLINE/sync.c" "$ONLINE/queue-run.c" "$ONLINE/tls.c" \
	"$ONLINE/http.c" "$ONLINE/accounts.c" "$ONLINE/session.c" "$ONLINE/json.c" \
	"$ROOT/userland/desktop/mediastorage/json.c" \
	"$KEILAND/online-account/online-account.c" "$OUT/connection.o" \
	"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
	"$ROOT/userland/desktop/accountd/protocol.c" "$OUT/platform-posix.o" \
	"$ROOT/src/libc/openbsd-sha2.c" \
	-pthread -o "$OUT/calendarsync-alarm-host-test" -lssl -lcrypto || exit 2

RUN=$(mktemp -d "$OUT/run.XXXXXX") || exit 2
exec timeout 300 "$OUT/calendarsync-alarm-host-test" "$RUN"
