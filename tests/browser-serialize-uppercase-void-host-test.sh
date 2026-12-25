#!/bin/sh
# Checks that XMLSerializer and HTML fragment serialization compare HTML void
# and raw-text local names case-sensitively, so uppercase XHTML elements such
# as BR, IMG, INPUT, and SCRIPT are not treated as void or raw-text elements
# (DOM Parsing and Serialization / HTML section 13.3).
# Last line: browser-serialize-uppercase-void-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-serialize-uppercase-void-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-serialize-uppercase-void}
name=browser-serialize-uppercase-void-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>uppercase XHTML void element serialization</title>
<body>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got "' + got + '" want "' + want + '"');
		failed = 1;
	}
}
var x = new DOMParser().parseFromString('<html xmlns="http://www.w3.org/1999/xhtml"><body/></html>', 'application/xhtml+xml');
var s = new XMLSerializer();
var NS = 'http://www.w3.org/1999/xhtml';

var BR = x.createElementNS(NS, 'BR');
var br = x.createElementNS(NS, 'br');
var IMG = x.createElementNS(NS, 'IMG');
var img = x.createElementNS(NS, 'img');
var Br = x.createElementNS(NS, 'Br');
var BRc = x.createElementNS(NS, 'BR');
BRc.appendChild(x.createTextNode('hi'));

check('xml-BR-end-tag', s.serializeToString(BR), '<BR xmlns="http://www.w3.org/1999/xhtml"></BR>');
check('xml-br-void', s.serializeToString(br), '<br xmlns="http://www.w3.org/1999/xhtml" />');
check('xml-IMG-end-tag', s.serializeToString(IMG), '<IMG xmlns="http://www.w3.org/1999/xhtml"></IMG>');
check('xml-img-void', s.serializeToString(img), '<img xmlns="http://www.w3.org/1999/xhtml" />');
check('xml-mixed-Br-end-tag', s.serializeToString(Br), '<Br xmlns="http://www.w3.org/1999/xhtml"></Br>');
check('xml-BR-with-child', s.serializeToString(BRc), '<BR xmlns="http://www.w3.org/1999/xhtml">hi</BR>');

var d = document.createElement('div');
d.appendChild(document.createElementNS(NS, 'BR'));
d.appendChild(document.createElementNS(NS, 'br'));
check('html-BR-and-br', d.innerHTML, '<BR></BR><br>');

var d2 = document.createElement('div');
var hBR = document.createElementNS(NS, 'BR');
hBR.appendChild(document.createTextNode('hi'));
d2.appendChild(hBR);
check('html-BR-with-child', d2.innerHTML, '<BR>hi</BR>');

var d3 = document.createElement('div');
var SCRIPT = document.createElementNS(NS, 'SCRIPT');
SCRIPT.textContent = 'a < b';
d3.appendChild(SCRIPT);
check('html-SCRIPT-escaped', d3.innerHTML, '<SCRIPT>a &lt; b<' + '/SCRIPT>');

var d4 = document.createElement('div');
var script = document.createElementNS(NS, 'script');
script.textContent = 'a < b';
d4.appendChild(script);
check('html-script-raw', d4.innerHTML, '<script>a < b<' + '/script>');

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
