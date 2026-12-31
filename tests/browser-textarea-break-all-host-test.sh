#!/bin/sh
# Checks where a line of word-break: break-all text ends, in a textarea and in
# a block alike: not before closing punctuation or after opening punctuation,
# not beside a non-breaking space or a quotation mark, and not between a $ or %
# and its number or letter. Where nothing else can break, overflow-wrap decides:
# normal lets the punctuation overflow, break-word (a textarea's own value)
# breaks it (CSS Text Module Level 3 sections 5.2 and 5.5; UAX #14).
# Last line: browser-textarea-break-all-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-textarea-break-all-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-textarea-break-all-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-textarea-break-all.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>textarea break-all</title>
<style>
body { margin: 0; font: 16px/20px monospace; }
textarea, div.box {
	display: block;
	font: 16px/20px monospace;
	width: 50px;
	padding: 0;
	border: 0;
	box-sizing: content-box;
	word-break: break-all;
	overflow: hidden;
}
textarea { height: 20px; resize: none; }
</style>
<div id="root"></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

/* The text, and its lines in a room of five letters under overflow-wrap: normal and break-word. */
var cases = [
	['period', 'abcde.fghi', 3, 3],
	['comma', 'abcde,fghi', 3, 3],
	['rparen', 'abcde)fghi', 3, 3],
	['lparen', 'abcd(efghi', 3, 3],
	['nbsp', 'abcd\u00a0efghi', 3, 3],
	['cjk_close', 'abcde\u3002fghi', 3, 3],
	['cjk_open', 'abcd\u300cefghi', 3, 3],
	['quote_before', 'abcde"fghi', 3, 3],
	['quote_after', 'abcd"efghi', 3, 3],
	['curly_close', 'abcde\u201dfghi', 3, 3],
	['curly_open', 'abcd\u201cefghi', 3, 3],
	['cjk_curly_open', '\u6f22\u6f22\u6f22\u201c\u6f22\u6f22', 2, 2],
	['dollar', 'abcd$efghi', 3, 3],
	['percent', 'abcde%fghi', 3, 3],
	['overflow_punct', '......', 1, 2],
	['overflow_open', '((((((', 1, 2],
	['overflow_quote', '""""""', 1, 2],
	['overflow_nbsp', 'a\u00a0\u00a0\u00a0\u00a0\u00a0\u00a0b', 1, 2],
	['overflow_after_letters', 'abcde......', 2, 3]
];

var root = document.getElementById('root');

/* The lines of a text in a block or in a textarea; an empty wrap leaves the element's own overflow-wrap. */
function lines(tag, text, wrap) {
	var element = document.createElement(tag);
	if (tag === 'div') {
		element.className = 'box';
		element.textContent = text;
	} else {
		element.value = text;
	}
	element.style.overflowWrap = wrap;
	root.appendChild(element);
	var height = tag === 'div' ? element.getBoundingClientRect().height : element.scrollHeight;
	return Math.round(height / 20);
}

for (var i = 0; i < cases.length; i++) {
	var name = cases[i][0];
	var text = cases[i][1];
	check(name + ' block normal', lines('div', text, 'normal'), cases[i][2]);
	check(name + ' block break-word', lines('div', text, 'break-word'), cases[i][3]);
	check(name + ' textarea normal', lines('textarea', text, 'normal'), cases[i][2]);
	check(name + ' textarea', lines('textarea', text, ''), cases[i][3]);
}

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=600 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
