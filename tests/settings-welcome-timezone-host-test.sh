#!/bin/sh
# Self-contained host test for the Welcome time zone step through Settings'
# host renderer (tests/settings-host-build.sh +
# tests/settings-welcome-timezone-host-stubs.c).
#
#   sh tests/settings-welcome-timezone-host-test.sh [OUTPUT]
#
# Last line: settings-welcome-timezone-host-test: PASS or FAIL.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
top="$(pwd -P)"
base="${1:-$top/build/tmp/settings-welcome-timezone-host}"
mkdir -p "$base" || { echo "FAIL mkdir"; echo "settings-welcome-timezone-host-test: FAIL"; exit 1; }
out="$(mktemp -d "$base/run-XXXXXX")"
status=0

expect() {
	if grep -q -- "$2" "$1"; then
		echo "ok $3"
	else
		echo "FAIL $3 (no line: $2)"
		status=1
	fi
}

refuse() {
	if grep -q -- "$2" "$1"; then
		echo "FAIL $3 (line present: $2)"
		status=1
	else
		echo "ok $3"
	fi
}

sequence() {
	grep -o "WELCOME step=[0-9]*" "$1" | sed 's/WELCOME step=//' | tr '\n' ' '
}

expect_sequence() {
	got=$(sequence "$1")
	if [ "$got" = "$2" ]; then
		echo "ok $3"
	else
		echo "FAIL $3 (steps: $got; expected: $2)"
		status=1
	fi
}

zonedir="$out/zone"
mkdir -p "$zonedir" "$out/home"

EXTRA_CFLAGS="-DSE_TIMEZONE_FILE=\"$zonedir/timezone\"" \
	sh tests/settings-host-build.sh "$out/build" tests/settings-welcome-timezone-host-stubs.c \
	> "$out/build.log" 2>&1 || {
	cat "$out/build.log" >&2
	echo "FAIL build (see $out/build.log)"
	echo "settings-welcome-timezone-host-test: FAIL"
	exit 1
}

render="env ASAN_OPTIONS=detect_leaks=0 HOST_HOME=$out/home timeout 120 $out/build/settings-render"

# 1. An administrator, no zone set yet: Welcome, Languages, Time zone, Network.
HOST_ADMIN=1 $render --page=about scroll=200 control=9003 control=9001 control=9001 draw="$out/1-timezone.ppm" control=9001 > "$out/admin.log" 2>&1 || status=1
expect "$out/admin.log" "WELCOME step=3 name=languages" "admin: the Languages step"
expect "$out/admin.log" "WELCOME step=7 name=timezone" "admin: the Time zone step follows Languages"
expect "$out/admin.log" "WELCOME step=1 name=network" "admin: Network follows the Time zone step"
expect_sequence "$out/admin.log" "0 3 7 1 " "admin: Welcome, Languages, Time zone, Network in that order"

# 2. The card's controls: Europe's button, London's switch, Apply starts the admin action.
HOST_ADMIN=1 $render --page=about scroll=200 control=9003 control=9001 control=9001 control=2 control=19 draw="$out/2-london.ppm" control=60 > "$out/apply.log" 2>&1 || status=1
expect "$out/apply.log" "TIMEZONE apply zone=Europe/London" "apply: the zone chosen is applied"
expect "$out/apply.log" "HOST admin action=system-timezone" "apply: the admin action is system-timezone"
expect "$out/apply.log" "HOST admin request=system-timezone|Europe/London|" "apply: the request is two lines"

# 3. The zone the system holds is chosen and its region listed; Apply on it does nothing.
printf 'Asia/Tokyo\n' > "$zonedir/timezone"
HOST_ADMIN=1 $render --page=about scroll=200 control=9003 control=9001 control=9001 draw="$out/3-tokyo.ppm" control=60 > "$out/now.log" 2>&1 && { echo "FAIL now: Apply is clickable on the zone now"; status=1; } || echo "ok now: no Apply on the zone the system holds"
expect "$out/now.log" "no control 60" "now: the renderer found no Apply control"
refuse "$out/now.log" "TIMEZONE apply" "now: nothing is applied"

# 4. Not an administrator: the step is passed over, and the Date & Time page shows no control.
$render --page=about scroll=200 control=9003 control=9001 control=9001 > "$out/user.log" 2>&1 || status=1
refuse "$out/user.log" "name=timezone" "user: no Time zone step"
expect "$out/user.log" "WELCOME step=1 name=network" "user: Languages is followed by Network"
expect_sequence "$out/user.log" "0 3 1 " "user: Welcome, Languages, Network in that order"
$render --page=date-time draw="$out/4-user-page.ppm" > "$out/user-page.log" 2>&1 || status=1
$render --page=date-time control=60 > "$out/user-control.log" 2>&1 && { echo "FAIL user: Apply on the page"; status=1; } || echo "ok user: no Apply on the Date & Time page"
expect "$out/user-control.log" "no control 60" "user: the renderer found no Apply control"

if command -v convert >/dev/null 2>&1; then
	for picture in "$out"/*.ppm; do
		[ -f "$picture" ] && convert "$picture" "${picture%.ppm}.png"
	done
fi
[ $status -eq 0 ] && echo "settings-welcome-timezone-host-test: PASS" || echo "settings-welcome-timezone-host-test: FAIL"
exit $status
