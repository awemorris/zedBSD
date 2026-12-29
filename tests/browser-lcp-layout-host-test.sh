#!/bin/sh
# Checks that observing largest-contentful-paint does not force layouts of its
# own on a page that changes: a change made after a frame and before the
# measure is left to the next frame's layout, and the entries stay the same.
# Last line: browser-lcp-layout-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-lcp-layout-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-lcp-layout.XXXXXX")}
name=browser-lcp-layout-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Each turn changes the text; then, after the next frame, changes it before the
# measure's own timer and again after it, ahead of the frame that follows.
write() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><body><p id="big">The largest block of text on this page, which stays where it is.</p><div id="log"></div>
<script>
var n = 0, got = [];
if ($2) new PerformanceObserver(function (list) {
	for (var e of list.getEntries())
		got.push(e.element && e.element.id);
}).observe({ type: 'largest-contentful-paint', buffered: true });
var timer = setInterval(function () {
	requestAnimationFrame(function () {
		setTimeout(function () {
			log.textContent = 'after ' + n;
			requestAnimationFrame(function () {});
		}, 0);
		setTimeout(function () { log.textContent = 'later ' + n; }, 5);
	});
	log.textContent = 'tick ' + n;
	if (++n == 20) {
		clearInterval(timer);
		setTimeout(function () { console.log('ENTRIES ' + got.join()); }, 1000);
	}
}, 100);
</script>
HTML
}
write observed true
write plain false

layouts() {
	timeout 120 "$browser" --run --stats --settle-ms=5000 "$work/$1.html" > "$work/out-$1" 2>&1
	grep -o 'layout\.count=[0-9]*' "$work/out-$1" | tail -n 1 | sed 's/.*=//'
}
observed=$(layouts observed)
plain=$(layouts plain)
echo "layouts observed: ${observed:-none}, plain: ${plain:-none}"

failed=0
if [ -z "$observed" ] || [ -z "$plain" ]; then
	echo "FAIL no layout count"
	failed=1
elif [ "$observed" -gt $(( plain + 4 )) ]; then
	echo "FAIL the observer forced layouts"
	failed=1
fi
if ! grep -q '^ENTRIES big$' "$work/out-observed"; then
	echo "FAIL entries: $(grep '^ENTRIES' "$work/out-observed")"
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
