#!/bin/sh
# Checks CSSAnimation and CSSTransition regressions: transition endpoint
# keyframe reads after hiding a ::before pseudo-element or an iframe target
# via @media (no use-after-free), iframe animation clock catch-up and
# non-layout transition generation ordering, 0s duration with infinite
# iterations (no NaN), leaving finished state via startTime=null / pause() /
# currentTime / play() / style mutation, and animation-name list reordering.
# Last line: browser-get-animations-regressions-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-get-animations-regressions-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-get-animations-regressions-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-get-animations-regressions.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>getAnimations regressions</title>
<style>
@keyframes fade { from { opacity: 0; } to { opacity: 1; } }
@keyframes move { from { margin-left: 0px; } to { margin-left: 100px; } }
#uaf_box::before, #uaf_box2::before {
  content: "";
  display: block;
  width: 100px;
  height: 100px;
  transform: translateX(0px);
  transition: transform 1s linear;
}
#uaf_box.go::before { transform: translateX(100px); }
#uaf_box2.go::before { transform: translateX(50%); }
#uaf_frame { width: 300px; height: 150px; border: 0; }
#lf_st { animation: fade 40ms linear forwards; }
#lf_pause { animation: fade 40ms linear forwards; }
#lf_tr { opacity: 0; transition: opacity 40ms linear; }
#lf_ct { animation: fade 40ms linear forwards; }
#lf_play { animation: fade 40ms linear forwards; }
#lf_style { animation: fade 40ms linear forwards; }
#reorder { animation: fade 10s linear, move 20s linear; }
</style>
<body>
<div id="uaf_box"></div>
<div id="uaf_box2"></div>
<iframe id="uaf_frame" srcdoc='<!DOCTYPE html><style>#b { width: 100px; height: 100px; transform: translateX(0px); transition: transform 1s linear; } #b.go { transform: translateX(100px); } @media (max-width: 150px) { #b { display: none; } }</style><div id="b"></div>'></iframe>
<iframe id="clock_frame" srcdoc='<!DOCTYPE html><style>@keyframes stay { from {} to {} } #a { width: 50px; height: 50px; animation: stay 80ms linear forwards; }</style><div id="a">x</div>'></iframe>
<iframe id="gen_frame" srcdoc='<!DOCTYPE html><style>#d, #d2 { width: 50px; height: 50px; opacity: 1; color: red; transition: opacity 100s linear, color 100s linear; }</style><div id="d">x</div><div id="d2">y</div>'></iframe>
<div id="nan_fin"></div>
<div id="nan_nat"></div>
<div id="nan_zero"></div>
<div id="lf_st"></div>
<div id="lf_pause"></div>
<div id="lf_tr"></div>
<div id="lf_ct"></div>
<div id="lf_play"></div>
<div id="lf_style"></div>
<div id="reorder"></div>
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
function waitMs(ms) {
	return new Promise(function (resolve) { setTimeout(resolve, ms); });
}
function nextFrame() {
	return new Promise(function (resolve) { requestAnimationFrame(resolve); });
}
async function isPending(promise) {
	var sentinel = {};
	var res = await Promise.race([
		promise.then(function () { return 'resolved'; }, function () { return 'rejected'; }),
		waitMs(30).then(function () { return sentinel; })
	]);
	return res === sentinel;
}

