#!/bin/sh
# Checks Selection.toString() block boundary newline counting for suppressed
# paragraphs (user-select: none, visibility: hidden), trailing <br> in blocks,
# trailing newlines in <pre>, unchanged controls, dynamic style mutations, and
# prototype tamper resistance.
# Last line: browser-selection-block-breaks-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-block-breaks-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-selection-block-breaks.XXXXXX")}
name=browser-selection-block-breaks-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>selection block breaks</title>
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

// 1. Suppressed paragraphs add a break; display:none and suppressed div do not.
check('uselect-p', sel('<p>A</p><p style="user-select:none">X</p><p>B</p>') === 'A\n\n\nB', JSON.stringify(sel('<p>A</p><p style="user-select:none">X</p><p>B</p>')));
check('hidden-vis-p', sel('<p>A</p><p style="visibility:hidden">X</p><p>B</p>') === 'A\n\n\nB', JSON.stringify(sel('<p>A</p><p style="visibility:hidden">X</p><p>B</p>')));
check('empty-p', sel('<div>A</div><p></p><div>B</div>') === 'A\nB', JSON.stringify(sel('<div>A</div><p></p><div>B</div>')));
check('none-p-control', sel('<p>A</p><p style="display:none">X</p><p>B</p>') === 'A\n\nB', JSON.stringify(sel('<p>A</p><p style="display:none">X</p><p>B</p>')));
check('inner-none-control', sel('<p style="margin:0">A</p><div style="user-select:none"><span>X</span></div><p style="margin:0">B</p>') === 'A\n\nB',
	JSON.stringify(sel('<p style="margin:0">A</p><div style="user-select:none"><span>X</span></div><p style="margin:0">B</p>')));

// 2. Trailing <br> in blocks and empty-line <br> blocks.
check('br-blocks', sel('<div>A<br></div><div><br></div><div>B</div>') === 'A\n\nB', JSON.stringify(sel('<div>A<br></div><div><br></div><div>B</div>')));
check('br-single-trail', sel('<div>A<br></div><div>B</div>') === 'A\nB', JSON.stringify(sel('<div>A<br></div><div>B</div>')));
check('br-double-trail', sel('<div>A<br><br></div><div>B</div>') === 'A\n\nB', JSON.stringify(sel('<div>A<br><br></div><div>B</div>')));

// 3. <pre> trailing newline absorbed by block boundary.
check('pre-trail-nl', sel('<pre>a\n b\n</pre>c') === 'a\n b\nc', JSON.stringify(sel('<pre>a\n b\n</pre>c')));
check('pre-innerText-control', root.innerText === 'a\n b\n\nc', JSON.stringify(root.innerText));

// 4. Unchanged controls.
check('controls', sel('A<hr>B') === 'A\nB' && sel('<ul><li>A<li>B</ul>C') === 'A\nB\nC' && sel('<div>A</div><div></div><div>B</div>') === 'A\nB', 'control mismatch');

// 5. Dynamic JS mutation: toggling visibility:hidden on middle <p>.
root.innerHTML = '<p>A</p><p id="mid">X</p><p>B</p>';
var s = getSelection();
s.removeAllRanges();
s.selectAllChildren(root);
var before = s.toString();
document.getElementById('mid').style.visibility = 'hidden';
s.removeAllRanges();
s.selectAllChildren(root);
var after = s.toString();
check('dynamic-vis-toggle', before === 'A\n\nX\n\nB' && after === 'A\n\n\nB', JSON.stringify(before) + ' -> ' + JSON.stringify(after));

// 6. Prototype tamper safety.
var origMap = Array.prototype.map;
var origJoin = Array.prototype.join;
Array.prototype.map = function () { throw new Error('tampered map'); };
Array.prototype.join = function () { throw new Error('tampered join'); };
s.removeAllRanges();
s.selectAllChildren(root);
var tVal = s.toString();
Array.prototype.map = origMap;
Array.prototype.join = origJoin;
check('tamper-safe', tVal === 'A\n\n\nB', JSON.stringify(tVal));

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
