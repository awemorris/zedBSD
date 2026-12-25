#!/bin/sh
# Checks that XML-parsed HTML-namespace <template> elements populate their
# content DocumentFragment (including nested templates) with an inert owner
# document, while SVG <template> elements, parsererror handling, XMLSerializer,
# innerHTML, and XHTML fragment parsing work as specified (HTML section 14.2).
# Last line: browser-xml-template-content-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-xml-template-content-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-xml-template-content}
name=browser-xml-template-content-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>XML parsed HTML template content</title>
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
function X(b) {
	return new DOMParser().parseFromString('<html xmlns="http://www.w3.org/1999/xhtml"><body>' + b + '</body></html>', 'application/xhtml+xml');
}
var d = X('<template id="t"><p>hi</p>x<template><i/></template></template><svg xmlns="http://www.w3.org/2000/svg"><template><g/></template></svg><template/>');
var t = d.querySelector('template');
var it = t.content && t.content.querySelector('template');
var sv = d.querySelector('svg').firstChild;

check('template-children-in-content', t.childNodes.length === 0 && t.content.childNodes.length === 3,
	'childNodes=' + t.childNodes.length + ' content=' + (t.content ? t.content.childNodes.length : 'null'));
check('content-inert-owner', t.content.ownerDocument !== d && t.content.ownerDocument.defaultView === null,
	'same=' + (t.content.ownerDocument === d) + ' view=' + t.content.ownerDocument.defaultView);
check('content-child-owner-matches', t.content.firstChild.ownerDocument === t.content.ownerDocument,
	'match=' + (t.content.firstChild.ownerDocument === t.content.ownerDocument));
check('nested-template', !!it && it.childNodes.length === 0 && it.content.childNodes.length === 1 && it.content.ownerDocument === t.content.ownerDocument,
	it ? (it.childNodes.length + '/' + it.content.childNodes.length) : 'missing');
check('svg-template-unchanged', sv.childNodes.length === 1 && sv.content === undefined,
	'len=' + sv.childNodes.length + ' content=' + String(sv.content));
check('document-queries-exclude-content', d.querySelectorAll('p').length === 0 && d.getElementsByTagName('i').length === 0,
	'p=' + d.querySelectorAll('p').length + ' i=' + d.getElementsByTagName('i').length);

var ser = new XMLSerializer().serializeToString(t);
var wantSer = '<template xmlns="http://www.w3.org/1999/xhtml" id="t"><p>hi</p>x<template><i></i></template></template>';
check('xml-serializer', ser === wantSer, 'got ' + ser);

var inner = t.innerHTML;
var wantInner = '<p xmlns="http://www.w3.org/1999/xhtml">hi</p>x<template xmlns="http://www.w3.org/1999/xhtml"><i></i></template>';
check('template-innerHTML', inner === wantInner, 'got ' + inner);

var bad = X('<template><p></template>');
check('malformed-parsererror', bad.getElementsByTagName('parsererror').length === 1,
	'got ' + bad.getElementsByTagName('parsererror').length);

var e = X('<div id="z"/>').getElementById('z');
e.innerHTML = '<template><u/></template>';
check('xhtml-fragment-innerHTML', e.firstChild.childNodes.length === 0 && e.firstChild.content.childNodes.length === 1,
	'got ' + e.firstChild.childNodes.length + ' ' + e.firstChild.content.childNodes.length);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
