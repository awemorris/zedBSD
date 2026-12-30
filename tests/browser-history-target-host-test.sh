#!/bin/sh
# Checks which element :target matches as the history of a document moves
# among its fragments: the one the entry's fragment names, and none when the
# entry has no fragment; pushState and replaceState leave it as it was.
# Last line: browser-history-target-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-history-target-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-history-target}
name=browser-history-target-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>p { height: 2000px; color: rgb(0, 0, 0); } p:target { color: rgb(255, 0, 0); }</style>
<p id="a">a<p id="b">b
<script>
var steps = [];
function now(label) {
	var t = document.querySelector(':target');
	var red = Array.from(document.querySelectorAll('p')).filter(function (p) { return getComputedStyle(p).color === 'rgb(255, 0, 0)'; });
	console.log('CASE ' + label + ' ' + (t ? t.id : '-') + ' ' + (red.map(function (p) { return p.id; }).join() || '-'));
}
function step(label, move, moved) { steps.push([label, move, moved]); }
function next() {
	var one = steps.shift();
	if (!one) return;
	if (one[2]) {
		addEventListener('popstate', function () { setTimeout(function () { now(one[0]); next(); }, 0); }, { once: true });
		one[1]();
	} else {
		one[1]();
		now(one[0]);
		setTimeout(next, 0);
	}
}
addEventListener('load', function () {
	setTimeout(function () {
		step('hash-a', function () { location.hash = 'a'; });
		step('hash-b', function () { location.hash = 'b'; });
		step('push', function () { history.pushState(0, '', '#a'); });
		step('back-b', function () { history.back(); }, true);
		step('back-a', function () { history.back(); }, true);
		step('manual', function () { history.scrollRestoration = 'manual'; });
		step('back-none', function () { history.back(); }, true);
		step('forward-a', function () { history.forward(); }, true);
		step('replace', function () { history.replaceState(0, '', '#nothing'); });
		step('empty', function () { location.hash = ''; });
		next();
	}, 0);
});
</script>
HTML

timeout 60 "$browser" --run --settle-ms=2000 "$work/test.html" < /dev/null > "$work/run.txt" 2>&1
grep -a -o 'CASE .*' "$work/run.txt" | sort -u > "$work/got"
sort > "$work/want" <<'WANT'
CASE hash-a a a
CASE hash-b b b
CASE push b b
CASE back-b b b
CASE back-a a a
CASE manual a a
CASE back-none - -
CASE forward-a a a
CASE replace a a
CASE empty - -
WANT
if diff "$work/want" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
