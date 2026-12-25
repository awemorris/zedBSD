#!/bin/sh
# Checks that zero-duration and zero-iteration-count CSS animations dispatch
# animationstart then animationend once each with elapsedTime 0 and no
# animationiteration, while unnamed or unknown-keyframes animations fire
# nothing and cancelled animations never fire both animationend and
# animationcancel (CSS Animations 1 section 4.2 / CSS Values 4 section 7.2).
# Last line: browser-animation-zero-events-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-animation-zero-events-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-animation-zero-events}
name=browser-animation-zero-events-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>zero-duration and zero-iteration animation events</title>
<style>
@keyframes k { from { opacity: .5; } to { opacity: 1; } }
#a { animation: k 0s; }
#c { animation: k 0s infinite; }
#d { animation: k 1s 0; }
#e { animation: k 0s both 3; }
#noname { animation: 0s; }
#missing { animation: nope 0s; }
#cancel { animation: k 200ms; }
</style>
<body>
<div id=a></div>
<div id=c></div>
<div id=d></div>
<div id=e></div>
<div id=noname></div>
<div id=missing></div>
<div id=cancel></div>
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
(function f() { requestAnimationFrame(f); })();
var L = {};
['animationstart', 'animationend', 'animationiteration', 'animationcancel'].forEach(function (t) {
	document.addEventListener(t, function (e) {
		var id = e.target.id;
		(L[id] = L[id] || []).push(t.replace('animation', 'a-') + '@' + e.elapsedTime);
	}, true);
	document.getElementById('cancel').addEventListener(t, function (e) {
		if (t === 'animationcancel') (L.cancel = L.cancel || []).push('a-cancel@' + e.elapsedTime);
	});
});
setTimeout(function () {
	var el = document.getElementById('cancel');
	if (el && el.parentNode) el.parentNode.removeChild(el);
}, 50);
setTimeout(function () {
	check('zero-duration', (L.a || []).join(' '), 'a-start@0 a-end@0');
	check('zero-duration-infinite', (L.c || []).join(' '), 'a-start@0 a-end@0');
	check('zero-iterations', (L.d || []).join(' '), 'a-start@0 a-end@0');
	check('zero-duration-both-3', (L.e || []).join(' '), 'a-start@0 a-end@0');
	check('unnamed-fires-nothing', (L.noname || []).join(' '), '');
	check('missing-keyframes-fires-nothing', (L.missing || []).join(' '), '');
	var cl = L.cancel || [];
	var hasEnd = cl.some(function (x) { return x.indexOf('a-end@') === 0; });
	var hasCancel = cl.some(function (x) { return x.indexOf('a-cancel@') === 0; });
	check('cancel-not-both-end-and-cancel', String(!(hasEnd && hasCancel) && hasCancel), 'true');
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}, 500);
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=900 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
