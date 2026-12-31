#!/bin/sh
# Builds and runs tests/calendar-copy-all-host-test.c against Calendar's copy
# of a whole calendar (userland/desktop/calendar/copy-all.c), with the parts
# of a copy of feed.c.
#
#   sh tests/calendar-copy-all-host-test.sh [OUTDIR]
#
# The last line is `calendar-copy-all: PASS` or `calendar-copy-all: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendar-copy-all}
CC=${CC:-cc}
CALENDAR=$ROOT/userland/desktop/calendar
CORE=$CALENDAR/core
ONLINE=$ROOT/userland/desktop/libonline

mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl" "$OUT/inc/truetype" "$ROOT/build/tmp" || exit 2
export TMPDIR="$OUT"
cp "$ROOT/include/libc/truetype/truetype.h" "$OUT/inc/truetype/" || exit 2
for header in crypto err x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"
KEILAND=$ROOT/userland/desktop/libkeiland

# The daemon's side of the test applies pages with libonline's sync, which
# needs the session and its network parts to link; nothing is sent.
$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -g -O2 -Wall -Wextra -Werror -I"$ROOT" -I"$ROOT/apps/keiland/include" \
	-c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix.o" || exit 2
$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -g -O2 -Wall -Wextra -Werror -I"$ROOT" -I"$ROOT/apps/keiland/include" \
	-c "$KEILAND/online-account/connection.c" -o "$OUT/connection.o" || exit 2
# The control socket's server asks for the peer's user; Linux names it apart.
$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -g -O2 -Wall -Wextra -Werror -I"$ROOT" -I"$ROOT/apps/keiland/include" \
	-include "$ROOT/tests/accountd-peer-host.h" -c "$ONLINE/control.c" -o "$OUT/control.o" || exit 2

# Builds the test; include/libc is searched last, only <sha2.h> is found there.
build() {
	program=$1
	shift
	$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -g -O2 -Wall -Wextra -Werror "$@" \
		-I"$ROOT" -I"$ROOT/apps/keiland/include" -I"$OUT/inc" -I"$CALENDAR" -I"$KEILAND/ui" \
		-I"$OUT/shim" -idirafter "$ROOT/include/libc" \
		"$ROOT/tests/calendar-copy-all-host-test.c" \
		"$CALENDAR/copy-all.c" \
		"$CALENDAR/feed.c" \
		"$CALENDAR/account-read.c" \
		"$CALENDAR/wish.c" \
		"$CALENDAR/model.c" \
		"$CALENDAR/store.c" \
		"$CALENDAR/date.c" \
		"$CORE/change.c" \
		"$CORE/overlay.c" \
		"$CORE/join.c" \
		"$CORE/compare.c" \
		"$CORE/item-group.c" \
		"$CORE/item.c" \
		"$CORE/record.c" \
		"$CORE/event.c" \
		"$CORE/event-ics.c" \
		"$CORE/folder.c" \
		"$CORE/copy.c" \
		"$CORE/alarm.c" \
		"$CORE/ical.c" \
		"$CORE/recur.c" \
		"$CORE/zone.c" \
		"$CORE/zone-data.c" \
		"$CORE/windows-zones.c" \
		"$ONLINE/pending.c" \
		"$ONLINE/queue.c" \
		"$ONLINE/db.c" \
		"$ONLINE/words.c" \
		"$ONLINE/stall.c" \
		"$ONLINE/detail.c" \
		"$OUT/control.o" \
		"$ONLINE/sync-core.c" \
		"$ONLINE/sync.c" \
		"$ONLINE/queue-run.c" \
		"$ONLINE/tls.c" \
		"$ONLINE/http.c" \
		"$ONLINE/accounts.c" \
		"$ONLINE/session.c" \
		"$ONLINE/json.c" \
		"$ROOT/userland/desktop/mediastorage/json.c" \
		"$KEILAND/online-account/online-account.c" "$OUT/connection.o" \
		"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
		"$ROOT/userland/desktop/accountd/protocol.c" "$OUT/platform-posix.o" \
		"$ROOT/src/libc/openbsd-sha2.c" \
		-Wl,--wrap=mkdir -Wl,--wrap=renameat2 -Wl,--wrap=ce_copy_write \
		-pthread -o "$OUT/$program" -lssl -lcrypto
}

build calendar-copy-all-host-test || exit 2

RUN=$(mktemp -d "$ROOT/build/tmp/ca.XXXXXX") || exit 2
timeout 600 "$OUT/calendar-copy-all-host-test" "$RUN"
status=$?
if [ "$status" -ne 0 ]; then
	echo "calendar-copy-all: FAIL ($status)"
	exit 1
fi
