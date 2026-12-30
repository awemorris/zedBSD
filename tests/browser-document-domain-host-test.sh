#!/bin/sh
# Checks document.domain of a page: the host is taken and changes nothing, any other name throws a SecurityError.
# Last line: browser-document-domain-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-document-domain-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-document-domain-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-document-domain.XXXXXX") || exit 1

# A server of the page, on a port the system chooses.
/usr/bin/python3 -I -u -m http.server 0 --bind 127.0.0.1 --directory "$root/tests/browser-document-domain" > "$work/server.log" 2>&1 &
server=$!
trap 'kill $server 2>/dev/null' EXIT
port=""
tries=0
while [ -z "$port" ] && [ $tries -lt 50 ]; do
	sleep 0.1
	port=$(sed -n 's/.*port \([0-9]*\).*/\1/p' "$work/server.log")
	tries=$((tries + 1))
done

# What the page logs.
timeout 60 "$browser" --run --threads --settle-ms=500 "http://127.0.0.1:$port/index.html" > "$work/page.log" 2>&1
grep -o 'TT .*' "$work/page.log" > "$work/page.got"
if ! diff "$root/tests/browser-document-domain/index.want" "$work/page.got"; then
	echo "browser-document-domain-host-test: FAIL ($work)"
	exit 1
fi
echo "browser-document-domain-host-test: PASS"
