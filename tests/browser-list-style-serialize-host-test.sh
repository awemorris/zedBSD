#!/bin/sh
# Checks specified-value serialization order for the list-style shorthand
# (position, image, type) and confirms background serialization is unchanged
# (CSS Lists 3 section 4.4, CSSOM section 6.7.2).
# Last line: browser-list-style-serialize-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-style-serialize-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-style-serialize}
name=browser-list-style-serialize-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>list-style serialization</title>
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

var listCases = [
	['url(a.png) inside', 'inside url("a.png")'],
	['inside url(a.png) square', 'inside url("a.png") square'],
	['square', 'square'],
	['none', 'none'],
	['none url(a.png)', 'url("a.png") none'],
	['circle inside', 'inside circle'],
	['inherit', 'inherit'],
	['inside none url(a.png)', 'inside url("a.png") none'],
	['disc outside none', 'outside none disc'],
	['outside', 'outside'],
	['"x" inside', 'inside "x"'],
	['lower-alpha outside', 'outside lower-alpha']
];
for (var i = 0; i < listCases.length; i++) {
	var e = document.createElement('p');
	e.style.listStyle = listCases[i][0];
	check('list-' + i, e.style.listStyle, listCases[i][1]);
	check('list-css-' + i, e.style.cssText, 'list-style: ' + listCases[i][1] + ';');
}

var bgCases = [
	['#FFF url(a.png) no-repeat', 'url("a.png") no-repeat rgb(255, 255, 255)'],
	['red', 'red'],
	['center red', 'center center red']
];
for (var i = 0; i < bgCases.length; i++) {
	var e = document.createElement('p');
	e.style.background = bgCases[i][0];
	check('bg-' + i, e.style.background, bgCases[i][1]);
}

var paren = document.createElement('p');
paren.style.listStyle = '"(" url(a.png) inside';
check('string with a parenthesis', paren.style.listStyle, 'inside url("a.png") "("');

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
