#!/bin/sh
# Checks document.caretPositionFromPoint() over an inline svg: the character of
# the text under the point or nearest to it, and the start of a shape.
# Last line: browser-svg-caret-point-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-caret-point-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-caret-point}
name=browser-svg-caret-point-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat >"$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>caret point in an svg</title>
<style>*{margin:0}svg{display:block;font:16px monospace}</style>
<svg width=600 height=200>
<text id=plain x=10 y=30>alpha beta</text>
<text id=folded x=10 y=60>   two   <tspan id=red>words</tspan></text>
<text id=turned transform="translate(300,20) rotate(90)">turned</text>
<rect id=box x=10 y=100 width=100 height=50 /><text id=label x=40 y=130>on</text>
</svg>
<script>
var failures = 0, asked = 0;

// Checks the place at a part of the way into a character of a text.
function check(id, index, part, want) {
  var text = document.getElementById(id), a = text.getStartPositionOfChar(index), b = text.getEndPositionOfChar(index), m = text.getScreenCTM();
  var x = a.x + (b.x - a.x) * part, y = a.y - 5;
  at(id + ' ' + index + ' ' + part, m.a * x + m.c * y + m.e, m.b * x + m.d * y + m.f, want);
}

// Checks the place at a point.
function at(name, x, y, want) {
  var p = document.caretPositionFromPoint(x, y), node = p && p.offsetNode;
  var got = node ? (node.nodeType === 3 ? node.parentNode.id : '<' + node.id + '>') + '@' + p.offset : 'none';
  asked++;
  if (got === want) return;
  failures++;
  console.log('FAIL: ' + name + ': ' + got + ', not ' + want);
}

check('plain', 2, 0.25, 'plain@2');
check('plain', 2, 0.75, 'plain@3');
check('folded', 0, 0.25, 'folded@3');
check('folded', 4, 0.75, 'red@1');
check('turned', 3, 0.25, 'turned@3');
check('label', 1, 0.25, 'label@1');
at('a shape', 15, 145, '<box>@0');
at('beside every text', 10, 80, 'folded@3');
console.log('ENDED ' + asked + ' asked, ' + failures + ' failed');
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/page.html" >"$work/out.txt" 2>&1
grep 'FAIL: ' "$work/out.txt"
grep 'ENDED ' "$work/out.txt"
if grep -q 'ENDED 8 asked, 0 failed' "$work/out.txt"; then
    echo "$name: PASS"
else
    echo "$name: FAIL (see $work/out.txt)"
    exit 1
fi
