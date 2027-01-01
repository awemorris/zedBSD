#!/bin/sh
# Checks which scroller a finger's or a touch pad's scroll gesture takes where overscroll-behavior keeps the scroll: a
# scroller at its end that keeps it is the gesture's, stays there, and follows a move back; the page does not move.
# One that lets the scroll go on leaves the gesture to the page.
# Last line: browser-overscroll-gesture-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-overscroll-gesture-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-overscroll-gesture}
name=browser-overscroll-gesture-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

# Makes a page of a name, a style and a body, its scrollers at their ends, and gives it two gestures that begin downwards, one
# moved down by 50 and one moved up by 120; compares whose each is, and where the scrollers and the page are after it.
check() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 0; height: 3000px }
#s { width: 200px; height: 200px; overflow: auto } .t { height: 600px } #i { width: 100px; height: 100px; overflow: auto }
iframe { border: 0; width: 200px; height: 200px } $2</style>$3<script>
addEventListener('load', function () {
	var f = document.querySelector('iframe');
	document.querySelectorAll('#s, #i').forEach(function (e) { e.scrollTop = 10000; });
	if (f)
		f.contentWindow.scrollTo(0, 10000);
});
addEventListener('keyup', function () {
	var f = document.querySelector('iframe'), places = [].map.call(document.querySelectorAll('#s, #i'), function (e) { return e.scrollTop; });
	console.log('AT ' + (f ? f.contentWindow.scrollY : places.join(' ')) + ' page ' + scrollY);
});
</script>
HTML
	for mode in '' --threads; do
		timeout 60 "$browser" --run $mode --settle-ms=300 --width=480 --height=360 \
		    "--steps=gesture:40,30,50,50;key:q;gesture:40,30,50,-120;key:q" "$work/$1.html" 2>&1 | sed -n 's/^ZRUN scroll-target [0-9]* //p; s/^AT /AT /p' > "$work/$1.out"
		printf '%s\n' "$4" > "$work/$1.expected"
		if diff "$work/$1.expected" "$work/$1.out"; then echo "PASS $1 $mode"; else echo "FAIL $1 $mode"; failed=1; fi
	done
}
text='<div class="t"></div>'
check auto '' "<div id=\"s\">$text</div>" "kind=page
AT 400 page 0
kind=page
AT 400 page 0"
check contain '#s { overscroll-behavior: contain }' "<div id=\"s\">$text</div>" "kind=inner
AT 400 page 0
kind=inner
AT 280 page 0"
check none '#s { overscroll-behavior: none }' "<div id=\"s\">$text</div>" "kind=inner
AT 400 page 0
kind=inner
AT 280 page 0"
check across '#s { overscroll-behavior-x: contain }' "<div id=\"s\">$text</div>" "kind=page
AT 400 page 0
kind=page
AT 400 page 0"
check around '#s { overscroll-behavior: contain }' "<div id=\"s\"><div id=\"i\">$text</div>$text</div>" "kind=inner
AT 500 500 page 0
kind=inner
AT 380 500 page 0"
check hidden '#s { overscroll-behavior: contain; overflow: hidden }' "<div id=\"s\">$text</div>" "kind=inner
AT 400 page 0
kind=inner
AT 400 page 0"
check frame '' '<iframe srcdoc="<style>html { overscroll-behavior: contain } body { margin: 0; height: 600px }</style>"></iframe>' "kind=inner
AT 400 page 0
kind=inner
AT 280 page 0"

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
