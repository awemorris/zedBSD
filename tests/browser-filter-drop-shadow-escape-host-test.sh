#!/bin/sh
# Checks that CSSOM style.filter and style attribute drop-shadow() values
# containing CSS escapes in hex and named colors are tokenized and serialized
# canonically (CSS Syntax 3 section 4.3.7, Filter Effects 1, CSSOM).
# Last line: browser-filter-drop-shadow-escape-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-filter-drop-shadow-escape-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-filter-drop-shadow-escape}
name=browser-filter-drop-shadow-escape-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>drop-shadow escape</title>
<body>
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
	['drop-shadow(#f\\30 0 1px 1px)', 'drop-shadow(rgb(255, 0, 0) 1px 1px)', 'drop-shadow(rgb(255, 0, 0) 1px 1px 0px)'],
	['drop-shadow(1px 1px #\\66 00)', 'drop-shadow(rgb(255, 0, 0) 1px 1px)', 'drop-shadow(rgb(255, 0, 0) 1px 1px 0px)'],
	['drop-shadow(#\\72 ed 1px 1px)', '', 'none'],
	['drop-shadow(\\72 ed 1px 1px)', 'drop-shadow(red 1px 1px)', 'drop-shadow(rgb(255, 0, 0) 1px 1px 0px)'],
	['drop-shadow(1px 1px 2px #\\30 0ff00)', 'drop-shadow(rgb(0, 255, 0) 1px 1px 2px)', 'drop-shadow(rgb(0, 255, 0) 1px 1px 2px)'],
	['blur(0) hue-rotate(0) opacity(100%) drop-shadow(0 2px #0f0)', 'blur(0px) hue-rotate(0deg) opacity(100%) drop-shadow(rgb(0, 255, 0) 0px 2px)', 'blur(0px) hue-rotate(0deg) opacity(1) drop-shadow(rgb(0, 255, 0) 0px 2px 0px)']
];
for (var i = 0; i < cases.length; i++) {
	var e = document.createElement('p');
	document.body.append(e);
	e.style.filter = cases[i][0];
	check('cssom-spec-' + i, e.style.filter, cases[i][1]);
	check('cssom-comp-' + i, getComputedStyle(e).filter, cases[i][2]);
	e.setAttribute('style', 'filter:' + cases[i][0]);
	check('attr-spec-' + i, e.style.filter, cases[i][1]);
	check('attr-comp-' + i, getComputedStyle(e).filter, cases[i][2]);
}

var p = document.createElement('p');
document.body.append(p);
p.style.boxShadow = '#f\\30 0 1px 1px';
check('boxShadow', p.style.boxShadow + ' | ' + getComputedStyle(p).boxShadow, 'rgb(255, 0, 0) 1px 1px | rgb(255, 0, 0) 1px 1px 0px 0px');
p.style.textShadow = '#f\\30 0 1px 1px';
check('textShadow', p.style.textShadow + ' | ' + getComputedStyle(p).textShadow, 'rgb(255, 0, 0) 1px 1px | rgb(255, 0, 0) 1px 1px 0px');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
