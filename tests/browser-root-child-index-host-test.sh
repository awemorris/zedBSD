#!/bin/sh
# Checks tree-structural child-index pseudo-classes on the document root,
# detached elements, DocumentFragment children, and shadow root children
# per Selectors Level 4 section 14.3.
# Also verifies :root (control) and post-render dynamic sibling add/remove.
# Last line: browser-root-child-index-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-root-child-index-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-root-child-index}
name=browser-root-child-index-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
html:first-child { color: rgb(1, 2, 3); }
html:nth-child(1) { background-color: rgb(4, 5, 6); }
</style><body>
<div id=host></div>
<script>
var h = document.documentElement;
var o = document.createElement('p');
var f = document.createDocumentFragment();
var f1 = document.createElement('i'), f2 = document.createElement('i');
f.append(f1, f2);
var sr = document.getElementById('host').attachShadow({ mode: 'open' });
var s1 = document.createElement('b');
sr.appendChild(s1);

var sels = [
	':first-child', ':last-child', ':only-child',
	':nth-child(1)', ':nth-last-child(1)',
	':first-of-type', ':last-of-type', ':only-of-type',
	':nth-of-type(1)', ':nth-child(2)', ':root'
];
for (var i = 0; i < sels.length; i++) {
	var s = sels[i];
	console.log('CHK', s, [h.matches(s), o.matches(s), f1.matches(s), f2.matches(s), s1.matches(s)].join(','));
}
console.log('CHK qs', document.querySelector('html:first-child') === h, document.querySelector('html:nth-of-type(1)') === h);
var cs = getComputedStyle(h);
console.log('CHK style', cs.color, cs.backgroundColor);
</script>
</body>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8><style>
#box > span { color: rgb(0, 0, 0); }
#box > span:first-child { color: rgb(0, 128, 0); }
#box > span:last-child { background-color: rgb(10, 20, 30); }
</style><body>
<div id=box><span id=a>a</span></div>
<script>
setTimeout(function () {
	var box = document.getElementById('box');
	var a = document.getElementById('a');
	var b = document.createElement('span');
	box.insertBefore(b, a);
	var c1 = getComputedStyle(a).color + '|' + getComputedStyle(a).backgroundColor;
	box.removeChild(b);
	var c2 = getComputedStyle(a).color + '|' + getComputedStyle(a).backgroundColor;
	console.log('DYN', c1, c2);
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
	'CHK :first-child true,true,true,false,true',
	'CHK :last-child true,true,false,true,true',
	'CHK :only-child true,true,false,false,true',
	'CHK :nth-child(1) true,true,true,false,true',
	'CHK :nth-last-child(1) true,true,false,true,true',
	'CHK :first-of-type true,true,true,false,true',
	'CHK :last-of-type true,true,false,true,true',
	'CHK :only-of-type true,true,false,false,true',
	'CHK :nth-of-type(1) true,true,true,false,true',
	'CHK :nth-child(2) false,false,false,true,false',
	'CHK :root true,false,false,false,false',
	'CHK qs true true',
	'CHK style rgb(1, 2, 3) rgb(4, 5, 6)',
]
dyn = lines(sys.argv[2], 'DYN ')
want_dyn = ['DYN rgb(0, 0, 0)|rgb(10, 20, 30) rgb(0, 128, 0)|rgb(10, 20, 30)']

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
