#!/bin/sh
# Checks where the keys that scroll go while a form control has the focus: the keys it does not take itself move the
# scroller around it first, then the document it is in (a frame's before the page), as they do from any other element.
# The places expected are what Chromium does with the same keys.
# Last line: browser-key-scroll-field-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-key-scroll-field-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-key-scroll-field}
name=browser-key-scroll-field-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# Makes a page of a name whose control is in a scroller 200px high (in) or before it (out), alone (page) or in a frame 320px high (frame), gives it keys, and compares the places after each: the scroller's, the frame's and the page's.
check() {
	inside=''
	before=''
	if [ "$2" = in ]; then inside=$4; else before=$4; fi
	body="<style>body { margin: 0; height: 3000px } #s { width: 200px; height: 200px; overflow: auto } #t { height: 600px }</style>$before<div id='s'><div id='t'>$inside</div></div><script>
var s = document.getElementById('s'), e = document.getElementById('e');
addEventListener('load', function () { e.focus({ preventScroll: true }); });
addEventListener('keyup', function (v) {
	setTimeout(function () { console.log('AT ' + (v.key === ' ' ? 'Space' : v.key) + ' ' + s.scrollTop + (top === window ? '' : ' ' + scrollY) + ' ' + top.scrollY); }, 0);
});
</script>"
	if [ "$3" = frame ]; then
		body="<style>body { margin: 0; height: 3000px } iframe { border: 0; width: 400px; height: 320px; display: block }</style><iframe srcdoc=\"<!DOCTYPE html>$body\"></iframe>"
	fi
	printf '<!DOCTYPE html><meta charset="utf-8">%s\n' "$body" > "$work/$1.html"
	timeout 60 "$browser" --run --settle-ms=300 --width=480 --height=320 --key="$5" "$work/$1.html" 2>&1 | sed -n 's/^AT //p' > "$work/$1.out"
	printf '%s\n' "$6" | tr ',' '\n' > "$work/$1.expected"
	if diff "$work/$1.expected" "$work/$1.out"; then echo "PASS $1"; else echo "FAIL $1"; failed=1; fi
}
check text in page "<input id='e' value='abc'>" PageDown,PageUp 'PageDown 175 0,PageUp 0 0'
check read-only in page "<input id='e' value='abc' readonly>" ArrowDown,End,ArrowDown 'ArrowDown 40 0,End 400 0,ArrowDown 400 40'
check box in page "<input id='e' type='checkbox'>" ArrowDown,PageDown,Home,End,PageDown 'ArrowDown 40 0,PageDown 215 0,Home 0 0,End 400 0,PageDown 400 280'
check button in page "<input id='e' type='button' value='b'>" ArrowDown,PageDown 'ArrowDown 40 0,PageDown 215 0'
check slider in page "<input id='e' type='range'>" Space 'Space 175 0'
check text-frame out frame "<input id='e' value='abc' style='position: fixed'>" PageDown,PageUp 'PageDown 0 280 0,PageUp 0 0 0'
check box-frame out frame "<input id='e' type='checkbox' style='position: fixed'>" ArrowDown,PageDown,End,ArrowDown,Home,Home 'ArrowDown 0 40 0,PageDown 0 320 0,End 0 2680 0,ArrowDown 0 2680 40,Home 0 0 40,Home 0 0 0'
check box-both in frame "<input id='e' type='checkbox'>" End,ArrowDown 'End 400 0 0,ArrowDown 400 40 0'

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
