#!/bin/sh
# Checks where Selection.modify() stops by words (marks apart from letters,
# numbers with their dots and commas, Japanese by kind of character, its marks
# with what they join) and by the line breaks of pre-formatted text
# (paragraphboundary).
# Last line: browser-selection-modify-units-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-modify-units-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-selection-modify-units}
name=browser-selection-modify-units-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>selection modify units</title>
<p id="marks">foo.bar foo-bar foo_bar x</p>
<p id="numbers">don't 1,234.5 a@b.c x</p>
<p id="japanese">東京に行きました。Hello世界です</p>
<p id="kana">ﾊﾞｽに乗る</p>
<p id="decomposed">&#x306F;&#x304B;&#x3099;&#x304D;</p>
<p id="variant">&#x845B;&#xE0100;&#x57CE;&#x5E02;</p>
<pre id="pre">one two
three four
five</pre>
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
function moves(id, direction) {
	var text = document.getElementById(id).firstChild, out = [], i;
	sel.collapse(text, direction === 'forward' ? 0 : text.data.length);
	for (i = 0; i < 30; i++) {
		sel.modify('move', direction, 'word');
		if (sel.focusNode !== text || (out.length && out[out.length - 1] === sel.focusOffset))
			break;
		out.push(sel.focusOffset);
	}
	return out.join(' ');
}
check('marks-forward', moves('marks', 'forward'), '3 4 7 11 12 15 23 25');
check('marks-backward', moves('marks', 'backward'), '24 16 12 11 8 4 3 0');
check('numbers-forward', moves('numbers', 'forward'), '5 13 15 16 17 18 19 21');
check('numbers-backward', moves('numbers', 'backward'), '20 18 17 16 15 14 6 0');
check('japanese-forward', moves('japanese', 'forward'), '2 3 4 8 9 14 16 18');
check('japanese-backward', moves('japanese', 'backward'), '16 14 9 8 4 3 2 0');
check('kana-forward', moves('kana', 'forward'), '3 4 5 6');
// A voiced mark on its own stays with its kana; a variation selector with its Han character.
check('decomposed-forward', moves('decomposed', 'forward'), '4');
check('variant-forward', moves('variant', 'forward'), '5');

var pre = document.getElementById('pre').firstChild;
function edge(offset, direction) {
	sel.collapse(pre, offset);
	sel.modify('move', direction, 'paragraphboundary');
	return sel.focusOffset;
}
var starts = [0, 0, 0, 8, 8, 8, 19, 19, 19], ends = [7, 7, 7, 18, 18, 18, 23, 23, 23];
[0, 3, 7, 8, 10, 18, 19, 21, 23].forEach(function (offset, i) {
	check('line-start-' + offset, edge(offset, 'backward'), starts[i]);
	check('line-end-' + offset, edge(offset, 'forward'), ends[i]);
});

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
