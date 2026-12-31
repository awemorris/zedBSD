#!/bin/sh
# Checks dragging the resize grip at a corner of a box: the width and height it writes to the style, which boxes it
# resizes, the direction rtl, box-sizing and the minimum size, and that the press leaves the focus and the page hears
# the mouse.  page.want follows Chromium's behavior.
# Last line: browser-resize-grip-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-resize-grip-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
name=browser-resize-grip-host-test
browser=${BROWSER:-$PWD/build/browser-linux/bin/browser}
mkdir -p build/tmp
out=${1:-$(mktemp -d "$PWD/build/tmp/$name.XXXXXX")}
mkdir -p "$out"
cp tests/browser-resize-grip/page.html "$out/"

# The drags, each from a place by a move: the pointer goes there, the button goes down, two moves, then it goes up.
steps=
for drag in 156,66,40,30 356,66,40,30 156,166,40,30 356,166,40,30 556,66,100,-60 556,166,40,30 756,66,40,30 768,178,40,30 14,266,30,30 192,92,-300,-300; do
	IFS=, read -r x y dx dy <<DRAG
$drag
DRAG
	part="move:$x,$y;down:$x,$y;move:$((x + dx / 2)),$((y + dy / 2));move:$((x + dx)),$((y + dy));up:$((x + dx)),$((y + dy))"
	steps=${steps:+$steps;}$part
done
timeout 120 "$browser" --run --width=900 --height=400 "--steps=$steps" "$out/page.html" > "$out/log" 2>&1
sed -n 's/^.*TT /TT /p' "$out/log" > "$out/all"
grep -E '^TT ([0-9]+|cs) ' "$out/all" > "$out/got"
diff tests/browser-resize-grip/page.want "$out/got" || { echo "$name: FAIL (sizes)"; exit 1; }

# The first drag: the page hears the press and the release on the textarea, the mouse moving and each new size, and
# the grip takes neither the focus nor the selection.
sed -n '/^TT 0 /,/^TT ev mousedown b$/p' "$out/all" > "$out/first"
for event in mousedown mousemove mouseup pointerup; do
	grep -q "^TT ev $event a$" "$out/first" || { echo "$name: FAIL (no $event)"; exit 1; }
done
[ "$(grep -c '^TT ro a$' "$out/first")" -ge 2 ] || { echo "$name: FAIL (ResizeObserver)"; exit 1; }
[ "$(grep '^TT focus ' "$out/first")" = 'TT focus BODY' ] || { echo "$name: FAIL (focus)"; exit 1; }
echo "$name: PASS"
