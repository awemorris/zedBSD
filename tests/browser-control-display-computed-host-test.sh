#!/bin/sh
# Checks computed display for HTML form controls (button, input, select,
# textarea) with native appearance vs appearance:none / all:unset
# (HTML Rendering section 15.5.1, CSS Display 3).
# Last line: browser-control-display-computed-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-display-computed-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-control-display-computed}
name=browser-control-display-computed-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>control computed display</title>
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
	['button', '', 'inline-block'],
	['button', 'display:inline', 'inline-block'],
	['button', 'display:block', 'block'],
	['button', 'display:table-cell', 'inline-block'],
	['button', 'display:flex', 'flex'],
	['button', 'display:inline-flex', 'inline-flex'],
	['button', 'display:grid', 'grid'],
	['button', 'display:list-item', 'block'],
	['button', 'display:contents', 'contents'],
	['button', 'display:none', 'none'],
	['button', 'all:unset', 'inline'],
	['button', 'all:unset;display:inline', 'inline'],
	['input', 'display:inline', 'inline-block'],
	['select', 'display:inline', 'inline-block'],
	['textarea', 'display:inline', 'inline-block'],
	['meter', 'display:inline', 'inline-block'],
	['progress', 'display:inline', 'inline-block'],
	['input', 'display:table-cell', 'inline-block'],
	['button', 'display:inline;float:left', 'block'],
	['button', 'display:inline;position:absolute', 'block'],
	['button', 'display:unset', 'inline-block'],
	['button', 'display:initial', 'inline-block'],
	['button', 'appearance:none;display:inline', 'inline'],
	['button', 'display:inline-table', 'inline-block'],
	['button', 'display:ruby', 'ruby'],
	['input type=checkbox', 'display:inline', 'inline-block'],
	['input type=file', 'display:inline', 'inline'],
	['input type=image', 'display:inline', 'inline'],
	['input type=image', 'display:table-row', 'table-row']
];
for (var i = 0; i < cases.length; i++) {
	var words = cases[i][0].split(' type=');
	var e = document.createElement(words[0]);
	if (words[1])
		e.type = words[1];
	e.style.cssText = cases[i][1];
	e.textContent = 'x';
	document.body.append(e);
	check(cases[i][0] + ' ' + (cases[i][1] || '-'), getComputedStyle(e).display, cases[i][2]);
}

var d = document.createElement('div');
d.innerHTML = '<div style="display:flex"><button style="display:inline">x</button></div>';
document.body.append(d);
check('flexitem', getComputedStyle(d.querySelector('button')).display, 'block');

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
