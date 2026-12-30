#!/bin/sh
# Checks the flow the body gives the root element: the root is laid out with
# the body's direction, also when it is a table or narrower than the window,
# and getComputedStyle tells the root's own (CSS Writing Modes 4 section 8;
# the values were compared with Chromium's).
# Last line: browser-root-flow-computed-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-root-flow-computed-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-root-flow-computed}
name=browser-root-flow-computed-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# page LABEL HTML_ATTRIBUTES BODY_STYLE WANT: the root's computed flow, then the paragraph's and the body's left, before and after a frame.
page() {
	cat > "$work/$1.html" <<HTML
<!doctype html><html $2><body style="margin: 8px; $3"><p id="p" style="width: 50px; margin: 0; line-height: 40px">x</p><script>
function state() {
	var own = getComputedStyle(document.documentElement);
	return own.direction + ' ' + own.writingMode + ' ' + Math.round(p.getBoundingClientRect().left) + ' ' +
	    Math.round(document.body.getBoundingClientRect().left);
}
var first = state();
requestAnimationFrame(function () {
	setTimeout(function () { console.log('GOT ' + first + ' | ' + state()); }, 50);
});
</script>
HTML
	got=$(timeout 60 "$browser" --run --settle-ms=500 --width=500 --height=400 "$work/$1.html" 2>&1 | sed -n 's/^.*GOT //p')
	[ "$got" = "$4 | $4" ] && return
	echo "FAIL $1: $got (want $4 | $4)"
	failed=1
}

page plain '' 'direction: rtl' 'ltr horizontal-tb 442 8'
page table 'style="display: table"' 'direction: rtl' 'ltr horizontal-tb 442 442'
page flex 'style="display: flex"' 'direction: rtl' 'ltr horizontal-tb 442 442'
page narrow 'style="width: 300px"' 'direction: rtl' 'ltr horizontal-tb 442 208'
page own 'dir="rtl" style="width: 300px"' '' 'rtl horizontal-tb 442 208'
page vertical 'style="writing-mode: vertical-lr"' 'writing-mode: vertical-rl' 'ltr vertical-lr 442 442'

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
