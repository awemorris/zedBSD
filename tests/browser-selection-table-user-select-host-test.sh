#!/bin/sh
# Checks Selection.toString() and innerText for tables with user-select: none
# cells/rows/tables and empty cells/rows, including dynamic style changes and
# prototype tamper resistance.
# Last line: browser-selection-table-user-select-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-table-user-select-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-selection-table-user-select.XXXXXX")}
name=browser-selection-table-user-select-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>table user-select selection</title>
<div id="root"></div>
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
function sel(html) {
	root.innerHTML = html;
	var s = getSelection();
	s.removeAllRanges();
	s.selectAllChildren(root);
	return s.toString();
}

check('cell-row-none', sel('<table><tr><td>A<td style="user-select:none">B<td>C</tr><tr style="user-select:none"><td>D</tr><tr><td>E</tr></table>') === 'A\tC\nE',
	JSON.stringify(sel('<table><tr><td>A<td style="user-select:none">B<td>C</tr><tr style="user-select:none"><td>D</tr><tr><td>E</tr></table>')));
check('all-none', sel('<table style="user-select:none"><tr><td>A<td>B</tr></table>x') === 'x',
	JSON.stringify(sel('<table style="user-select:none"><tr><td>A<td>B</tr></table>x')));
check('first-last-none', sel('<table><tr><td style="user-select:none">A<td>B</tr><tr><td>C<td style="user-select:none">D</tr></table>') === 'B\nC',
	JSON.stringify(sel('<table><tr><td style="user-select:none">A<td>B</tr><tr><td>C<td style="user-select:none">D</tr></table>')));
check('empty-cells', sel('<table><tr><td>A<td><td>B</tr><tr><td><td><td></tr><tr><td>C</tr></table>') === 'A\t\tB\nC',
	JSON.stringify(sel('<table><tr><td>A<td><td>B</tr><tr><td><td><td></tr><tr><td>C</tr></table>')));
check('empty-cells-innerText-control', root.innerText === 'A\t\tB\n\t\t\nC', JSON.stringify(root.innerText));
check('plain-control', sel('<table><tr><td>A<td>B</tr><tr><td>C<td>D</tr></table>z') === 'A\tB\nC\tD\nz',
	JSON.stringify(sel('<table><tr><td>A<td>B</tr><tr><td>C<td>D</tr></table>z')));

// Dynamic style change after initial layout.
root.innerHTML = '<table><tr><td>A<td id="mid">B<td>C</tr></table>';
var s = getSelection();
s.removeAllRanges();
s.selectAllChildren(root);
var before = s.toString();
document.getElementById('mid').style.userSelect = 'none';
s.removeAllRanges();
s.selectAllChildren(root);
var after = s.toString();
check('dynamic-user-select', before === 'A\tB\tC' && after === 'A\tC', JSON.stringify(before) + ' -> ' + JSON.stringify(after));

// Tampered Array.prototype.map/join does not break table selection.
var origMap = Array.prototype.map;
var origJoin = Array.prototype.join;
Array.prototype.map = function () { throw new Error('tampered map'); };
Array.prototype.join = function () { throw new Error('tampered join'); };
s.removeAllRanges();
s.selectAllChildren(root);
var tVal = s.toString();
Array.prototype.map = origMap;
Array.prototype.join = origJoin;
check('tamper-safe', tVal === 'A\tC', JSON.stringify(tVal));

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=600 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
