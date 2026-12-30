#!/bin/sh
# Builds calendarsync with writing on, the addresses of
# tests/calendarsync-services.c, short waits, stop points and its log written
# to stderr, and runs tests/calendarsync-all-host-test.c against accountd-fake
# and tests/online-fake/server.py with graph_calendar.py (Microsoft, the
# default) or gcal.py (google): Calendar's changes, answers among them, reach
# the service once, through kills, faults and changes made elsewhere.  A second build that only looks at the calendars makes the table of
# a build before writing.  No title, place, address or id may reach the daemon's
# log.
#
#   sh tests/calendarsync-all-host-test.sh OUTDIR [microsoft|google]
#
# The last line is `calendarsync-all: PASS` or `calendarsync-all: FAIL (N)`;
# exits 2 if it cannot build.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
if [ $# -lt 1 ] || [ $# -gt 2 ]; then
	echo "usage: $0 OUTDIR [microsoft|google]" >&2
	exit 2
fi
SERVICE=${2:-microsoft}
case $SERVICE in
microsoft)
	MODULE=graph_calendar
	NOW_WRITES=
	OLD_WRITES=-DCG_WRITES=0
	;;
google)
	MODULE=gcal
	NOW_WRITES=-DCALENDARSYNC_GOOGLE_WRITES=1
	OLD_WRITES=-DCALENDARSYNC_GOOGLE_WRITES=0
	;;
*)
	echo "usage: $0 OUTDIR [microsoft|google]" >&2
	exit 2
	;;
esac
ROOT=$(cd "$(dirname -- "$0")/.." && pwd)
mkdir -p "$1" || exit 2
OUT=$(cd "$1" && pwd -P)
export TMPDIR="$OUT"
CC=${CC:-cc}

. "$ROOT/tests/online-fake.sh"
trap online_fake_stop_all EXIT

sh "$ROOT/tests/accountd-fake.sh" "$OUT" > "$OUT/fake-build.log" || exit 2

mkdir -p "$OUT/shim/crypto" "$OUT/shim/ssl" "$OUT/short/userland/desktop/libonline"
for header in crypto err x509; do
	printf '#include <openssl/%s.h>\n' "$header" > "$OUT/shim/crypto/$header.h"
done
printf '#include <openssl/ssl.h>\n' > "$OUT/shim/ssl/ssl.h"
cat > "$OUT/shim/wayland-client.h" <<'STUB'
#ifndef HOST_WAYLAND_CLIENT_H
#define HOST_WAYLAND_CLIENT_H
struct wl_display;
struct wl_display *wl_display_connect(const char *name);
void wl_display_disconnect(struct wl_display *display);
int wl_display_get_fd(struct wl_display *display);
int wl_display_flush(struct wl_display *display);
int wl_display_dispatch_pending(struct wl_display *display);
int wl_display_dispatch(struct wl_display *display);
int wl_display_roundtrip(struct wl_display *display);
#endif
STUB

# The daemon asks for an event it may have made for seconds, not minutes.
sed -e 's/\(OL_PROBE_LATER_POLL_MS\)[ \t]*30000LL/\1 1000LL/' \
	-e 's/\(OL_PROBE_LATER_MAX_MS\)[ \t]*300000LL/\1 4000LL/' \
	"$ROOT/userland/desktop/libonline/queue-internal.h" > "$OUT/short/userland/desktop/libonline/queue-internal.h"
grep -q 'OL_PROBE_LATER_MAX_MS 4000LL' "$OUT/short/userland/desktop/libonline/queue-internal.h" || exit 2

