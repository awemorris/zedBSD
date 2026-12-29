#!/bin/sh
# Checks CSS animation and transition sync/control ordering, mixed control and
# style mutations (including inside iframes and with container queries),
# composite tree-order sorting for transitions and keyframe animations, and
# scientific-notation duration parsing.
# Last line: browser-get-animations-sync-control-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-get-animations-sync-control-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-get-animations-sync-control-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-get-animations-sync-control.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>getAnimations sync, control, order, and large durations</title>
<style>
@keyframes fade { from { opacity: 0; } to { opacity: 1; } }
@keyframes grow { from { width: 200px; } to { width: 100px; } }
@keyframes shift { from { margin-top: 0px; } to { margin-top: 10px; } }
div, span, i { box-sizing: border-box; }
.box { width: 20px; height: 10px; }
.anim { width: 20px; height: 10px; animation: fade 10s linear; }
.tr { width: 20px; height: 10px; opacity: 1; color: red; transition: opacity 10s linear, color 10s linear; }
#cq { container-type: inline-size; width: 200px; height: 20px; animation: grow 1s linear paused; }
#cqchild { animation: fade 10s linear; }
@container (width < 200px) {
  #cqchild { animation: none; }
}
#ord_parent::before { content: ""; animation: shift 10s linear; opacity: 1; transition: opacity 10s linear; }
#ord_parent::after { content: ""; animation: shift 10s linear; opacity: 1; transition: opacity 10s linear; }
#ord_parent.go::before { opacity: 0; }
#ord_parent.go::after { opacity: 0; }
#iframe_a, #iframe_b { width: 300px; height: 100px; border: 0; }
</style>
<body>
<div id="sec_basic">
  <div id="new_anim" class="box"></div>
  <div id="short_el" class="anim"></div>
  <div id="ext_el" style="width:20px;height:10px;animation:fade 50ms linear forwards"></div>
</div>
<div id="sec_mix">
  <div id="mix_c1" class="anim"></div>
  <div id="mix_c2" class="anim"></div>
  <div id="mix_c3" class="anim"></div>
  <div id="mix_c4" class="anim"></div>
  <div id="mix_s1" class="anim"></div>
  <div id="mix_s2" class="anim"></div>
  <div id="mix_s3" class="anim"></div>
  <div id="mix_s4" class="box"></div>
</div>
<div id="sec_rm">
  <div id="rm_a" class="anim"></div>
  <div id="rm_b" class="anim"></div>
  <div id="rm_fin" class="anim"></div>
  <div id="rm_t1" class="tr"></div>
  <div id="rm_t2" class="tr"></div>
  <div id="rm_t3" class="tr"></div>
</div>
<div id="sec_ord">
  <div id="ord_parent" class="tr" style="animation: shift 10s linear">
    <div id="ord_c1" class="tr" style="animation: shift 10s linear">
      <span id="ord_gc1" class="tr" style="animation: shift 10s linear"></span>
    </div>
    <div id="ord_c2" class="tr" style="animation: shift 10s linear"></div>
  </div>
  <div id="ord_sib" class="tr" style="animation: shift 10s linear"></div>
