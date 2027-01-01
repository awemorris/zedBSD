#!/bin/sh
# Checks the caret's rectangle at a place between the content of a line and a
# block after it: at the end of that line, and not in the block.  After a line
# break, and between two blocks, it is at the start of what comes next.
# Last line: browser-caret-line-before-block-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-caret-line-before-block-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-caret-line-before-block}
name=browser-caret-line-before-block-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# CaretPosition tells where the caret is drawn; the place asked for is the one given, whatever the point is.
cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>caret line before block</title>
<style>body { margin: 0; font: 16px/20px monospace } img { width: 20px; height: 20px }</style>
<div id="h"></div>
<script>
var h = document.getElementById('h');
var chip = '<span contenteditable="false">@jo</span>';
// The markup, the child of the host the caret goes before, and the line of 20 pixels it is drawn on.
var cases = [
	['image', 'ab<img><div>cd</div>', 2, 0],
	['image and white space', 'ab<img>\n<div>cd</div>', 2, 0],
	['after the white space', 'ab<img>\n<div>cd</div>', 3, 0],
	['chip', 'ab' + chip + '<div>cd</div>', 2, 0],
	['text', 'ab<div>cd</div>', 1, 0],
	['bold', '<b>ab</b><div>cd</div>', 1, 0],
	['rule', 'ab<hr>cd', 1, 0],
	['break', 'ab<br><div>cd</div>', 2, 1],
	['bold break', '<b>ab<br></b><div>cd</div>', 1, 1],
	['blocks', '<div>ab</div><div>cd</div>', 1, 1],
	['block and image', '<div>ab</div><img>', 1, 1],
	['float', 'ab<div style="float: left">x</div>cd', 1, 0],
	['start', '<div>ab</div>', 0, 0]
];
function line(offset) {
	var position = document.caretPositionFromPoint(1, 1);
	var rect = Object.getPrototypeOf(position).getClientRect.call({ _node: h, _offset: offset });
	return Math.floor((rect.top + rect.height / 2) / 20);
}
cases.forEach(function (c) {
	var got;
	h.innerHTML = c[1];
	got = line(c[2]);
	console.log((got === c[3] ? 'PASS ' : 'FAIL ') + c[0] + ' line ' + got + ', expected ' + c[3]);
});
console.log('DONE');
</script>
HTML
timeout 60 "$browser" --run --settle-ms=300 --width=480 --height=360 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL) ' "$work/test.out"
if grep -q '^DONE' "$work/test.out" && ! grep -q '^FAIL' "$work/test.out"; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
