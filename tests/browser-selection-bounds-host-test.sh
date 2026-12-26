#!/bin/sh
# Checks Selection.toString() and innerText across table/block boundaries:
# empty cells, replaced-only cells (input/img), empty paragraphs, trailing <br>,
# mid-cell/mid-block range starts, nested lists, and prototype tamper safety.
# Last line: browser-selection-bounds-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-bounds-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-selection-bounds-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-selection-bounds.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Selection boundary tabs and newlines</title>
<body>
<div id="o"></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ' want ' + JSON.stringify(want));
		failed = 1;
	}
}
var o = document.getElementById('o');
function rangeText(sn, so, en, eo) {
	var s = getSelection();
	s.removeAllRanges();
	var r = document.createRange();
	r.setStart(sn, so);
	r.setEnd(en, eo);
	s.addRange(r);
	return s.toString();
}

/* 1. Table with empty cells, empty row, and surrounding paragraphs. */
o.innerHTML = '<p>pre</p><table><tr><td>a</td><td>b</td></tr><tr><td></td><td>c</td></tr><tr><td></td><td></td></tr><tr><td>d</td><td></td></tr></table><p>post</p>';
var pPre = o.firstChild;
var tds = o.getElementsByTagName('td');
check('p-to-cell0-start', rangeText(o, 0, tds[0], 0), 'pre\n\n');
check('p-to-cell0-end', rangeText(o, 0, tds[0], 1), 'pre\n\na');
check('p-end-to-cell0-start', rangeText(pPre, 1, tds[0], 0), '\n');
check('p-end-to-cell0-end', rangeText(pPre, 1, tds[0], 1), '\na');
check('cell0-end-to-cell1-start', rangeText(tds[0], 1, tds[1], 0), '\t');
check('cell0-end-to-cell1-end', rangeText(tds[0], 1, tds[1], 1), '\tb');
check('empty-leading-cell-skipped', rangeText(o, 0, tds[3], 1), 'pre\n\na\tb\nc');
check('full-table-to-post', rangeText(o, 0, o, o.childNodes.length), 'pre\n\na\tb\nc\nd\t\npost');

/* 2. Trailing collapsible space trimmed before tab in innerText and Selection.toString(). */
o.innerHTML = '<table><tr><th>H</th><th>I</th></tr><tr><td> g </td><td><p>x</p></td></tr></table>';
var tdG = o.getElementsByTagName('td')[0];
var tdX = o.getElementsByTagName('td')[1];
check('innerText-trim-before-tab', o.innerText, 'H\tI\ng\t\n\nx');
check('sel-trim-before-tab', rangeText(o, 0, tdX, 1), 'H\tI\ng\t\nx');
check('sel-to-p-in-cell', rangeText(o, 0, tdX, 0), 'H\tI\ng\t\n');

/* 3. Empty leading/trailing cells vs starting inside an empty cell. */
o.innerHTML = '<table><tr><td></td><td></td><td>c</td></tr></table>text<table><tr><td>e</td><td></td><td></td></tr></table>';
var t2 = o.getElementsByTagName('td');
check('neg1-empty-leading-cells-from-outside', rangeText(o, 0, t2[2], 0), '');
check('empty-cells-from-inside', rangeText(t2[0], 0, t2[2], 0), '\t\t');
check('empty-trailing-cells-after-content', rangeText(o, 0, t2[5], 0), 'c\ntext\ne\t\t');

/* 4. Paragraphs with trailing <br> and empty <p><br></p>. */
o.innerHTML = '<p>one</p><p>two<br></p><p><br></p><p>three</p>';
var ps = o.getElementsByTagName('p');
check('neg2-trailing-br-inside-p', rangeText(ps[1], 0, ps[1], 2), 'two');
check('empty-p-br-boundary', rangeText(o, 0, ps[3], 0), 'one\n\ntwo\n\n\n\n');
check('p-end-across-empty-p-br', rangeText(ps[1], 2, ps[3], 0), '\n\n');

/* 5. Replaced-only cells (<input>, <img>) activate cell tab separators. */
o.innerHTML = '<table><tr><td><input value="v"></td><td><img width="9" height="9"></td><td>z</td></tr></table>';
var t7 = o.getElementsByTagName('td');
check('neg3-inside-first-replaced-cell', rangeText(o, 0, t7[0], 1), '');
check('across-two-replaced-cells', rangeText(o, 0, t7[2], 1), '\t\tz');

/* 6. Nested list with empty <li> and trailing text. */
o.innerHTML = '<ul><li>a</li><li></li><li>b<ul><li>c</li></ul></li></ul>tail';
var lis = o.getElementsByTagName('li');
check('list-full', rangeText(o, 0, o, o.childNodes.length), 'a\nb\nc\ntail');
check('list-end-to-tail', rangeText(lis[2], 2, o, o.childNodes.length), 'tail');