cat > "$OUT/daemon-host-stubs.c" <<'STUB'
#include <keiland/keiland_settings.h>
#include <keiland/keiland_system.h>
#include <wayland-client.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
struct wl_display *wl_display_connect(const char *name) { (void)name; return NULL; }
void wl_display_disconnect(struct wl_display *display) { (void)display; }
int wl_display_get_fd(struct wl_display *display) { (void)display; return -1; }
int wl_display_flush(struct wl_display *display) { (void)display; return 0; }
int wl_display_dispatch_pending(struct wl_display *display) { (void)display; return 0; }
int wl_display_dispatch(struct wl_display *display) { (void)display; return 0; }
struct kl_system *kl_system_open(struct wl_display *display) { (void)display; return NULL; }
void kl_system_close(struct kl_system *system) { (void)system; }
int kl_system_dispatch(struct kl_system *system, unsigned *changed) { (void)system; if (changed != NULL) *changed = 0U; return 0; }
void kl_system_network_get_state(const struct kl_system *system, struct kl_network_state *state) { (void)system; memset(state, 0, sizeof(*state)); state->connected = 1U; }
void kl_system_power_get_state(const struct kl_system *system, struct kl_power_state *state) { (void)system; memset(state, 0, sizeof(*state)); state->source = KL_POWER_SOURCE_AC; state->percent = 100; }
int kl_system_notify(struct kl_system *system, const struct kl_notification *notification, uint32_t *request) { (void)system; (void)notification; (void)request; return 0; }
int kl_system_take_notify_event(struct kl_system *system, struct kl_notify_event *event) { (void)system; (void)event; return 0; }
struct kl_settings *kl_settings_open(struct wl_display *display, const char *app) { (void)display; (void)app; return NULL; }
void kl_settings_close(struct kl_settings *settings) { (void)settings; }
int kl_settings_dispatch(struct kl_settings *settings) { (void)settings; return 0; }
int kl_settings_get_int(const struct kl_settings *settings, const char *key, int fallback) { (void)settings; (void)key; return fallback; }
/* The log goes to stderr, which the test reads. */
void syslog(int priority, const char *format, ...) { va_list a; (void)priority; va_start(a, format); vfprintf(stderr, format, a); va_end(a); fputc('\n', stderr); }
/* Kills the daemon once at the stop point named, after passing it as often as asked. */
void ol_test_stop_hook(const char *tag)
{
	const char *want = getenv("CALENDARSYNC_STOP");
	const char *once = getenv("CALENDARSYNC_STOPPED");
	const char *skip = getenv("CALENDARSYNC_STOP_SKIP");
	static int passed;
	int fd;

	if (want == NULL || once == NULL || strcmp(tag, want) != 0)
		return;
	if (skip != NULL && passed < atoi(skip)) {
		passed++;
		return;
	}
	fd = open(once, O_CREAT | O_EXCL | O_WRONLY, 0600);
	if (fd < 0)
		return;
	(void)close(fd);
	(void)raise(SIGKILL);
}
STUB

KEILAND="$ROOT/userland/desktop/libkeiland"
ONLINE="$ROOT/userland/desktop/libonline"
CORE="$ROOT/userland/desktop/calendar/core"
SYNC="$ROOT/userland/desktop/calendarsync"
CFLAGS="-std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -I$ROOT -I$ROOT/apps/keiland/include -I$OUT/shim"

# include/libc is searched last: only <sha2.h> is found there.
CFLAGS="$CFLAGS -idirafter $ROOT/include/libc"

"$CC" $CFLAGS -D_GNU_SOURCE -c "$KEILAND/platform/platform-posix.c" -o "$OUT/platform-posix.o" || exit 2
"$CC" $CFLAGS -D_GNU_SOURCE -c "$KEILAND/online-account/connection.c" -o "$OUT/connection.o" || exit 2
"$CC" $CFLAGS -D_GNU_SOURCE -include "$ROOT/tests/accountd-peer-host.h" -c "$ONLINE/control.c" -o "$OUT/control.o" || exit 2
"$CC" $CFLAGS -D_GNU_SOURCE -c "$ONLINE/keep.c" -o "$OUT/keep.o" || exit 2

CALENDAR_CORE="$CORE/record.c $CORE/item.c $CORE/item-group.c $CORE/event.c $CORE/event-ics.c $CORE/ical.c $CORE/recur.c $CORE/zone.c $CORE/zone-data.c $CORE/windows-zones.c $CORE/change.c $CORE/compare.c $CORE/join.c"
ONLINE_CORE="$ONLINE/db.c $ONLINE/json.c $ONLINE/words.c $ONLINE/stall.c $ONLINE/detail.c $ONLINE/sync-core.c $ONLINE/queue.c $ONLINE/pending.c $ONLINE/link.c $ROOT/userland/desktop/mediastorage/json.c $ROOT/src/libc/openbsd-sha2.c"

