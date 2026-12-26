#!/bin/sh
# Checks CSSAnimation and CSSTransition natural finish (playState 'finished',
# finished promise resolves before finish event), mid-flight cancel via
# animation-name:none / display:none / detach / transition replacement
# (playState 'idle', finished promise rejects with AbortError before cancel
# event), Promise.allSettled over getAnimations({subtree:true}), and negative
# guards (0 unhandledrejection on unobserved cancel, paused does not finish,
# post-finish detach does not re-fire finish).
# Last line: browser-get-animations-lifecycle-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-get-animations-lifecycle-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-get-animations-lifecycle-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-get-animations-lifecycle.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSSAnimation and CSSTransition lifecycle</title>
<style>
@keyframes a { from { opacity: 0; } to { opacity: 1; } }
#scope #fin { animation: a 60ms linear; }
#scope #finf { animation: a 60ms linear forwards; }
#scope #tr { opacity: 0; transition: opacity 60ms linear; }
#scope #c_name { animation: a 5s linear; }
#scope #c_disp { animation: a 5s linear; }
#scope #c_det { animation: a 5s linear; }
#c_unobs { animation: a 5s linear; }
#paused { animation: a 50ms linear paused; }
</style>
<body>
<div id="scope">
  <div id="fin"></div>
  <div id="finf"></div>
  <div id="tr"></div>
  <div id="c_name"></div>
  <div id="c_disp"></div>
  <div id="c_det"></div>
</div>
<div id="c_unobs"></div>
<div id="paused"></div>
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

var log = [];
var unhandled = 0;
window.addEventListener('unhandledrejection', function () { unhandled++; });

var tr = document.getElementById('tr');
getComputedStyle(tr).opacity;
tr.style.opacity = '1';

var scope = document.getElementById('scope');
var aFin = document.getElementById('fin').getAnimations()[0];
var aFinF = document.getElementById('finf').getAnimations()[0];
var aTr = tr.getAnimations()[0];
var aName = document.getElementById('c_name').getAnimations()[0];
var aDisp = document.getElementById('c_disp').getAnimations()[0];
var aDet = document.getElementById('c_det').getAnimations()[0];
var aUnobs = document.getElementById('c_unobs').getAnimations()[0];
var aPaused = document.getElementById('paused').getAnimations()[0];

var finFCount = 0;
function track(tag, anim) {
	anim.addEventListener('finish', function () {
		if (tag === 'finf') finFCount++;
		log.push(tag + ':ev-finish:' + anim.playState);
	});
	anim.addEventListener('cancel', function () {
		log.push(tag + ':ev-cancel:' + anim.playState);
	});
	anim.finished.then(
		function (v) { log.push(tag + ':prom-ok:' + (v === anim) + ':' + anim.playState); },
		function (e) { log.push(tag + ':prom-err:' + (e && e.name) + ':' + anim.playState); }
	);
}
track('fin', aFin);
track('finf', aFinF);
track('tr', aTr);
track('c_name', aName);
track('c_disp', aDisp);
track('c_det', aDet);

/* Negative guard 2: paused animation must not finish. */
var pausedFinished = false;
aPaused.addEventListener('finish', function () { pausedFinished = true; });
aPaused.finished.then(function () { pausedFinished = true; }, function () {});

var scopeAnims = scope.getAnimations({ subtree: true });
var allSettledDone = false;
var settledSummary = '';
Promise.allSettled(scopeAnims.map(function (a) { return a.finished; })).then(function (results) {
	allSettledDone = true;
	var okCount = 0, errCount = 0;
	for (var i = 0; i < results.length; i++) {
		if (results[i].status === 'fulfilled') okCount++;
		else if (results[i].status === 'rejected' && results[i].reason && results[i].reason.name === 'AbortError') errCount++;
	}
	settledSummary = okCount + '/' + errCount;
});

setTimeout(function () {
	document.getElementById('c_name').style.animationName = 'none';
	document.getElementById('c_disp').style.display = 'none';
	document.getElementById('c_det').remove();
	/* Negative guard 1: cancel unobserved animation without touching .finished. */
	document.getElementById('c_unobs').style.animationName = 'none';
	getComputedStyle(document.body).opacity;
}, 20);

/* Negative guard 3: after finf finishes, detaching it must not fire a second finish. */
setTimeout(function () {
	var el = document.getElementById('finf');
	if (el) el.remove();
	getComputedStyle(document.body).opacity;
}, 220);

setTimeout(function () {
	check('scope-count', String(scopeAnims.length), '6');
	check('allSettled-done', String(allSettledDone), 'true');
	check('allSettled-counts', settledSummary, '3/3');
	check('state-fin', aFin.playState, 'finished');
	check('state-finf', aFinF.playState, 'finished');
	check('state-tr', aTr.playState, 'finished');
	check('state-c_name', aName.playState, 'idle');
	check('state-c_disp', aDisp.playState, 'idle');
	check('state-c_det', aDet.playState, 'idle');
	check('state-c_unobs', aUnobs.playState, 'idle');
	check('order-fin', String(log.indexOf('fin:prom-ok:true:finished') >= 0 && log.indexOf('fin:prom-ok:true:finished') < log.indexOf('fin:ev-finish:finished')), 'true');
	check('order-finf', String(log.indexOf('finf:prom-ok:true:finished') >= 0 && log.indexOf('finf:prom-ok:true:finished') < log.indexOf('finf:ev-finish:finished')), 'true');
	check('order-tr', String(log.indexOf('tr:prom-ok:true:finished') >= 0 && log.indexOf('tr:prom-ok:true:finished') < log.indexOf('tr:ev-finish:finished')), 'true');
	check('order-c_name', String(log.indexOf('c_name:prom-err:AbortError:idle') >= 0 && log.indexOf('c_name:prom-err:AbortError:idle') < log.indexOf('c_name:ev-cancel:idle')), 'true');
	check('order-c_disp', String(log.indexOf('c_disp:prom-err:AbortError:idle') >= 0 && log.indexOf('c_disp:prom-err:AbortError:idle') < log.indexOf('c_disp:ev-cancel:idle')), 'true');
	check('order-c_det', String(log.indexOf('c_det:prom-err:AbortError:idle') >= 0 && log.indexOf('c_det:prom-err:AbortError:idle') < log.indexOf('c_det:ev-cancel:idle')), 'true');
	check('neg1-unhandled-zero', String(unhandled), '0');
	check('neg2-paused-not-finished', String(pausedFinished) + ':' + aPaused.playState, 'false:paused');
	check('neg3-finf-once', String(finFCount), '1');
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}, 400);
</script>
</body>
HTML

font=${BROWSER_FONT:-}
if [ -z "$font" ]; then
	for f in /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf /usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf /usr/share/fonts/TTF/DejaVuSans.ttf; do
		if [ -f "$f" ]; then font=$f; break; fi
	done
fi
timeout 60 "$browser" --run --settle-ms=600 --width=600 --height=400 ${font:+"--font=$font"} "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
