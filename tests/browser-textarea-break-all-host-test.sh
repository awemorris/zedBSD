#!/bin/sh
# Checks that textarea with word-break: break-all respects punctuation and
# non-breaking-space line breaking prohibitions, matching block text wrapping
# (CSS Text Module Level 3 section 5.2; UAX #14).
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

var cases = [
	['period', 'abcde.fghi'],
	['comma', 'abcde,fghi'],
	['rparen', 'abcde)fghi'],
	['lparen', 'abcd(efghi'],
	['nbsp', 'abcd\u00a0efghi'],
	['cjk_close', 'abcde\u3002fghi'],
	['cjk_open', 'abcd\u300cefghi'],
	['overflow_punct', '......']
];

var root = document.getElementById('root');
for (var i = 0; i < cases.length; i++) {
	var ta = document.createElement('textarea');
	ta.value = cases[i][1];
	var dv = document.createElement('div');
	dv.className = 'box';
	dv.textContent = cases[i][1];
	root.appendChild(ta);
	root.appendChild(dv);
	var taHeight = ta.scrollHeight;
	var divHeight = Math.round(dv.getBoundingClientRect().height);
	check(cases[i][0], taHeight, divHeight);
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
