#!/bin/sh
# Checks that a reload of the page shown (location.reload() or Ctrl+R) puts the page back where it was scrolled to,
# before its load is heard, and that a script's own scroll or history.scrollRestoration 'manual' decides otherwise.
# The places expected are what HTML and Chromium do.  Last line: browser-reload-scroll-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-reload-scroll-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-reload-scroll}
name=browser-reload-scroll-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A page 6000px high in a view 360px high.  It says where it is at its load and a while after it, counting its loads,
# and the letters scroll it, change its address and reload it.  A case adds its own script after that.
page() {
	{
		cat <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>reload</title>
<style>body { margin: 0; height: 6000px } #x { position: absolute; top: 3000px }</style>
<div id="x">fragment</div>
<script>
var n = Number(sessionStorage.getItem('n') || '0') + 1;
sessionStorage.setItem('n', n);
addEventListener('load', function () {
	console.log(n + ' load ' + scrollY + ' ' + history.scrollRestoration);
	setTimeout(function () { console.log(n + ' later ' + scrollY); }, 50);
});
addEventListener('keydown', function (e) {
	if (e.ctrlKey) return;
	if (e.key === 'a') scrollTo(0, 700);
	if (e.key === 'r') location.reload();
	if (e.key === 'f') location.hash = 'x';
	if (e.key === 'm') history.scrollRestoration = 'manual';
	if (e.key === 'b') addEventListener('beforeunload', function () { history.scrollRestoration = 'manual'; });
	if (e.key === 'h') location.href = location.pathname + '?again';
	if (e.key === 'l') { var link = document.createElement('a'); link.href = '?linked'; document.body.appendChild(link); link.click(); }
});
HTML
		printf '%s\n' "$2" '</script>'
	} > "$work/$1.html"
}

# Gives a page keys, one after the other, and compares what it says with the lines expected.  A last key that does
# nothing settles the page a reload of the script brought, so that its timer runs.
failed=0
check() {
	timeout 60 "$browser" --run --follow=8 --settle-ms=300 --width=480 --height=360 --key="$3,z" "$work/$2.html" > "$work/$1.out" 2>&1 ||
		{ echo "FAIL $1 (exit)"; failed=1; }
	printf '%s\n' "$4" | tr ',' '\n' > "$work/$1.expected"
	if diff "$work/$1.expected" "$work/$1.out"; then echo "PASS $1"; else echo "FAIL $1"; failed=1; fi
}
page plain ''
page scrolls_at_load 'if (n > 1) addEventListener("load", function () { scrollTo(0, 0); });'
page shorter 'if (n > 1) document.write("<style>body { height: 900px } #x { display: none }</style>");'

first='1 load 0 auto,1 later 0'
check reload plain a,r "$first,2 load 700 auto,2 later 700"
check key plain a,ctrl+r "$first,2 load 700 auto,2 later 700"
check manual plain a,m,r "$first,2 load 0 manual,2 later 0"
check manual_unload plain a,b,r "$first,2 load 0 manual,2 later 0"
check fragment plain f,a,r "$first,2 load 700 auto,2 later 700"
check fragment_manual plain f,a,m,r "$first,2 load 3000 manual,2 later 3000"
check script_wins scrolls_at_load a,r "$first,2 load 700 auto,2 later 0"
check clamped shorter a,r "$first,2 load 540 auto,2 later 540"
check href plain a,h "$first,2 load 0 auto,2 later 0"
check link plain a,l "$first,2 load 0 auto,2 later 0"

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
