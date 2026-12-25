#!/bin/sh
# Checks Backspace deletion across table cells (preserving intermediate cells
# as empty, handling colspan/th/multi-row/caption) while preserving non-target
# cases (whole-table deletion, single-cell deletion, multi-paragraph deletion)
# and resisting prototype tampering.
# Last line: browser-editing-table-cell-delete-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-table-cell-delete-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-editing-table-cell-delete.XXXXXX")}
name=browser-editing-table-cell-delete-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>editing table cell delete</title>
<div id="ed" contenteditable></div>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}
var cases = [
	['row', '<table><tr><td>Aa<td>B<td>Cc</table>', function (s) { var t = ed.querySelectorAll('td'); s.setBaseAndExtent(t[0].firstChild, 1, t[2].firstChild, 1); }, '<table><tbody><tr><td>A</td><td></td><td>c</td></tr></tbody></table>', '#text1'],
	['rows', '<table><tbody><tr><td>Aa<td>B<tr><td>C<td>Dd</table>', function (s) { var t = ed.querySelectorAll('td'); s.setBaseAndExtent(t[0].firstChild, 1, t[3].firstChild, 1); }, '<table><tbody><tr><td>A</td><td></td></tr><tr><td></td><td>d</td></tr></tbody></table>', '#text1'],
	['colspan', '<table><tr><td colspan="2">Aa<td>B<td>Cc</table>', function (s) { var t = ed.querySelectorAll('td'); s.setBaseAndExtent(t[0].firstChild, 1, t[2].firstChild, 1); }, '<table><tbody><tr><td colspan="2">A</td><td></td><td>c</td></tr></tbody></table>', '#text1'],
	['th', '<table><tr><th>Aa<th>B<th>Cc</table>', function (s) { var t = ed.querySelectorAll('th'); s.setBaseAndExtent(t[0].firstChild, 1, t[2].firstChild, 1); }, '<table><tbody><tr><th>A</th><th></th><th>c</th></tr></tbody></table>', '#text1'],
	['midrow', '<table><tbody><tr><td>Aa<td>B<tr><td>C<td>D<tr><td>E<td>Ff</table>', function (s) { var t = ed.querySelectorAll('td'); s.setBaseAndExtent(t[0].firstChild, 1, t[5].firstChild, 1); }, '<table><tbody><tr><td>A</td><td></td></tr><tr><td></td><td>f</td></tr></tbody></table>', '#text1'],
	['caption', '<table><caption>Cap</caption><tr><td>Aa<td>B</table>', function (s) { var c = ed.querySelector('caption'), t = ed.querySelectorAll('td'); s.setBaseAndExtent(c.firstChild, 1, t[0].firstChild, 1); }, '<table><caption>C</caption><tbody><tr><td>a</td><td>B</td></tr></tbody></table>', '#text1'],
	// 3 negative / non-target guard cases:
	['neg-all', 'p<table><tr><td>Aa<td>B</table>q', function (s) { s.setBaseAndExtent(ed.firstChild, 1, ed.lastChild, 0); }, 'pq', '#text1'],
	['neg-one-cell', '<table><tr><td>Aa<td>B</table>', function (s) { var t = ed.querySelector('td'); s.setBaseAndExtent(t.firstChild, 0, t.firstChild, 2); }, '<table><tbody><tr><td><br></td><td>B</td></tr></tbody></table>', 'TD0'],
	['neg-para', '<p>Aa</p><p>B</p><p>Cc</p>', function (s) { var p = ed.querySelectorAll('p'); s.setBaseAndExtent(p[0].firstChild, 1, p[2].firstChild, 1); }, '<p>Ac</p>', '#text1']
];
var idx = 0;
var origMap = Array.prototype.map;
var origSlice = String.prototype.slice;
function setup() {
	if (idx >= cases.length) {
		console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
		return;
	}
	ed.innerHTML = cases[idx][1];
	ed.focus();
	cases[idx][2](getSelection());
	if (cases[idx][0] === 'row') {
		Array.prototype.map = function () { throw new Error('tampered map'); };
		String.prototype.slice = function () { throw new Error('tampered slice'); };
	}
}
ed.addEventListener('keyup', function () {
	if (cases[idx][0] === 'row') {
		Array.prototype.map = origMap;
		String.prototype.slice = origSlice;
	}
	var s = getSelection();
	var caret = s.rangeCount ? s.anchorNode.nodeName + s.anchorOffset : 'none';
	check(cases[idx][0], ed.innerHTML === cases[idx][3] && caret === cases[idx][4],
		'got ' + ed.innerHTML + ' ' + caret + ' expected ' + cases[idx][3] + ' ' + cases[idx][4]);
	idx++;
	setup();
});
setup();
</script>
HTML

timeout 60 "$browser" --run --settle-ms=600 --key=Backspace,Backspace,Backspace,Backspace,Backspace,Backspace,Backspace,Backspace,Backspace --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
