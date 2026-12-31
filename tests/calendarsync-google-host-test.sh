#!/bin/sh
# Builds tests/calendarsync-google-host-test.c against the reading of a Google
# account's calendars (calendarsync/google.c, google-read.c), libonline and the
# reader Calendar uses, and runs it against accountd-fake and
# tests/online-fake/{server.py,gcal.py}, then checks that no token, address,
# name, title or URL reached a log.
#
#   sh tests/calendarsync-google-host-test.sh OUTDIR
#
# The last line is `calendarsync-google: PASS` or
# `calendarsync-google: FAIL (N)`; exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
if [ $# -ne 1 ]; then
	echo "usage: $0 OUTDIR" >&2
	exit 2
fi
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$1" || exit 2
OUT=$(cd "$1" && pwd -P)
export TMPDIR="$OUT"
CC=${CC:-cc}

. "$ROOT/tests/online-fake.sh"
trap online_fake_stop_all EXIT

sh "$ROOT/tests/accountd-fake.sh" "$OUT" > "$OUT/fake-build.log" || exit 2

mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl"
for header in crypto err x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
CORE="$ROOT/userland/desktop/calendar/core"
CALENDAR="$ROOT/userland/desktop/calendar"
SYNC="$ROOT/userland/desktop/calendarsync"
CFLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim"

# include/libc is searched last: only <sha2.h> is found there.
CFLAGS="$CFLAGS -idirafter $ROOT/include/libc"

"$CC" $CFLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix.o" || exit 2
"$CC" $CFLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$OUT/connection.o" || exit 2
"$CC" $CFLAGS -D_GNU_SOURCE -include "$ROOT/tests/accountd-peer-host.h" -c "$ONLINE/control.c" -o "$OUT/control.o" || exit 2

CALENDAR_CORE="$CORE/record.c $CORE/item.c $CORE/item-group.c $CORE/event.c $CORE/event-ics.c $CORE/ical.c $CORE/recur.c $CORE/zone.c $CORE/zone-data.c $CORE/windows-zones.c"
ONLINE_CORE="$ONLINE/db.c $ONLINE/json.c $ONLINE/words.c $ONLINE/stall.c $ONLINE/detail.c $ONLINE/sync-core.c $ONLINE/queue.c $ONLINE/pending.c $ONLINE/link.c $ROOT/userland/desktop/mediastorage/json.c $ROOT/src/libc/openbsd-sha2.c"

"$CC" $CFLAGS -pthread \
	"$ROOT/tests/calendarsync-google-host-test.c" \
	"$SYNC/google.c" "$SYNC/google-read.c" "$SYNC/google-event.c" "$SYNC/notes.c" "$SYNC/calendars.c" \
	"$SYNC/google-write.c" "$SYNC/google-turn.c" "$SYNC/google-json.c" "$ROOT/tests/calendarsync-services.c" \
	"$CALENDAR/account-read.c" "$CORE/overlay.c" "$CORE/compare.c" "$CORE/change.c" \
	$CALENDAR_CORE $ONLINE_CORE "$OUT/control.o" \
	"$ONLINE/sync.c" "$ONLINE/queue-run.c" "$ONLINE/tls.c" "$ONLINE/http.c" "$ONLINE/accounts.c" "$ONLINE/session.c" \
	"$KEILAND/online-account/online-account.c" "$OUT/connection.o" \
	"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
	"$ROOT/userland/desktop/accountd/protocol.c" "$OUT/platform-posix.o" \
	-o "$OUT/calendarsync-google-host-test" -lssl -lcrypto || exit 2

RUN=$(mktemp -d "$OUT/r.XXXXXX")
mkdir -p "$ROOT/build/tmp"
SOCKDIR=$(mktemp -d "$ROOT/build/tmp/g.XXX")
mkdir -p "$RUN/certs" "$RUN/work"
online_fake_certs "$RUN/certs"
printf '{}\n' > "$RUN/data.json"
online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/port" "$RUN/ctrl" "gcal" "$RUN/data.json" "$RUN/server.log"
PORT=$(online_fake_wait_file "$RUN/port")
CTRL=$(online_fake_wait_file "$RUN/ctrl")

failures=0
if ! timeout 600 "$OUT/calendarsync-google-host-test" \
	"$OUT/accountd-fake" "$SOCKDIR" "$RUN/certs/ca.pem" "$PORT" "$CTRL" "$RUN/work" > "$OUT/run.log" 2>&1; then
	failures=$((failures + 1))
fi
cat "$OUT/run.log"

# The log of the calls says nothing of an account or an event.  The fake server
# records the path of each request, which holds calendar ids, but never a
# query, a token or a title.
if grep -q -E 'token-|example\.com|Alpha|Bravo|Delta|Echo|Holiday|https?:' "$OUT/run.log" ||
   grep -q -E 'token-|Alpha|Bravo|Delta|Echo|Holidays' "$RUN/server.log"; then
	echo "a log holds a token, an address, a name, a title or a URL"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "calendarsync-google: FAIL ($failures)"
	exit 1
fi
echo "calendarsync-google: PASS"
