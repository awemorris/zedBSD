#!/bin/sh
# Checks the names a page's global object has (the Window interface's members,
# interface objects) on the Linux host.  Each page in tests/browser-surface/
# is rendered with the browser; it prints SURFACE PASS name or SURFACE FAIL
# name why on the console and SURFACE DONE when it ran to the end.  A page
# with a FAIL line, or without the DONE line, fails the test.  The pages in
# tests/browser-surface/keys/ are run with keys typed at them (--run --key),
# for what only typing makes.  The generated prelude and surface tables are
# checked first.
# Last line: browser-surface-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-surface-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-surface}
python=/usr/bin/python3
[ -x "$browser" ] || { echo "browser-surface-host-test: FAIL (build)"; exit 1; }
rm -rf "$work"
mkdir -p "$work" || exit 1
failures=0

# The generated file that holds the prelude is as its sources make it.
if ! "$python" -I "$root/userland/desktop/libbrowser/tools/gen-prelude.py" --check; then
	echo "FAIL: gen-prelude.py --check"
	failures=$((failures + 1))
fi

# The generated table of the made-later interfaces is as its two tables make it.
if ! "$python" -I "$root/userland/desktop/libbrowser/tools/gen-surface.py" --check; then
	echo "FAIL: gen-surface.py --check"
	failures=$((failures + 1))
fi

# The pages are copied beside the script that holds their expected values, which come from the tables of the names.
pages=$work/pages
mkdir -p "$pages" || exit 1
cp "$root"/tests/browser-surface/*.html "$pages"/ || exit 1
if ! "$python" -I "$root/tests/browser-surface-tables.py" "$pages/surface-tables.js"; then
	echo "FAIL: browser-surface-tables.py"
	failures=$((failures + 1))
fi

# Renders one page and counts its lines.
for page in "$pages"/*.html; do
	name=$(basename "$page" .html)
	log=$work/$name.log
	(cd "$work" && timeout 120 "$browser" --render --settle-ms=500 --output="$name.ppm" --width=200 --height=200 "$page" >/dev/null 2>"$log")
	status=$?
	fails=$(grep -c '^console: SURFACE FAIL ' "$log")
	passes=$(grep -c '^console: SURFACE PASS ' "$log")
	done=$(grep -cE '^console: SURFACE DONE( |$)' "$log")
	if [ $status -ne 0 ] || [ "$fails" -ne 0 ] || [ "$done" -ne 1 ] || [ "$passes" -eq 0 ]; then
		echo "FAIL: $name (status $status, $passes passed, $fails failed, done $done)"
		grep '^console: SURFACE FAIL ' "$log" | head -20
		failures=$((failures + 1))
	else
		echo "ok: $name ($passes checks)"
	fi
done

# Runs one page with keys typed at it (the page's header comment says what they do) and counts its lines.
run_keys() {
	name=$1
	keys=$2
	log=$work/$name.log
	(cd "$work" && timeout 120 "$browser" --run --settle-ms=500 --key="$keys" "$pages/keys/$name.html" >"$log" 2>&1)
	status=$?
	fails=$(grep -c '^SURFACE FAIL ' "$log")
	passes=$(grep -c '^SURFACE PASS ' "$log")
	done=$(grep -cE '^SURFACE DONE( |$)' "$log")
	if [ $status -ne 0 ] || [ "$fails" -ne 0 ] || [ "$done" -ne 1 ] || [ "$passes" -eq 0 ]; then
		echo "FAIL: $name (status $status, $passes passed, $fails failed, done $done)"
		grep '^SURFACE FAIL ' "$log" | head -20
		failures=$((failures + 1))
	else
		echo "ok: $name ($passes checks)"
	fi
}
mkdir -p "$pages/keys" || exit 1
cp "$root"/tests/browser-surface/keys/*.html "$pages/keys/" || exit 1
run_keys surface-input a,b,Backspace,Home,Delete,End,Delete,End,x,Enter,End,y,End,z,End
run_keys surface-event-counts a
run_keys surface-edit-events a,b,c,Backspace,Enter

if [ $failures -eq 0 ]; then
	echo "browser-surface-host-test: PASS"
	exit 0
fi
echo "browser-surface-host-test: FAIL"
exit 1
