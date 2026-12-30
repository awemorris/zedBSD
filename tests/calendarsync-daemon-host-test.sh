#!/bin/sh
# Builds calendarsync with the addresses of tests/calendarsync-services.c and
# tests/calendarsync-daemon-host-test.c, and runs the test against
# accountd-fake and tests/online-fake/{server.py,graph_calendar.py,gcal.py}, then
# checks that no token, address, name or id reached a log.
#
#   sh tests/calendarsync-daemon-host-test.sh OUTDIR
#
# The last line is `calendarsync-daemon: PASS` or
# `calendarsync-daemon: FAIL (N)`; exits 2 if it cannot build.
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

cat > "$OUT/daemon-host-stubs.c" <<'STUB'
#include <keiland/keiland_settings.h>
#include <keiland/keiland_system.h>
#include <wayland-client.h>
#include <stdlib.h>
#include <string.h>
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

CALENDAR_CORE="$CORE/record.c $CORE/item.c $CORE/item-group.c $CORE/event.c $CORE/event-ics.c $CORE/ical.c $CORE/recur.c $CORE/zone.c $CORE/zone-data.c $CORE/windows-zones.c"
ONLINE_CORE="$ONLINE/db.c $ONLINE/json.c $ONLINE/words.c $ONLINE/stall.c $ONLINE/detail.c $ONLINE/sync-core.c $ONLINE/queue.c $ONLINE/pending.c $ONLINE/link.c $ROOT/userland/desktop/mediastorage/json.c $ROOT/src/libc/openbsd-sha2.c"

"$CC" $CFLAGS -pthread \
	-DOL_DAEMON_TIME_DIV=120LL \
	"$SYNC/main.c" "$SYNC/round.c" "$SYNC/calendars.c" "$SYNC/graph.c" "$SYNC/graph-read.c" \
	"$SYNC/graph-event.c" "$SYNC/graph-rule.c" "$SYNC/notes.c" \
	"$SYNC/graph-json.c" "$SYNC/graph-write.c" "$SYNC/graph-turn.c" "$SYNC/queue.c" "$CORE/change.c" "$CORE/compare.c" "$CORE/join.c" \
	"$SYNC/google.c" "$SYNC/google-read.c" "$SYNC/google-event.c" "$SYNC/google-write.c" "$SYNC/google-turn.c" "$SYNC/google-json.c" \
	"$SYNC/caldav.c" "$SYNC/caldav-read.c" "$SYNC/caldav-item.c" "$SYNC/xml.c" \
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
	-o "$OUT/calendarsync" -lssl -lcrypto || exit 2

"$CC" $CFLAGS -pthread \
	"$ROOT/tests/calendarsync-daemon-host-test.c" \
	"$SYNC/calendars.c" "$SYNC/graph-event.c" "$SYNC/graph-rule.c" "$SYNC/notes.c" \
	$CALENDAR_CORE $ONLINE_CORE "$OUT/control.o" \
	-o "$OUT/calendarsync-daemon-host-test" || exit 2

RUN=$(mktemp -d "$OUT/r.XXXXXX")
mkdir -p "$ROOT/build/tmp"
HOMES=$(mktemp -d "$ROOT/build/tmp/c.XXX")
mkdir -p "$RUN/certs"
online_fake_certs "$RUN/certs"
printf '{}\n' > "$RUN/data.json"
online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/port" "$RUN/ctrl" "graph_calendar" "$RUN/data.json" "$RUN/server.log"
PORT=$(online_fake_wait_file "$RUN/port")
CTRL=$(online_fake_wait_file "$RUN/ctrl")
online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/google.port" "$RUN/google.ctrl" "gcal" "$RUN/data.json" "$RUN/server-google.log"
GOOGLE_PORT=$(online_fake_wait_file "$RUN/google.port")
GOOGLE_CTRL=$(online_fake_wait_file "$RUN/google.ctrl")
online_fake_start_server "$ROOT" "$RUN/certs/server.pem" "$RUN/certs/server.key" \
	"$RUN/caldav.port" "$RUN/caldav.ctrl" "caldav" "$RUN/data.json" "$RUN/server-caldav.log"
CALDAV_PORT=$(online_fake_wait_file "$RUN/caldav.port")
CALDAV_CTRL=$(online_fake_wait_file "$RUN/caldav.ctrl")

failures=0
if ! timeout 300 "$OUT/calendarsync-daemon-host-test" \
	"$OUT/calendarsync" "$OUT/accountd-fake" "$HOMES" "$PORT" "$CTRL" "$RUN/certs/ca.pem" \
	"$GOOGLE_PORT" "$GOOGLE_CTRL" "$CALDAV_PORT" "$CALDAV_CTRL" > "$OUT/run.log" 2>&1; then
	failures=$((failures + 1))
fi
cat "$OUT/run.log"

# The daemon's messages are in run.log; the fake server records the path of
# each request, which holds calendar ids.
if grep -q -E 'token-[abcd]|apple-pass|example\.com|AAMk|Holidays|Team plans|Orchard' "$OUT/run.log" ||
   grep -q -E 'token-[abcd]|apple-pass|example\.com|Holidays|Team plans|Orchard' "$RUN/server.log" "$RUN/server-google.log" "$RUN/server-caldav.log"; then
	echo "a log holds a token, an address, a name or an id"
	failures=$((failures + 1))
fi

if [ "$failures" -ne 0 ]; then
	echo "calendarsync-daemon: FAIL ($failures)"
	exit 1
fi
echo "calendarsync-daemon: PASS"
