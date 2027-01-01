#!/bin/sh
# Checks the line break at the end of pre-formatted text in
# Selection.toString(): left out where the selection ends with the block, and
# kept where the block goes on after it.
# Last line: browser-selection-pre-end-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-pre-end-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-selection-pre-end}
name=browser-selection-pre-end-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>selection at the end of pre-formatted text</title>
<div id="root"></div>
<script>
var failed = 0;
function check(label, html, expected) {
	var s = getSelection(), got;
	root.innerHTML = html;
	s.removeAllRanges();
	s.selectAllChildren(root);
	got = s.toString();
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}
function at(label, html, start, end, expected) {
	var s = getSelection(), text, got;
	root.innerHTML = html;
	text = root.querySelector('pre').firstChild;
	s.setBaseAndExtent(text, start, text, end);
	got = s.toString();
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}
// What a page's button that copies a block of code selects.
function code(label, html, expected) {
	var s = getSelection(), got;
	root.innerHTML = html;
	s.selectAllChildren(root.querySelector('code'));
	got = s.toString();
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}

check('pre', '<pre>a\nb\n</pre>', 'a\nb');
check('pre-code', '<pre><code>a\nb\n</code></pre>', 'a\nb');
code('code', '<p>x</p><pre><code>a\nb\n</code></pre><p>y</p>', 'a\nb');
code('code-spans', '<pre><code><span>a</span>\n<span>b</span>\n</code></pre><p>y</p>', 'a\nb');
code('code-two-breaks', '<pre><code>a\nb\n\n</code></pre><p>y</p>', 'a\nb\n');
at('text-end', '<pre>a\nb\n</pre><p>y</p>', 0, 4, 'a\nb');

// The block goes on.
at('line', '<pre>a\nb\n</pre>', 0, 2, 'a\n');
at('line-before-blank', '<pre>a\n\nb</pre>', 0, 2, 'a\n');
code('code-before-text', '<pre><code>a\n</code>b</pre>', 'a\n');
check('pre-then-paragraph', '<pre>a\nb\n</pre><p>c</p>', 'a\nb\nc');
check('no-break', '<pre>a\nb</pre>', 'a\nb');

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
