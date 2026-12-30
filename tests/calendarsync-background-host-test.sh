#!/bin/sh
# Builds calendarsync with the desktop of tests/calendarsync-background-stubs.c
# and runs it with no account, against accountd-fake: it stays while the
# setting calendar.background is 1 and an alarm is to come, tells that alarm
# within 2 seconds of its time (one 5 seconds after the start, and one of an
# event added while it runs), turns the setting off and ends; it ends at once
# when the setting is 0 or nothing is to come.
#
#   sh tests/calendarsync-background-host-test.sh OUTDIR
#
# The last line is `calendarsync-background: PASS` or
# `calendarsync-background: FAIL (N)`; exits 2 if it cannot build.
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
	"$CORE/alarm.c" "$CORE/folder.c" "$CORE/overlay.c" "$SYNC/trouble.c" "$ROOT/userland/desktop/calendar/date.c" \
	$CALENDAR_CORE $ONLINE_CORE \
	"$ONLINE/daemon.c" "$ONLINE/leave.c" "$OUT/control.o" "$OUT/keep.o" \
	"$ONLINE/sync.c" "$ONLINE/queue-run.c" "$ONLINE/tls.c" "$ONLINE/http.c" "$ONLINE/accounts.c" "$ONLINE/session.c" \
	"$KEILAND/online-account/online-account.c" "$OUT/connection.o" \
	"$KEILAND/online-account/answer.c" "$KEILAND/online-account/secret.c" \
	"$ROOT/userland/desktop/accountd/protocol.c" "$OUT/platform-posix.o" \
	"$ROOT/tests/calendarsync-background-stubs.c" \
	-o "$OUT/calendarsync" -lssl -lcrypto || exit 2

mkdir -p "$ROOT/build/tmp"
HOMES=$(mktemp -d "$ROOT/build/tmp/b.XXX") || exit 2
failures=0
daemon=
accountd=

# Stops what this script started and left running.
stop_all() {
	if [ -n "$daemon" ]; then
		kill "$daemon" 2>/dev/null
	fi
	if [ -n "$accountd" ]; then
		kill "$accountd" 2>/dev/null
	fi
}
trap stop_all EXIT

# Counts one check: what it says, then the command that has to succeed.
check() {
	what=$1
	shift
	if "$@"; then
		echo "ok: $what"
	else
		echo "FAIL: $what"
		failures=$((failures + 1))
	fi
}

# Tells whether the daemon still runs (a process that ended but was not waited for does not).
running() {
	state=$(awk '{ print $3 }' "/proc/$daemon/stat" 2>/dev/null)
	[ -n "$state" ] && [ "$state" != Z ]
}

# Waits up to $1 tenths of a second for the daemon to end.
ended_within() {
	left=$1
	while running; do
		[ "$left" -gt 0 ] || return 1
		left=$((left - 1))
		sleep 0.1
	done
	return 0
}

# Waits up to $1 tenths of a second for a line matching $2 in the desktop's file.
told_within() {
	left=$1
	until grep -qx "$2" "$home/desktop.log" 2>/dev/null; do
		[ "$left" -gt 0 ] || return 1
		left=$((left - 1))
		sleep 0.1
	done
	return 0
}

# Tells whether the first notification came within 2 seconds of the time $1.
on_time() {
	at=$(awk '$1 == "notify" { print $2; exit }' "$home/desktop.log")
	[ -n "$at" ] || return 1
	echo "  told $((at - $1)) s after its time"
	[ $((at - $1)) -ge 0 ] && [ $((at - $1)) -le 2 ]
}

# Makes the home of case $1 with no account and no event.
home_make() {
	home=$HOMES/$1
	mkdir -p "$home/Documents/Calendar/Work" "$home/.local/share/keiland/calendar"
	: > "$home/accounts.txt"
	: > "$home/desktop.log"
}

# Gives the UTC stamp of the time $1 (seconds).
stamp() {
	date -u -d "@$1" +%Y%m%dT%H%M%SZ
}

# Writes the event $3 starting at $1 (a UTC stamp) with its alarm $2 before the start.
event_make() {
	printf 'BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//test//EN\r\nBEGIN:VEVENT\r\nUID:%s\r\nDTSTAMP:20260101T000000Z\r\nSUMMARY:One\r\nDTSTART:%s\r\nDTEND:%s\r\nBEGIN:VALARM\r\nACTION:DISPLAY\r\nDESCRIPTION:One\r\nTRIGGER:%s\r\nEND:VALARM\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n' \
		"$3" "$1" "$1" "$2" > "$home/Documents/Calendar/Work/$3.ics"
}

# Starts accountd-fake and the daemon of this home with calendar.background $1.
daemon_start() {
	"$OUT/accountd-fake" -s "$home/a.sock" -f "$home/accounts.txt" > "$home/accountd.log" 2>&1 &
	accountd=$!
	left=100
	until [ -S "$home/a.sock" ] || [ "$left" -eq 0 ]; do
		left=$((left - 1))
		sleep 0.1
	done
	env -u WAYLAND_SOCKET HOME="$home" KL_ACCOUNTD_SOCKET="$home/a.sock" WAYLAND_DISPLAY=test \
		CS_TEST_BACKGROUND="$1" CS_TEST_DESKTOP="$home/desktop.log" "$OUT/calendarsync" > "$home/daemon.log" 2>&1 &
	daemon=$!
}

# Ends both and gives the daemon's exit status in $status.
daemon_stop() {
	if running; then
		kill "$daemon"
	fi
	wait "$daemon" 2>/dev/null
	status=$?
	daemon=
	kill "$accountd"
	wait "$accountd" 2>/dev/null
	accountd=
}

# The setting is off and no account: it ends and writes nothing.
home_make off
daemon_start 0
check "off: the daemon ends" ended_within 200
daemon_stop
check "off: it ends with 0" test "$status" -eq 0
check "off: nothing is written or told" test ! -s "$home/desktop.log"

# The setting is on and nothing is to come: it turns the setting off and ends.
home_make none
daemon_start 1
check "none: the setting is turned off" told_within 600 "set 0"
check "none: the daemon ends" ended_within 200
daemon_stop
check "none: it ends with 0" test "$status" -eq 0
check "none: only the one write" test "$(cat "$home/desktop.log")" = "set 0"

# An alarm a month ahead: it stays well past the time an idle daemon ends at.
home_make far
event_make "$(stamp "$(($(date +%s) + 30 * 86400))")" -PT10M far
daemon_start 1
sleep 4
check "far: the daemon stays with no account" running
check "far: nothing is written or told" test ! -s "$home/desktop.log"

# An event added while it runs: its folders' times are looked at every minute, so it starts past that.
start=$(($(date +%s) + 75))
event_make "$(stamp "$start")" PT0S added
check "added: the alarm is told" told_within 1100 'notify [0-9]*'
check "added: on time" on_time "$start"
daemon_stop

# An alarm a few seconds ahead: it is told with no account, then the daemon goes.
home_make soon
start=$(($(date +%s) + 5))
event_make "$(stamp "$start")" PT0S soon
daemon_start 1
sleep 2
check "soon: the daemon waits for the alarm" running
check "soon: the alarm is told" told_within 600 'notify [0-9]*'
check "soon: on time" on_time "$start"
check "soon: then the setting is turned off" told_within 600 "set 0"
check "soon: the daemon ends" ended_within 200
daemon_stop
check "soon: it ends with 0" test "$status" -eq 0

if [ "$failures" -ne 0 ]; then
	echo "calendarsync-background: FAIL ($failures)"
	exit 1
fi
echo "calendarsync-background: PASS"
