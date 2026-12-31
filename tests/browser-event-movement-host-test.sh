#!/bin/sh
# Checks MouseEvent.movementX/movementY of the user's pointer: a mousemove
# and its pointermove tell how far the pointer went since the move before
# (0 for the first), in the page and in an iframe; presses, releases, clicks
# and the boundary events tell 0, and a press does not move where the next
# move is measured from; a finger's moves are measured from its own moves; in
# a scaled view the moves add up to the change of clientX.
# Last line: browser-event-movement-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-event-movement-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-event-movement-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-event-movement.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>movement</title>
<style>body { margin: 0; }
#pad { position: absolute; left: 200px; top: 0; width: 120px; height: 90px; touch-action: none; }
iframe { position: absolute; left: 30px; top: 100px; width: 300px; height: 150px; border: 0; }</style>
<body><div id="pad"></div><iframe id="frame"></iframe>
<script>
var MOVES = ['pointermove', 'mousemove'];
var STILL = ['pointerdown', 'mousedown', 'pointerup', 'mouseup', 'click', 'dblclick', 'contextmenu', 'auxclick',
	'pointerover', 'pointerenter', 'pointerout', 'pointerleave', 'mouseover', 'mouseenter', 'mouseout', 'mouseleave'];
var seen = {};
function watch(name, view) {
	MOVES.forEach(function (type) {
		view.document.addEventListener(type, function (event) {
			console.log('MOVE ' + name + ' ' + type + ' ' + event.movementX + ' ' + event.movementY +
				' at ' + Math.floor(event.clientX) + ' ' + Math.floor(event.clientY));
		}, true);
	});
	STILL.forEach(function (type) {
		view.document.addEventListener(type, function (event) {
			if (event.movementX !== 0 || event.movementY !== 0) {
				console.log('NONZERO ' + name + ' ' + type + ' ' + event.movementX + ' ' + event.movementY);
			} else if (!seen[name + type]) {
				seen[name + type] = 1;
				console.log('ZERO ' + name + ' ' + type);
			}
		}, true);
	});
}
var frame = document.getElementById('frame');
frame.contentDocument.body.innerHTML = '<p style="height:80px">text</p>';
watch('page', window);
watch('frame', frame.contentWindow);
</script></body>
HTML

# The mouse's moves: the first, down and right, up and left, a click in place,
# a press elsewhere with no move before it, a second button, into the iframe
# and out of it; then two fingers one after the other, and the mouse again.
steps="move:30,20;move:50,45;move:40,30;click:40,30;down:100,60;up:100,60;move:120,80"
steps="$steps;down:120,80;down:120,80,r;up:120,80,r;up:120,80"
steps="$steps;move:60,90;move:70,130;move:75,135;move:50,50"
steps="$steps;touch:1,220,20,down;touch:1,230,25,move;touch:1,245,40,move;touch:1,245,40,up"
steps="$steps;touch:2,250,50,down;touch:2,255,55,move;touch:2,260,58,move;touch:2,260,58,up"
steps="$steps;move:52,53"
timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "--steps=$steps" \
	"$work/test.html" > "$work/out.txt" 2>&1

# The place in the iframe is told from the iframe's corner (30, 100).
cat > "$work/want.txt" <<'WANT'
MOVE page pointermove 0 0 at 30 20
MOVE page mousemove 0 0 at 30 20
MOVE page pointermove 20 25 at 50 45
MOVE page mousemove 20 25 at 50 45
MOVE page pointermove -10 -15 at 40 30
MOVE page mousemove -10 -15 at 40 30
MOVE page pointermove 0 0 at 40 30
MOVE page mousemove 0 0 at 40 30
MOVE page pointermove 80 50 at 120 80
MOVE page mousemove 80 50 at 120 80
MOVE page pointermove 0 0 at 120 80
MOVE page pointermove 0 0 at 120 80
MOVE page pointermove -60 10 at 60 90
MOVE page mousemove -60 10 at 60 90
MOVE frame pointermove 10 40 at 40 30
MOVE frame mousemove 10 40 at 40 30
MOVE frame pointermove 5 5 at 45 35
MOVE frame mousemove 5 5 at 45 35
MOVE page pointermove -25 -85 at 50 50
MOVE page mousemove -25 -85 at 50 50
MOVE page pointermove 0 0 at 230 25
MOVE page pointermove 15 15 at 245 40
MOVE page pointermove 0 0 at 255 55
MOVE page pointermove 5 3 at 260 58
MOVE page pointermove 2 3 at 52 53
MOVE page mousemove 2 3 at 52 53
WANT

# A scaled view: the places are whole CSS pixels of 10, 11, 13, 16, 17 and 10
# device pixels, and each move tells the step between them.
timeout 60 "$browser" --run --settle-ms=300 --width=600 --height=450 --device-scale=1.5 \
	"--steps=move:10,10;move:11,11;move:13,13;move:16,16;move:17,17;move:10,10" \
	"$work/test.html" > "$work/scaled.txt" 2>&1
cat > "$work/scaled-want.txt" <<'WANT'
MOVE page pointermove 0 0 at 6 6
MOVE page mousemove 0 0 at 6 6
MOVE page pointermove 1 1 at 7 7
MOVE page mousemove 1 1 at 7 7
MOVE page pointermove 1 1 at 8 8
MOVE page mousemove 1 1 at 8 8
MOVE page pointermove 2 2 at 10 10
MOVE page mousemove 2 2 at 10 10
MOVE page pointermove 1 1 at 11 11
MOVE page mousemove 1 1 at 11 11
MOVE page pointermove -5 -5 at 6 6
MOVE page mousemove -5 -5 at 6 6
WANT

failed=0
grep '^MOVE' "$work/out.txt" > "$work/got.txt"
diff "$work/want.txt" "$work/got.txt" || failed=1
grep '^MOVE' "$work/scaled.txt" > "$work/scaled-got.txt"
diff "$work/scaled-want.txt" "$work/scaled-got.txt" || failed=1
grep '^NONZERO' "$work/out.txt" "$work/scaled.txt" && failed=1
for type in pointerdown mousedown pointerup mouseup click contextmenu pointerover pointerenter mouseover mouseenter; do
	grep -q "^ZERO page $type\$" "$work/out.txt" || { echo "missing: page $type"; failed=1; }
done
for type in mouseover mouseenter pointerover pointerenter; do
	grep -q "^ZERO frame $type\$" "$work/out.txt" || { echo "missing: frame $type"; failed=1; }
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
