#!/bin/sh
# Checks per-serial lifecycle timers for CSSAnimation and CSSTransition:
# ::before animation, ::after transition, two same-name animations with
# different durations (same element and element vs ::before), pause -> play
# (animation & transition), currentTime seek forward/back, CSS paused ->
# running, play() replay after finish, and negative guards (ancestor
# display:none cancel, paused stays paused, infinite stays running).
# Last line: browser-get-animations-per-serial-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-get-animations-per-serial-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-get-animations-per-serial-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-get-animations-per-serial.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>per-serial CSSAnimation and CSSTransition timers</title>
<style>
@keyframes f { from { opacity: 0; } to { opacity: 1; } }
div { height: 4px; }
.a { animation: f .3s linear; }
.t { transition: margin-left .3s linear; }
.t.x { margin-left: 50px; }
.p::before { content: "x"; animation: f .3s linear; }
.pt::after { content: "y"; opacity: 0; transition: opacity .3s linear; }
.pt.x::after { opacity: 1; }
.two { animation: f .3s linear, f .8s linear; }
.both { animation: f .3s linear; }
.both::before { content: "z"; animation: f 1.2s linear; }
.dl { animation: f .2s linear .3s; }
.inf { animation: f .1s infinite; }
</style>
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
function mk(c) {
	var e = document.createElement('div');
	e.className = c;
	document.body.appendChild(e);
	e.offsetWidth;
	return e;
}
var L = {}, A = {};
function track(k, a) {
	var l = L[k] = [];
	A[k] = a;
	if (!a) { l.push('none'); return a; }
	a.finished.then(
		function (v) { l.push('fin:' + (v === a) + ':' + a.playState); },
		function (e) { l.push('rej:' + (e && e.name) + ':' + a.playState); }
	);
	a.onfinish = function () { l.push('onfinish:' + a.playState + ':' + (Math.round(a.currentTime / 50) * 50)); };
	a.oncancel = function () { l.push('oncancel:' + a.playState); };
	return a;
}

/* Row 1: ::before animation (subtree: true) */
track('pseudo', mk('p').getAnimations({ subtree: true })[0]);

/* Row 2: ::after transition (subtree: true) */
var ept = mk('pt');
ept.classList.add('x');
track('pseudotr', ept.getAnimations({ subtree: true })[0]);

/* Row 3: two same-name animations (same element 0.3s vs 0.8s; element 0.3s vs ::before 1.2s) */
mk('two').getAnimations().forEach(function (a, i) { track('two' + i, a); });
mk('both').getAnimations({ subtree: true }).forEach(function (a, i) { track('both' + i, a); });

/* Row 4: pause -> play (animation & transition) */
var q = mk('a'), qa = track('pauseplay', q.getAnimations()[0]);
setTimeout(function () { qa.pause(); }, 100);
setTimeout(function () { qa.play(); }, 500);
var qt = mk('t'); qt.classList.add('x');
var qta = track('trpauseplay', qt.getAnimations()[0]);
setTimeout(function () { qta.pause(); }, 100);
setTimeout(function () { qta.play(); }, 500);

/* Row 5: currentTime seek forward & back */
var s1 = mk('dl'), sa1 = track('seekend', s1.getAnimations()[0]);
setTimeout(function () { sa1.currentTime = 450; }, 50);
var s2 = mk('a'), sa2 = track('seekback', s2.getAnimations()[0]);
setTimeout(function () { sa2.currentTime = 0; }, 200);

/* Row 6: CSS paused -> running */
var cp = mk('a');
cp.style.animationPlayState = 'paused';
track('csspause', cp.getAnimations()[0]);
setTimeout(function () { cp.style.animationPlayState = 'running'; }, 400);

/* Row 7: play() after finish */
var rp = mk('a'), rpa = track('replay', rp.getAnimations()[0]);
setTimeout(function () {
	rpa.play();
	L.replay.push('re');
	rpa.finished.then(function () { L.replay.push('fin2'); });
}, 500);

/* Negative guard 1: ancestor display:none cancels child animation */
var sec = document.createElement('section');
document.body.appendChild(sec);
var child = document.createElement('div');
child.className = 'a';
sec.appendChild(child);
child.offsetWidth;
track('parentdisp', child.getAnimations()[0]);
setTimeout(function () { sec.style.display = 'none'; }, 100);

/* Negative guard 2: paused stays paused */
var p2 = mk('a'), pa2 = track('paused', p2.getAnimations()[0]);
setTimeout(function () { pa2.pause(); }, 100);

/* Negative guard 3: infinite stays running */
track('inf', mk('inf').getAnimations()[0]);

var t0 = performance.now();
(function wait() {
	if (performance.now() - t0 < 2200) return requestAnimationFrame(wait);
	check('row1-pseudo-before', L.pseudo.join(','), 'fin:true:finished,onfinish:finished:300');
	check('row2-pseudo-after-tr', L.pseudotr.join(','), 'fin:true:finished,onfinish:finished:300');
	check('row3-two0-300', L.two0.join(','), 'fin:true:finished,onfinish:finished:300');
	check('row3-two1-800', L.two1.join(','), 'fin:true:finished,onfinish:finished:800');
	check('row3-both0-300', L.both0.join(','), 'fin:true:finished,onfinish:finished:300');
	check('row3-both1-1200', L.both1.join(','), 'fin:true:finished,onfinish:finished:1200');
	check('row4-pauseplay-anim', L.pauseplay.join(','), 'fin:true:finished,onfinish:finished:300');
	check('row4-pauseplay-tr', L.trpauseplay.join(','), 'fin:true:finished,onfinish:finished:300');
	check('row5-seekend', L.seekend.join(','), 'fin:true:finished,onfinish:finished:500');
	check('row5-seekback', L.seekback.join(','), 'fin:true:finished,onfinish:finished:300');
	check('row6-csspause-running', L.csspause.join(','), 'fin:true:finished,onfinish:finished:300');
	check('row7-replay', L.replay.join(','), 'fin:true:finished,onfinish:finished:300,re,fin2,onfinish:finished:300');
	check('neg1-parentdisp-cancel', L.parentdisp.join(','), 'rej:AbortError:idle,oncancel:idle');
	check('neg2-paused-stays', L.paused.length + ':' + A.paused.playState, '0:paused');
	check('neg3-inf-stays', L.inf.length + ':' + A.inf.playState, '0:running');
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
})();
</script>
</body>
HTML

font=${BROWSER_FONT:-}
if [ -z "$font" ]; then
	for f in /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf /usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf /usr/share/fonts/TTF/DejaVuSans.ttf; do
		if [ -f "$f" ]; then font=$f; break; fi
	done
fi
timeout 60 "$browser" --run --settle-ms=2800 --width=600 --height=400 ${font:+"--font=$font"} "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
