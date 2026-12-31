#!/bin/sh
# Builds and runs tests/calendar-feed-host-test.c against Calendar's thread
# that reads the accounts' tables (userland/desktop/calendar/feed.c), with
# the model that shows what it reads.
#
#   sh tests/calendar-feed-host-test.sh [OUTDIR]
#
# It is built twice: with short times to look for the cases that wait for a
# look, and with long ones for the case of the control socket.  The last line
# is `calendar-feed: PASS` or `calendar-feed: FAIL (N)`; exits 2 if it cannot
# build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
OUT=${1:-$ROOT/build/tmp/calendar-feed}
CC=${CC:-cc}
CALENDAR=$ROOT/userland/desktop/calendar
CORE=$CALENDAR/core
ONLINE=$ROOT/userland/desktop/libonline

mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl" "$OUT/inc/truetype" "$ROOT/build/tmp" || exit 2
OUT=$(cd "$OUT" && pwd) || exit 2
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

# Builds one test program; include/libc is searched last, only <sha2.h> is found there.
build() {
	program=$1
	shift
	$CC -std=c11 -D_DEFAULT_SOURCE -D_GNU_SOURCE -g -O2 -Wall -Wextra -Werror "$@" \
		-I"$ROOT" -I"$ROOT/apps/keiland/include" -I"$OUT/inc" -I"$CALENDAR" -I"$KEILAND/ui" \
		-I"$OUT/shim" -idirafter "$ROOT/include/libc" \
		"$ROOT/tests/calendar-feed-host-test.c" \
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
		-Wl,--wrap=ol_incoming_put -Wl,--wrap=fsync \
		-pthread -o "$OUT/$program" -lssl -lcrypto
}

build calendar-feed-host-test -DCF_LOOK_MS=100 -DCF_BEHIND_MS=100 || exit 2
build calendar-feed-watch-test -DCF_LOOK_MS=10000 -DCF_BEHIND_MS=10000 -DCF_FRONT_MS=200 -DCF_SETTLE_MS=1500 || exit 2

# The control socket's path must be short enough for a socket's name, however
# long the tree's is, and the stores take only an absolute one, so the
# programs run beside their directories and name them through the current one.
cd "$ROOT/build/tmp" || exit 2
RUN=$(mktemp -d cf.XXXXXX) || exit 2
WATCH=$(mktemp -d cf.XXXXXX) || exit 2
timeout 600 "$OUT/calendar-feed-host-test" "/proc/self/cwd/$RUN" > "$OUT/time.log" 2>&1
timed=$?
cat "$OUT/time.log" | grep -v '^calendar-feed: PASS$'
timeout 120 "$OUT/calendar-feed-watch-test" "/proc/self/cwd/$WATCH" watch > "$OUT/watch.log" 2>&1
watched=$?
cat "$OUT/watch.log" | grep -v '^calendar-feed: PASS$'
if [ "$timed" -ne 0 ] || [ "$watched" -ne 0 ]; then
	echo "calendar-feed: FAIL (look $timed, watch $watched)"
	exit 1
fi
echo "calendar-feed: PASS"
