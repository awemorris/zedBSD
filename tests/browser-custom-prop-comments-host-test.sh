#!/bin/sh
# Checks custom property comment and whitespace trimming in style rules,
# style attributes, and setProperty (CSS Custom Properties Level 1 section 2).
# Preserves interior comments, strings, and url() contents; verifies post-render mutation.
# Last line: browser-custom-prop-comments-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-custom-prop-comments-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-custom-prop-comments}
name=browser-custom-prop-comments-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
#t1{--x:/**/}
#t2{--x: a/**/b }
#t3{--x:/*a*/ 1 /*b*/}
#t4{--x:/*a*/"/*b*/"/*c*/}
#t5{--x:/*a*/url(/*b*/)/*c*/}
</style><body>
<div id=d></div>
<script>
for (var i = 0; i < 5; i++) {
	var r = document.styleSheets[0].cssRules[i];
	console.log('CHK rule' + i, '[' + r.cssText + '] [' + r.style.getPropertyValue('--x') + ']');
}
var d = document.getElementById('d');
var cases = ['/**/', ' a/**/b ', '/*a*/ 1 /*b*/', '/*a*/"/*b*/"/*c*/', '/*a*/url(/*b*/)/*c*/', '1 /*a*/ 2'];
for (var j = 0; j < cases.length; j++) {
	var v = cases[j];
	d.style.cssText = '';
	d.style.setProperty('--x', v);
	var s1 = d.style.getPropertyValue('--x');
	var t1 = d.style.cssText;
	d.setAttribute('style', '--x:' + v);
	var s2 = d.style.getPropertyValue('--x');
	var t2 = d.style.cssText;
	console.log('CHK sp' + j, '[' + s1 + '](' + t1 + ') [' + s2 + '](' + t2 + ')');
}
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><body>
<div id=d style="--x: /*a*/ 1 /*b*/"></div>
<script>
setTimeout(function () {
	var d = document.getElementById('d');
	d.style.setProperty('--x', '/*c*/ 2 /*d*/');
	console.log('DYN', '[' + d.style.getPropertyValue('--x') + ']', d.style.cssText);
}, 300);
</script>
</body>
HTML

timeout 30 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/test.out" 2>&1 || {
	echo "$name: FAIL (run test)"
	exit 1
}
timeout 30 "$browser" --run --settle-ms=800 "$work/dyn.html" > "$work/dyn.out" 2>&1 || {
	echo "$name: FAIL (run dyn)"
	exit 1
}

/usr/bin/python3 - "$work/test.out" "$work/dyn.out" <<'PY'
import sys

def lines(path, prefix):
	out = []
	with open(path, 'r', encoding='utf-8', errors='replace') as f:
		for line in f:
			i = line.find(prefix)
			if i >= 0:
				out.append(line[i:].strip())
	return out

got = lines(sys.argv[1], 'CHK ')
want = [
	'CHK rule0 [#t1 { --x: ; }] []',
	'CHK rule1 [#t2 { --x: a/**/b; }] [a/**/b]',
	'CHK rule2 [#t3 { --x: 1; }] [1]',
	'CHK rule3 [#t4 { --x: "/*b*/"; }] ["/*b*/"]',
	'CHK rule4 [#t5 { --x: url(/*b*/); }] [url(/*b*/)]',
	'CHK sp0 [](--x: ;) [](--x: ;)',
	'CHK sp1 [a/**/b](--x: a/**/b;) [a/**/b](--x: a/**/b;)',
	'CHK sp2 [1](--x: 1;) [1](--x: 1;)',
	'CHK sp3 ["/*b*/"](--x: "/*b*/";) ["/*b*/"](--x: "/*b*/";)',
	'CHK sp4 [url(/*b*/)](--x: url(/*b*/);) [url(/*b*/)](--x: url(/*b*/);)',
	'CHK sp5 [1 /*a*/ 2](--x: 1 /*a*/ 2;) [1 /*a*/ 2](--x: 1 /*a*/ 2;)',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN [2] --x: 2;']

ok = True
if got != want:
	ok = False
	for a, b in zip(got, want):
		if a != b:
			print('MISMATCH got:', a, '| want:', b)
	if len(got) != len(want):
		print('COUNT got:', len(got), 'want:', len(want))
if dyn != want_dyn:
	ok = False
	print('DYN got:', dyn, '| want:', want_dyn)
sys.exit(0 if ok else 1)
PY
rc=$?
if [ "$rc" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