</div>
<div id="sec_big"></div>
<iframe id="iframe_a" srcdoc='<!DOCTYPE html><style>@keyframes f{from{opacity:0}to{opacity:1}}.a{width:10px;height:10px;animation:f 10s linear}@media (max-width:150px){#m{animation:none}}</style><div id="i1" class="a"></div><div id="i2" class="a"></div><div id="i3" class="a"></div><div id="m" class="a"></div>'></iframe>
<iframe id="iframe_b" srcdoc='<!DOCTYPE html><style>@keyframes f{from{opacity:0}to{opacity:1}}#h{width:10px;height:10px;animation:f 10s linear}</style><div id="h"></div>'></iframe>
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

		/* 1. Immediate read after style mutation. */
		var newEl = document.getElementById('new_anim');
		newEl.style.animation = 'fade 8s linear';
		var newList = newEl.getAnimations();
		check('style-new-anim-count', String(newList.length), '1');
		check('style-new-anim-dur', String(newList[0].effect.getTiming().duration), '8000');

		var shortEl = document.getElementById('short_el');
		var shortAnim = shortEl.getAnimations()[0];
		var extEl = document.getElementById('ext_el');
		var extAnim = extEl.getAnimations()[0];
		await extAnim.finished;
		await waitMs(120);

		shortEl.style.animationDuration = '0.05s';
		check('style-shorten-state', shortAnim.playState, 'finished');
		check('style-shorten-ct', String(Math.round(shortAnim.currentTime)), '50');

		extEl.style.animationDuration = '10s';
		check('style-extend-state', extAnim.playState, 'running');
		check('style-extend-ct-gt50', String(extAnim.currentTime > 50), 'true');

		/* 2. control -> style change -> control -> read. */
		var mc1El = document.getElementById('mix_c1');
		var mc2El = document.getElementById('mix_c2');
		var mc3El = document.getElementById('mix_c3');
		var mc4El = document.getElementById('mix_c4');
		var mc1 = mc1El.getAnimations()[0];
		var mc2 = mc2El.getAnimations()[0];
		var mc3 = mc3El.getAnimations()[0];
		var mc4 = mc4El.getAnimations()[0];

		/* Non-pre-syncing control (currentTime) after style change must not mask the style change. */
		mc1.pause();
		mc2El.style.animationName = 'none';
		mc1.currentTime = 500;
		check('ctrl-style-seek-read-removed', mc2.playState, 'idle');

		/* Shortening duration between two controls must flush before reading state and currentTime. */
		mc3.pause();
		mc4El.style.animationDuration = '0.05s';
		mc3.currentTime = 500;
		check('ctrl-style-seek-read-short-state', mc4.playState, 'finished');
		check('ctrl-style-seek-read-short-ct', String(Math.round(mc4.currentTime)), '50');

		/* Pre-syncing control (pause) after style change must flush and preserve the new duration. */
		mc3.play();
		mc1El.style.animationDuration = '0.05s';
		mc3.pause();
		check('ctrl-style-pause-read-dur', String(mc1.effect.getTiming().duration), '50');

		/* 3. style change -> control -> read. */
		var ms1El = document.getElementById('mix_s1');
		var ms2El = document.getElementById('mix_s2');
		var ms3El = document.getElementById('mix_s3');
		var ms4El = document.getElementById('mix_s4');
		var ms1 = ms1El.getAnimations()[0];
		var ms2 = ms2El.getAnimations()[0];
		var ms3 = ms3El.getAnimations()[0];

		ms1El.style.animationName = 'none';
		ms2.currentTime = 400;
		check('style-seek-read-removed', ms1.playState, 'idle');

		ms3El.style.animationDuration = '0.05s';
		ms2.currentTime = 600;
		check('style-seek-read-short-state', ms3.playState, 'finished');
		check('style-seek-read-short-ct', String(Math.round(ms3.currentTime)), '50');

		ms4El.style.animation = 'fade 6s linear';
		ms2.pause();
		check('style-pause-read-list', String(ms4El.getAnimations().length), '1');

		/* 4. Control removing or finishing animations followed by reads. */
		var rmA = document.getElementById('rm_a').getAnimations()[0];
		var rmB = document.getElementById('rm_b').getAnimations()[0];
		var rmFin = document.getElementById('rm_fin').getAnimations()[0];
		var rmT1El = document.getElementById('rm_t1');
		var rmT2El = document.getElementById('rm_t2');
		var rmT3El = document.getElementById('rm_t3');
		getComputedStyle(rmT1El).opacity;
		getComputedStyle(rmT2El).opacity;
		getComputedStyle(rmT3El).opacity;
		rmT1El.style.opacity = '0';
		rmT2El.style.opacity = '0';
		rmT3El.style.opacity = '0';
		var rmT1 = rmT1El.getAnimations()[0];
		var rmT2 = rmT2El.getAnimations()[0];
		var rmT3 = rmT3El.getAnimations()[0];

		rmA.cancel();
		check('ctrl-cancel-anim-state', rmA.playState + ':' + String(rmA.currentTime), 'idle:null');
		check('ctrl-cancel-anim-peer', rmB.playState, 'running');
		rmFin.finish();
		check('ctrl-finish-anim-state', rmFin.playState, 'finished');
		rmT1.cancel();
		rmT2.finish();
		rmT3.pause();
		rmT3.currentTime = 999999;
		check('ctrl-tr-removed-states', rmT1.playState + ':' + rmT2.playState + ':' + rmT3.playState, 'idle:finished:paused');
		var secRmList = document.getElementById('sec_rm').getAnimations({ subtree: true });
		check('ctrl-rm-remaining-list', String(secRmList.length) + ':' + (secRmList[0] === rmB), '1:true');

		/* 5. Iframe sequential controls, iframe style changes, and parent resizing/hiding iframe. */
		var fa = document.getElementById('iframe_a');
		var faDoc = fa.contentDocument;
		var faList = faDoc.getAnimations();
		check('iframe-init-count', String(faList.length), '4');
		faList.forEach(function (a) { a.pause(); });
		check('iframe-batch-pause', faList.map(function (a) { return a.playState; }).join(','), 'paused,paused,paused,paused');
		faList.forEach(function (a) { a.play(); });
		check('iframe-batch-play', faList.map(function (a) { return a.playState; }).join(','), 'running,running,running,running');

		var fi1El = faDoc.getElementById('i1');
		var fi2El = faDoc.getElementById('i2');
		var fi3El = faDoc.getElementById('i3');
		var fmEl = faDoc.getElementById('m');
		var fi1 = fi1El.getAnimations()[0];
		var fi2 = fi2El.getAnimations()[0];
		var fi3 = fi3El.getAnimations()[0];
		var fm = fmEl.getAnimations()[0];

		/* Wait past 50ms so shortening fi3 to 0.05s finishes it immediately on flush. */
		await waitMs(100);

		/* iframe control -> iframe style change -> iframe control -> read. */
		fi1.pause();
		fi2El.style.animationName = 'none';
		fi1.currentTime = 300;
		check('iframe-ctrl-style-seek-read', fi2.playState, 'idle');

		/* iframe style change -> iframe control -> read. */
		fi3El.style.animationDuration = '0.05s';
		fi1.currentTime = 400;
		check('iframe-style-seek-read', fi3.playState, 'finished');

		/* iframe control -> parent resizes iframe (and lays out parent) -> @media cancels #m. */
		fi1.pause();
		fa.style.width = '100px';
		fa.offsetWidth;
		check('iframe-parent-resize-media', fm.playState, 'idle');

		/* iframe control -> parent hides iframe -> read sees idle. */
		var fb = document.getElementById('iframe_b');
		var fbDoc = fb.contentDocument;
		var fh = fbDoc.getAnimations()[0];
		fh.pause();
		fb.style.display = 'none';
		check('iframe-parent-display-none', fh.playState, 'idle');

		/* 6. Composite tree order for transitions and CSS animations (including pseudo-elements and generations). */
		var ordSec = document.getElementById('sec_ord');
		var ordParent = document.getElementById('ord_parent');
		var ordC1 = document.getElementById('ord_c1');
		var ordGc1 = document.getElementById('ord_gc1');
		var ordC2 = document.getElementById('ord_c2');
		var ordSib = document.getElementById('ord_sib');
		[ordParent, ordC1, ordGc1, ordC2, ordSib].forEach(function (el) {
			getComputedStyle(el).opacity;
			getComputedStyle(el).color;
		});
		getComputedStyle(ordParent, '::before').opacity;
		getComputedStyle(ordParent, '::after').opacity;

		/* Trigger transitions in reverse tree order and across two style events on ord_c1. */
		ordSib.style.opacity = '0';
		ordC2.style.opacity = '0';
		ordGc1.style.opacity = '0';
		ordC1.style.opacity = '0';
		ordParent.style.opacity = '0';
		ordParent.classList.add('go');
		getComputedStyle(ordC1).opacity;
		ordC1.style.color = 'blue';

		var ordList = ordSec.getAnimations({ subtree: true });
		var ordKeys = ordList.map(function (a) {
			var kind = a instanceof CSSTransition ? 'T:' + a.transitionProperty : 'A:' + a.animationName;
			var pseudo = a.effect.pseudoElement || '';
			return kind + '@' + a.effect.target.id + pseudo;
		});
		var wantOrd = [
			'T:opacity@ord_parent',
			'T:opacity@ord_parent::before',
			'T:opacity@ord_parent::after',
			'T:opacity@ord_c1',
			'T:color@ord_c1',
			'T:opacity@ord_gc1',
			'T:opacity@ord_c2',
			'T:opacity@ord_sib',
			'A:shift@ord_parent',
			'A:shift@ord_parent::before',
			'A:shift@ord_parent::after',
			'A:shift@ord_c1',
			'A:shift@ord_gc1',
			'A:shift@ord_c2',
			'A:shift@ord_sib'
		];
		check('composite-tree-order', ordKeys.join(','), wantOrd.join(','));

		/* 7. Container query updated by animation control (add container only after other tests). */
		var cqHost = document.createElement('div');
		cqHost.id = 'cq';
		var cqChild = document.createElement('div');
		cqChild.id = 'cqchild';
		cqHost.appendChild(cqChild);
		document.body.appendChild(cqHost);
		cqHost.offsetWidth;
		var cqAnim = cqHost.getAnimations()[0];
		var cqChildAnim = cqChild.getAnimations()[0];
		check('cq-before-ctrl', cqChildAnim.playState, 'running');
		cqAnim.currentTime = 500;
		check('cq-after-ctrl-seek', cqChildAnim.playState, 'idle');

		/* 8. Large durations serialized in scientific notation (e.g. 1e+06s). */
		var bigSec = document.getElementById('sec_big');
		var bigCases = [
			['100000s', 100000000],
			['999999s', 999999000],
			['1000000s', 1000000000],
			['2000000s', 2000000000],
			['3000000s', 3000000000],
			['10000000s', 10000000000]
		];
		for (var bi = 0; bi < bigCases.length; bi++) {
			var bd = document.createElement('div');
			bd.style.animation = 'fade ' + bigCases[bi][0] + ' linear';
			bigSec.appendChild(bd);
			var ba = bd.getAnimations()[0];
			var bPending = await isPending(ba.finished);
			check('big-dur-' + bigCases[bi][0],
				ba.playState + ':' + ba.effect.getTiming().duration + ':' + bPending,
				'running:' + bigCases[bi][1] + ':true');
		}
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
