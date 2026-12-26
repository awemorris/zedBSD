#!/bin/sh
# Checks that Selection.toString() preserves rendered leading/trailing spaces
# when a selection starts or ends mid-line, while still collapsing unrendered
# line-edge spaces, preserving newline counts between blocks, and leaving
# HTMLElement.innerText unchanged.
# Last line: browser-selection-edge-space-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-edge-space-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-selection-edge-space}
name=browser-selection-edge-space-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>selection edge spaces</title>
<p id="s1">one two three</p>
<p id="q">a <b>b</b> c </p>
<p id="pad">   hello   </p>
<p id="dbl">a  b</p>
<p id="brp">a<br> b</p>
<div id="blocks"><p id="p1">first </p><p id="p2"> second</p></div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}

var sel = getSelection();
function pick(sn, so, en, eo) {
	sel.setBaseAndExtent(sn, so, en, eo);
	return String(sel);
}

// Mid-text selections with leading/trailing rendered spaces.
var n1 = document.getElementById('s1').firstChild;
check('mid-both', pick(n1, 3, n1, 8), ' two ');
check('mid-tail', pick(n1, 0, n1, 4), 'one ');
check('mid-head', pick(n1, 3, n1, 7), ' two');

// Across inline elements and trailing unrendered space at end of block.
var q = document.getElementById('q');
var qn = q.childNodes;
check('inline-whole', pick(q, 0, q, 3), 'a b c');
check('inline-space-only-1', pick(qn[0], 1, qn[0], 2), ' ');
check('inline-lead-and-unrendered-tail', pick(qn[2], 0, qn[2], 3), ' c');
check('inline-cross-tail-space', pick(qn[0], 0, qn[1].firstChild, 0), 'a ');
check('inline-cross-space-only', pick(qn[1].firstChild, 1, qn[2], 1), ' ');

// Unrendered line-edge spaces must still be dropped.
var pad = document.getElementById('pad').firstChild;
check('unrendered-leading', pick(pad, 0, pad, 3), '');
check('unrendered-trailing', pick(pad, 8, pad, 11), '');

// Second collapsed space in a run must still be dropped.
var dbl = document.getElementById('dbl').firstChild;
check('collapsed-second-space', pick(dbl, 2, dbl, 3), '');

// Space immediately after <br> is unrendered at line start.
var brp = document.getElementById('brp');
check('after-br-space', pick(brp.childNodes[2], 0, brp.childNodes[2], 2), 'b');

// Newline count between paragraphs and innerText must be unchanged.
var blocks = document.getElementById('blocks');
check('two-paragraphs-sel', pick(blocks, 0, blocks, 2), 'first\n\nsecond');
check('innerText-q', q.innerText, 'a b c');
check('innerText-blocks', blocks.innerText, 'first\n\nsecond');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