window.addEventListener('load', async function () {
	try {
		await nextFrame();
		await nextFrame();

		/* 1. Transition endpoint keyframe reads after hiding ::before and iframe @media target. */
		var uafBox = document.getElementById('uaf_box');
		var uafBox2 = document.getElementById('uaf_box2');
		uafBox.classList.add('go');
		uafBox2.classList.add('go');
		var uafT1 = uafBox.getAnimations({ subtree: true })[0];
		var uafT2 = uafBox2.getAnimations({ subtree: true })[0];
		uafBox.style.display = 'none';
		var kfs1 = uafT1.effect.getKeyframes();
		var kfs2 = uafT2.effect.getKeyframes();
		check('uaf-pseudo-hidden-kfs', String(Array.isArray(kfs1) && kfs1.length === 2), 'true');
		check('uaf-pseudo-pct-kfs',
			kfs2[0].transform + '|' + kfs2[1].transform,
			'matrix(1, 0, 0, 1, 0, 0)|matrix(1, 0, 0, 1, 50, 0)');

		var uafFrame = document.getElementById('uaf_frame');
		var uafChild = uafFrame.contentDocument.getElementById('b');
		Document.prototype.getAnimations.call(uafFrame.contentDocument);
		uafChild.classList.add('go');
		var uafFt = uafChild.getAnimations()[0];
		uafFrame.style.width = '100px';
		var kfsIframe = uafFt.effect.getKeyframes();
		check('uaf-iframe-media-hidden-kfs', String(Array.isArray(kfsIframe) && kfsIframe.length === 2), 'true');

		/* 2. Child iframe animation clock advances without visual frame ticks. */
		var clockFrame = document.getElementById('clock_frame');
		var clockDoc = clockFrame.contentDocument;
		var clockWin = clockFrame.contentWindow;
		var clockAnim = Document.prototype.getAnimations.call(clockDoc)[0];
		var clockDone = new Promise(function (resolve) {
			clockWin.setTimeout(function () {
				resolve(clockAnim.playState);
			}, 160);
		});
		var clockBefore = clockAnim.playState;
		var clockAfter = await clockDone;
		check('iframe-clock-catchup', clockBefore + '->' + clockAfter, 'running->finished');

		/* 3. Child iframe non-layout getComputedStyle advances transition generation. */
		var genFrame = document.getElementById('gen_frame');
		var genDoc = genFrame.contentDocument;
		var genWin = genFrame.contentWindow;
		var gd = genDoc.getElementById('d');
		var gd2 = genDoc.getElementById('d2');
		Document.prototype.getAnimations.call(genDoc);
		gd.style.opacity = '0.5';
		genWin.getComputedStyle(gd).opacity;
		gd.style.color = 'blue';
		genWin.getComputedStyle(gd).color;
		var genSeq = gd.getAnimations().map(function (x) { return x.transitionProperty; }).join(',');
		gd2.style.opacity = '0.5';
		gd2.style.color = 'blue';
		genWin.getComputedStyle(gd2).opacity;
		var genSim = gd2.getAnimations().map(function (x) { return x.transitionProperty; }).join(',');
		check('iframe-computed-gen', genSeq + '|' + genSim, 'opacity,color|color,opacity');

		/* 4. Zero duration with infinite iterations must not produce NaN. */
		var nanFinEl = document.getElementById('nan_fin');
		nanFinEl.style.animation = 'fade 0s linear 1000ms infinite';
		var nanFin = nanFinEl.getAnimations()[0];
		nanFin.finish();
		nanFinEl.remove();
		check('zero-dur-inf-finish',
			nanFin.playState + ':' + Number.isFinite(nanFin.startTime) + ':' + nanFin.currentTime,
			'finished:true:1000');

		var nanNatEl = document.getElementById('nan_nat');
		nanNatEl.style.animation = 'fade 0s linear 40ms infinite';
		var nanNat = nanNatEl.getAnimations()[0];
		await nanNat.finished;
		nanNatEl.remove();
		check('zero-dur-inf-natural',
			nanNat.playState + ':' + Number.isFinite(nanNat.startTime) + ':' + nanNat.currentTime,
			'finished:true:40');

		var nanZeroEl = document.getElementById('nan_zero');
		nanZeroEl.style.animation = 'fade 0s linear infinite forwards';
		var nanZero = nanZeroEl.getAnimations()[0];
		nanZero.finish();
		check('zero-dur-inf-zero-delay',
			nanZero.playState + ':' + Number.isFinite(nanZero.startTime) + ':' + nanZero.currentTime,
			'finished:true:0');

		/* 5. Leaving finished state recreates finished promise and re-registers wrapper. */
		var lfTrEl = document.getElementById('lf_tr');
		getComputedStyle(lfTrEl).opacity;
		lfTrEl.style.opacity = '1';
		var lfTr = lfTrEl.getAnimations()[0];

		var lfSt = document.getElementById('lf_st').getAnimations()[0];
		var lfPause = document.getElementById('lf_pause').getAnimations()[0];
		var lfCt = document.getElementById('lf_ct').getAnimations()[0];
		var lfPlay = document.getElementById('lf_play').getAnimations()[0];
		var lfStyle = document.getElementById('lf_style').getAnimations()[0];

		await Promise.all([lfSt.finished, lfPause.finished, lfTr.finished, lfCt.finished, lfPlay.finished, lfStyle.finished]);

		var pStOld = lfSt.finished;
		lfSt.startTime = null;
		var pStNew = lfSt.finished;
		var pStPending = await isPending(pStNew);
		var pStAborted = false;
		pStNew.catch(function (e) { pStAborted = !!(e && e.name === 'AbortError'); });
		document.getElementById('lf_st').style.animationName = 'none';
		document.getAnimations();
		await waitMs(20);
		check('leave-finished-startTime-null',
			(pStNew !== pStOld) + ':' + pStPending + ':' + lfSt.playState + ':' + pStAborted,
			'true:true:idle:true');

		var pPauseOld = lfPause.finished;
		lfPause.pause();
		var pPauseNew = lfPause.finished;
		var pPausePending = await isPending(pPauseNew);
		var pPauseAborted = false;
		pPauseNew.catch(function (e) { pPauseAborted = !!(e && e.name === 'AbortError'); });
		document.getElementById('lf_pause').style.animationName = 'none';
		document.getAnimations();
		await waitMs(20);
		check('leave-finished-pause',
			(pPauseNew !== pPauseOld) + ':' + pPausePending + ':' + lfPause.playState + ':' + pPauseAborted,
			'true:true:idle:true');

		var trStBefore = lfTr.startTime;
		lfTr.startTime = null;
		check('finished-tr-startTime-null',
			lfTr.playState + ':' + (lfTr.startTime === trStBefore && lfTr.startTime !== null),
			'finished:true');

		var pCtOld = lfCt.finished;
		lfCt.currentTime = 10;
		var pCtNew = lfCt.finished;
		var pPlayOld = lfPlay.finished;
		lfPlay.play();
		var pPlayNew = lfPlay.finished;
		var pStyleOld = lfStyle.finished;
		document.getElementById('lf_style').style.animationDuration = '10s';
		var pStyleNew = lfStyle.finished;
		check('leave-finished-other-paths',
			(pCtNew !== pCtOld) + '/' + lfCt.playState + ':' +
			(pPlayNew !== pPlayOld) + '/' + lfPlay.playState + ':' +
			(pStyleNew !== pStyleOld) + '/' + lfStyle.playState,
			'true/running:true/running:true/running');

		/* 6. Reordering animation-name keeps wrapper index synchronized. */
		var reorderEl = document.getElementById('reorder');
		var reorderAnim = reorderEl.getAnimations()[0];
		reorderEl.style.animation = 'move 20s linear, fade 30s linear';
		check('reorder-index-sync',
			reorderAnim.playState + ':' + reorderAnim.effect.getTiming().duration,
			'running:30000');
	} catch (e) {
		console.log('FAIL uncaught: ' + String(e) + (e && e.stack ? ' ' + e.stack : ''));
		failed = 1;
	}
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
});
</script>
</body>
HTML

font=${BROWSER_FONT:-}
if [ -z "$font" ]; then
	for f in /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf /usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf /usr/share/fonts/TTF/DejaVuSans.ttf; do
		if [ -f "$f" ]; then font=$f; break; fi
	done
fi
timeout 60 "$browser" --run --settle-ms=2000 --width=600 --height=400 ${font:+"--font=$font"} "$work/test.html" > "$work/test.out" 2>&1
rc=$?
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if [ "$rc" -eq 0 ] && grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
