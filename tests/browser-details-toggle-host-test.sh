#!/bin/sh
# Checks that details toggle events are queued once across property, attribute,
# factory document, DOMParser (HTML and XHTML), template, clone, import,
# innerHTML, adopt, and exclusive name-group paths, coalescing close+open
# transitions (HTML Standard section 4.11.1).
# Last line: browser-details-toggle-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-details-toggle-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-details-toggle}
name=browser-details-toggle-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>details toggle paths</title>
<body>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}

var fired = [];
function on(e, label) {
	e.addEventListener('toggle', function (v) {
		fired.push(label + ':' + v.bubbles + v.cancelable);
	});
}
function mk(label, doc, fn) {
	var e = doc.createElement('details');
	on(e, label);
	fn(e);
}

var fac = document.implementation.createHTMLDocument('');
var docs = [['win', document], ['fac', fac]];
for (var i = 0; i < docs.length; i++) {
	var k = docs[i][0], doc = docs[i][1];
	mk(k + '-prop', doc, function (e) { e.open = true; });
	mk(k + '-attr', doc, function (e) { e.setAttribute('open', ''); });
	mk(k + '-toggle', doc, function (e) { e.toggleAttribute('open'); });
	mk(k + '-onoff', doc, function (e) { e.open = true; e.open = false; });
	mk(k + '-onoffon', doc, function (e) { e.open = true; e.open = false; e.open = true; });
	mk(k + '-same', doc, function (e) { e.setAttribute('open', ''); e.setAttribute('open', 'x'); });
	mk(k + '-attrnode', doc, function (e) { var a = doc.createAttribute('open'); e.setAttributeNode(a); });
}

var p = new DOMParser().parseFromString('<details open id=a></details><details id=b></details>', 'text/html');
on(p.getElementById('a'), 'parser-a');
on(p.getElementById('b'), 'parser-b');

var t = document.createElement('template');
t.innerHTML = '<details open></details>';
on(t.content.firstChild, 'tmpl');
var cl = t.content.firstChild.cloneNode(true);
on(cl, 'clone');
var im = document.importNode(t.content.firstChild, true);
on(im, 'import');

var inner = document.createElement('div');
inner.innerHTML = '<details open></details>';
on(inner.firstChild, 'inner');

var x = new DOMParser().parseFromString('<details xmlns="http://www.w3.org/1999/xhtml" open=""/>', 'application/xhtml+xml');
on(x.documentElement, 'xml');

var adopt = fac.createElement('details');
on(adopt, 'adopt');
adopt.open = true;
document.body.append(adopt);

var grp = document.createElement('div');
grp.innerHTML = '<details name=q open></details><details name=q></details>';
document.body.append(grp);
on(grp.firstChild, 'name1');
on(grp.lastChild, 'name2');
grp.lastChild.open = true;
check('name-group-open', grp.firstChild.open === false && grp.lastChild.open === true, grp.firstChild.open + ',' + grp.lastChild.open);
check('sync-zero', fired.length === 0, 'len=' + fired.length);

var want = [
	'adopt:falsefalse', 'clone:falsefalse',
	'fac-attr:falsefalse', 'fac-attrnode:falsefalse', 'fac-onoff:falsefalse',
	'fac-onoffon:falsefalse', 'fac-prop:falsefalse', 'fac-same:falsefalse', 'fac-toggle:falsefalse',
	'import:falsefalse', 'inner:falsefalse', 'name1:falsefalse', 'name2:falsefalse',
	'parser-a:falsefalse', 'tmpl:falsefalse',
	'win-attr:falsefalse', 'win-attrnode:falsefalse', 'win-onoff:falsefalse',
	'win-onoffon:falsefalse', 'win-prop:falsefalse', 'win-same:falsefalse', 'win-toggle:falsefalse',
	'xml:falsefalse'
];

setTimeout(function () {
	fired.sort();
	check('all-events', fired.join(',') === want.join(','), 'got=[' + fired.join(',') + '] want=[' + want.join(',') + ']');
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}, 100);
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=400 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
