#!/bin/sh
# Checks that a key that scrolls starts at what the person pressed last while nothing has the focus: the scroller
# around it moves, the page once that one is at its end or what was pressed is gone, and an element that has the
# focus goes before the press.  The places expected are what Chromium does with the same presses and keys.
# Last line: browser-key-scroll-press-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-key-scroll-press-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-key-scroll-press}
name=browser-key-scroll-press-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A scroller 200px high over 600px of text at the top of a page that scrolls too, and what the letters do to it.
cat > "$work/inner.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>scroller</title>
<style>body { margin: 0; height: 3000px; font: 16px/20px sans-serif } #s { width: 200px; height: 200px; overflow: auto }
#t { height: 600px } button { position: fixed; left: 300px; top: 0 }</style>
<div id="s"><div id="t"><span id="x">some text</span></div></div><button id="b">button</button>
<script>
var s = document.getElementById('s'), x = document.getElementById('x'), b = document.getElementById('b');
addEventListener('keydown', function (e) {
	if (e.key === 'r') x.remove();
	if (e.key === 'h') x.style.display = 'none';
	if (e.key === 'f') b.focus();
	if (e.key === 'u') b.blur();
});
addEventListener('keyup', function (e) {
	var key = e.key === ' ' ? 'Space' : e.key;
	setTimeout(function () { console.log(key + ' ' + s.scrollTop + ' ' + scrollY); }, 0);
});
</script>
HTML
cat > "$work/frame.html" <<'HTML'
<!DOCTYPE html><title>frame</title><body style="margin:0;height:3000px"><iframe src="inner.html" style="border:0;width:480px;height:300px"></iframe>
HTML

# Presses a point of a page, gives it keys, and compares the places it says (the scroller's, the page's) with the lines expected.
failed=0
check() {
	timeout 60 "$browser" --run --settle-ms=300 --width=480 --height=360 --click="$3" --key="$4" "$work/$2.html" > "$work/$1.out" 2>&1 ||
		{ echo "FAIL $1 (exit)"; failed=1; }
	printf '%s\n' "$5" | tr ',' '\n' > "$work/$1.expected"
	if diff "$work/$1.expected" "$work/$1.out"; then echo "PASS $1"; else echo "FAIL $1"; failed=1; fi
}
check keys inner 30,10 ArrowDown,PageDown,ArrowUp,Home,End 'ArrowDown 40 0,PageDown 215 0,ArrowUp 175 0,Home 0 0,End 400 0'
check end inner 30,10 End,ArrowDown,Home,Home 'End 400 0,ArrowDown 400 40,Home 0 40,Home 0 0'
check outside inner 30,300 ArrowDown 'ArrowDown 0 40'
check removed inner 30,10 ArrowDown,r,ArrowDown 'ArrowDown 40 0,r 40 0,ArrowDown 40 40'
check hidden inner 30,10 ArrowDown,h,ArrowDown 'ArrowDown 40 0,h 40 0,ArrowDown 40 40'
check focus inner 30,10 ArrowDown,f,ArrowDown,u,ArrowDown 'ArrowDown 40 0,f 40 0,ArrowDown 40 40,u 40 40,ArrowDown 80 40'
check frame frame 30,10 ArrowDown,PageDown 'ArrowDown 40 0,PageDown 215 0'

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
