#!/bin/sh
# Checks Web Crypto (crypto, SubtleCrypto, CryptoKey) on the Linux host: the generated prelude and surface tables are
# as their sources make them; the cryptography (tests/browser-subtle-core-host-test.sh) gives the published answers;
# and each page of tests/browser-subtle/ is rendered with the browser, which prints SUBTLE PASS name or SUBTLE FAIL
# name why on the console and SUBTLE DONE when it ran to the end.  A page with a FAIL line, or without the DONE line,
# fails the test.
# Last line: browser-subtle-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-subtle-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-subtle}
python=/usr/bin/python3
[ -x "$browser" ] || { echo "browser-subtle-host-test: FAIL (build)"; exit 1; }
rm -rf "$work"
mkdir -p "$work" || exit 1
failures=0

# The generated files are as their sources make them.
if ! "$python" -I "$root/userland/desktop/libbrowser/tools/gen-prelude.py" --check; then
	echo "FAIL: gen-prelude.py --check"
	failures=$((failures + 1))
fi
if ! "$python" -I "$root/userland/desktop/libbrowser/tools/gen-surface.py" --check; then
	echo "FAIL: gen-surface.py --check"
	failures=$((failures + 1))
fi

# The cryptography against the published answers.
if ! sh "$root/tests/browser-subtle-core-host-test.sh" "$work/core" > "$work/core.log" 2>&1 || [ "$(tail -n 1 "$work/core.log")" != PASS ]; then
	echo "FAIL: browser-subtle-core-host-test"
	tail -n 20 "$work/core.log"
	failures=$((failures + 1))
else
	echo "ok: browser-subtle-core-host-test ($(tail -n 2 "$work/core.log" | head -n 1))"
fi

# Renders one page and counts its lines.
for page in "$root"/tests/browser-subtle/*.html; do
	name=$(basename "$page" .html)
	log=$work/$name.log
	(cd "$work" && timeout 120 "$browser" --render --settle-ms=500 --output="$name.ppm" --width=200 --height=200 "$page" >/dev/null 2>"$log")
	status=$?
	fails=$(grep -c '^console: SUBTLE FAIL ' "$log")
	passes=$(grep -c '^console: SUBTLE PASS ' "$log")
	done=$(grep -c '^console: SUBTLE DONE' "$log")
	if [ $status -ne 0 ] || [ "$fails" -ne 0 ] || [ "$done" -ne 1 ] || [ "$passes" -eq 0 ]; then
		echo "FAIL: $name (status $status, $passes passed, $fails failed, done $done)"
		grep '^console: SUBTLE FAIL ' "$log" | head -20
		failures=$((failures + 1))
	else
		echo "ok: $name ($passes checks)"
	fi
done

if [ $failures -eq 0 ]; then
	echo "browser-subtle-host-test: PASS"
	exit 0
fi
echo "browser-subtle-host-test: FAIL"
exit 1