# The build as it is, and one that only looks at the calendars.
build_daemon() {
	writes=$1
	out=$2
	"$CC" -I"$OUT/short" $CFLAGS -pthread \
		-DOL_DAEMON_TIME_DIV=120LL -DCALENDARSYNC_TEST_CLOCK -DCG_POLL_MS=5000LL -DCS_ROUND_MS=1000LL \
		$writes -DOL_QUEUE_TEST_HOOKS \
		"$SYNC/main.c" "$SYNC/round.c" "$SYNC/calendars.c" "$SYNC/graph.c" "$SYNC/graph-read.c" \
		"$SYNC/google.c" "$SYNC/google-read.c" "$SYNC/google-event.c" "$SYNC/google-write.c" "$SYNC/google-turn.c" "$SYNC/google-json.c" \
		"$SYNC/caldav.c" "$SYNC/caldav-read.c" "$SYNC/caldav-item.c" "$SYNC/xml.c" \
		"$SYNC/graph-event.c" "$SYNC/graph-rule.c" "$SYNC/notes.c" \
		"$SYNC/graph-json.c" "$SYNC/graph-write.c" "$SYNC/graph-turn.c" "$SYNC/queue.c" \
		"$ROOT/tests/calendarsync-services.c" \
		"$ROOT/userland/desktop/calendar/choices.c" \
		"$SYNC/alarms.c" "$ROOT/userland/desktop/calendar/account-read.c" "$ROOT/userland/desktop/calendar/words.c" \
		"$CORE/alarm.c" "$CORE/folder.c" "$CORE/overlay.c" "$SYNC/trouble.c" "$ROOT/userland/desktop/calendar/date.c" "$ROOT/tests/calendarsync-alarm-stubs.c" \
		$CALENDAR_CORE $ONLINE_CORE \
		"$ONLINE/daemon.c" "$ONLINE/leave.c" "$OUT/control.o" "$OUT/keep.o" \
		"$ONLINE/sync.c" "$ONLINE/queue-run.c" "$ONLINE/tls.c" "$ONLINE/http.c" "$ONLINE/accounts.c" "$ONLINE/session.c" \
		"$KEILAND/online-account/online-account.c" "$OUT/connection.o" \
		"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
		"$ROOT/userland/desktop/accountd/protocol.c" "$OUT/platform-posix.o" \
		"$OUT/daemon-host-stubs.c" \
		-o "$out" -lssl -lcrypto || exit 2
}
build_daemon "$NOW_WRITES" "$OUT/calendarsync"
build_daemon "$OLD_WRITES" "$OUT/calendarsync-old"

CALENDAR="$ROOT/userland/desktop/calendar"
"$CC" $CFLAGS -pthread \
	"$ROOT/tests/calendarsync-all-host-test.c" \
	"$CALENDAR/account-read.c" "$CORE/overlay.c" \
	$CALENDAR_CORE $ONLINE_CORE "$OUT/control.o" \
	-o "$OUT/calendarsync-all-host-test" || exit 2

RUN=$(mktemp -d "$OUT/r.XXXXXX")
mkdir -p "$ROOT/build/tmp"
HOMES=$(mktemp -d "$ROOT/build/tmp/c.XXX")
mkdir -p "$RUN/certs"
online_fake_certs "$RUN/certs"
printf '{}\n' > "$RUN/data.json"
online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/port" "$RUN/ctrl" "$MODULE" "$RUN/data.json" "$RUN/server.log"
PORT=$(online_fake_wait_file "$RUN/port")
CTRL=$(online_fake_wait_file "$RUN/ctrl")

failures=0
if ! timeout 3600 "$OUT/calendarsync-all-host-test" \
	"$OUT/calendarsync" "$OUT/calendarsync-old" "$OUT/accountd-fake" "$HOMES" "$PORT" "$CTRL" "$RUN/certs/ca.pem" "$SERVICE" > "$OUT/run.log" 2>&1; then
	failures=$((failures + 1))
fi
cat "$OUT/run.log"

# The daemon says its requests but nothing of an account or an event.
if ! grep -q 'online service=' "$HOMES"/*/daemon.log; then
	echo "the daemon's log was not captured"
	failures=$((failures + 1))
fi
if grep -q -E 'token-|example\.com|AAMk|Sixfold|Chores|Review|Party|Lunch|Standup|Dentist|Latest|Many0|Changed0|group\.v\.calendar|https?:' "$HOMES"/*/daemon.log; then
	echo "a log holds a token, an address, a name, a title or an id"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "calendarsync-all: FAIL ($failures)"
	exit 1
fi
echo "calendarsync-all: PASS"