/* 7. Empty or unselectable start block emits no leading newline. */
o.innerHTML = '<div>x</div><p></p><div> c </div>';
check('empty-start-p', rangeText(o.children[1], 0, o.children[2].firstChild, 3), 'c');
o.innerHTML = '<div><p><span style="user-select:none">us</span><b> </b></p><div><h2>g </h2></div></div>';
check('unselectable-start-p', rangeText(o.firstChild.firstChild.firstChild.firstChild, 1, o.firstChild.children[1].firstChild.firstChild, 2), 'g');
o.innerHTML = '<p><textarea>ta</textarea></p><p>xy</p>';
check('textarea-start-p', rangeText(o.firstChild.firstChild.firstChild, 0, o.children[1].firstChild, 0), '');

/* 8. Selection ending at/after empty <br> block keeps newline. */
o.innerHTML = '<h2> f</h2><div><br></div>';
check('end-after-empty-br-div', rangeText(o.firstChild, 1, o, 2), '\n');
o.innerHTML = '<div><div><br></div><div><br></div></div>';
check('two-empty-br-divs', rangeText(o.firstChild, 0, o.firstChild, 2), '\n');

/* 9. Unselectable/empty trailing block emits no extra trailing newline. */
o.innerHTML = '<pre>k\n l</pre><div><b>d e</b><i><span inert>in</span></i></div><h2></h2>';
check('empty-trailing-h2', rangeText(o.children[1].firstChild.firstChild, 0, o.children[2], 0), 'd e');
o.innerHTML = '<div><details><summary>sm</summary><span>g </span></details></div>';
check('closed-details-end', rangeText(o.firstChild.firstChild.firstChild.firstChild, 1, o.firstChild.firstChild.children[1].firstChild, 1), 'm');

/* 10. Consecutive empty <br> blocks and empty <p><br></p> without excess newlines. */
o.innerHTML = '<div><br></div><p><br></p><div>a</div>';
check('consecutive-empty-br-p', rangeText(o, 0, o.children[2].firstChild, 1), '\n\na');

/* 11. Table cell tabs, leading space after inert, and nested tables. */
o.innerHTML = '<table><tr><td></td><td>xy</td></tr></table>';
var tr0 = o.getElementsByTagName('tr')[0];
check('tr-start-empty-cell-tab', rangeText(tr0, 0, tr0.cells[1].firstChild, 2), '\txy');
o.innerHTML = '<div><span inert>in</span> a</div>';
check('space-after-inert', rangeText(o.firstChild.childNodes[1], 0, o.firstChild.childNodes[1], 2), ' a');
o.innerHTML = '<table><tr><th><table><tr><td>a</td></tr><tr><td></td></tr></table></th></tr><tr><td>b</td></tr></table>';
check('nested-table-rows', rangeText(o, 0, o, o.childNodes.length), 'a\nb');

/* 12. innerText preserves literal preformatted tab and space before replaced inline elements. */
o.innerHTML = '<span style="white-space:pre"> r\n s\t</span> c';
check('innerText-pre-tab', o.innerText, ' r\n s\t c');
o.innerHTML = '<table><tr><td> c <img width="9" height="9"></td><td><textarea>ta</textarea> d</td></tr></table>';
check('innerText-replaced-space', o.innerText, 'c \t d');

/* 13. Prototype tamper and Object.prototype pollution safety. */
o.innerHTML = '<ul><li>a</li><li></li><li>b<ul><li>c</li></ul></li></ul>tail';
var origSlice = Array.prototype.slice;
Array.prototype.slice = function () { throw new Error('tampered'); };
Object.prototype.boundary = 9;
Object.prototype.openBoundary = 9;
Object.prototype.cellTab = true;
Object.prototype.placeholder = true;
Object.prototype.crossedBlock = true;
Object.prototype.visualOnly = true;
var tamperRes, polluteInner;
try {
	tamperRes = rangeText(o, 0, o, o.childNodes.length);
	polluteInner = o.innerText;
} finally {
	Array.prototype.slice = origSlice;
	delete Object.prototype.boundary;
	delete Object.prototype.openBoundary;
	delete Object.prototype.cellTab;
	delete Object.prototype.placeholder;
	delete Object.prototype.crossedBlock;
	delete Object.prototype.visualOnly;
}
check('tamper-safe', tamperRes, 'a\nb\nc\ntail');
check('prototype-pollute-safe', polluteInner, 'a\nb\nc\ntail');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=200 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
