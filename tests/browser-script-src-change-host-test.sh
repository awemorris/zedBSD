#!/bin/sh
# Checks that changing or re-setting the src attribute on a connected,
# unstarted HTML script element prepares it once (including same-value re-set,
# removeAttribute('src'), empty src, type="module", parser-inserted scripts,
# disconnected scripts, DOMParser windowless documents, and setAttributeNS)
# without double execution (HTML Living Standard section 4.12.1.1).
# Last line: browser-script-src-change-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-script-src-change-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-script-src-change-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-script-src-change.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>script src change</title>
<script id="p1" type="text/plain" src="data:text/javascript,hit('E_old')"></script>
<script>
window.C = {};
function hit(k) { window.C[k] = (window.C[k] || 0) + 1; }
window.hit = hit;

/* A: dynamic script with non-JS type + src, clear type, change src, change again */
var s1 = document.createElement('script');
s1.type = 'text/plain';
s1.src = 'data:text/javascript,hit("A_old")';
document.head.appendChild(s1);
s1.removeAttribute('type');
s1.src = 'data:text/javascript,hit("A_new")';
s1.src = 'data:text/javascript,hit("A_again")';

/* B: same-value re-set twice */
var s2 = document.createElement('script');
s2.type = 'text/plain';
s2.setAttribute('src', 'data:text/javascript,hit("B_same")');
document.head.appendChild(s2);
s2.removeAttribute('type');
s2.setAttribute('src', 'data:text/javascript,hit("B_same")');
s2.setAttribute('src', 'data:text/javascript,hit("B_same")');

/* C: removeAttribute('src') does not start; subsequent setAttribute starts once */
var s3 = document.createElement('script');
s3.type = 'text/plain';
s3.setAttribute('src', 'data:text/javascript,hit("C_old")');
document.head.appendChild(s3);
s3.removeAttribute('type');
s3.removeAttribute('src');
s3.setAttribute('src', 'data:text/javascript,hit("C_after_rm")');

/* D: empty src="" initially starts and does not re-run when src changes */
var s4 = document.createElement('script');
s4.setAttribute('src', '');
document.head.appendChild(s4);
s4.setAttribute('src', 'data:text/javascript,hit("D_empty")');

/* E: parser-inserted script with non-JS type -> clear type -> change src */
var p1 = document.getElementById('p1');
p1.removeAttribute('type');
p1.src = 'data:text/javascript,hit("E_parser")';

/* F: type="module" */
var s5 = document.createElement('script');
s5.type = 'text/plain';
s5.src = 'data:text/javascript,hit("F_old")';
document.head.appendChild(s5);
s5.type = 'module';
s5.src = 'data:text/javascript,hit("F_mod")';

/* G: disconnected script does not run on src change until inserted */
var s6 = document.createElement('script');
s6.src = 'data:text/javascript,hit("G_disc1")';
s6.src = 'data:text/javascript,hit("G_disc2")';
var gBefore = (window.C.G_disc1 || 0) + (window.C.G_disc2 || 0);
document.head.appendChild(s6);

/* H: windowless DOMParser document marks script started on src change */
var pdoc = new DOMParser().parseFromString('<script type="text/plain" src="data:text/javascript,hit(\'H_old\')"><\/script>', 'text/html');
var hs = pdoc.querySelector('script');
hs.removeAttribute('type');
hs.setAttribute('src', 'data:text/javascript,hit("H_new")');
document.head.appendChild(document.adoptNode(hs));

/* I: setAttributeNS with non-null namespace ignored; null namespace triggers */
var s7 = document.createElement('script');
s7.type = 'text/plain';
s7.setAttribute('src', 'data:text/javascript,hit("I_old")');
document.head.appendChild(s7);
s7.removeAttribute('type');
s7.setAttributeNS('http://example.com/ns', 'src', 'data:text/javascript,hit("I_ns")');
s7.setAttributeNS(null, 'src', 'data:text/javascript,hit("I_null_ns")');

setTimeout(function () {
	var failed = 0;
	function check(label, got, want) {
		if (got === want) {
			console.log('PASS ' + label);
		} else {
			console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
			failed = 1;
		}
	}
	check('gBefore', gBefore, 0);
	var keys = Object.keys(window.C).sort();
	check('ran keys', keys.join(','), 'A_new,B_same,C_after_rm,E_parser,F_mod,G_disc2,I_null_ns');
	for (var i = 0; i < keys.length; i++) {
		check('count ' + keys[i], window.C[keys[i]], 1);
	}
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}, 300);
</script>
HTML

timeout 60 "$browser" --run --settle-ms=500 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
