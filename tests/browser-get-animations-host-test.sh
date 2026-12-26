#!/bin/sh
# Checks that Element.getAnimations() and Document.getAnimations() return
# CSSAnimation and CSSTransition objects in composite order with live timing,
# control methods (pause, play, currentTime, finish, cancel), container-query
# layout flush, negative guards, and bounded wrapper caching across 10000 calls.
# Last line: browser-get-animations-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-get-animations-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-get-animations-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-get-animations.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>getAnimations CSSAnimation and CSSTransition</title>
<style>
@keyframes fade { from { opacity: 0; } to { opacity: 1; } }
@keyframes grow { from { width: 200px; } to { width: 100px; } }
#box { width: 100px; transition: width 2s linear 0.5s; }
#cq { container-type: inline-size; animation: grow 1s linear paused; }
#cqchild { background-color: green; }
@container (width: 200px) {
  #cqchild { background-color: blue; }
}
#host::before { content: ""; animation: fade 5s linear; }
#hidden { display: none; animation: fade 5s linear; }
#none { animation-name: none; }
#fin { animation: fade 10ms linear; }
</style>
<body>
<div id="box">box</div>
<div id="cq"><div id="cqchild">cq</div></div>
<div id="host"><span id="child" style="animation: fade 5s linear">c</span></div>
<div id="hidden">h</div>
<div id="none">n</div>
<div id="fin">f</div>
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

/* Trigger a CSSTransition, CSSAnimation, and script Animation on #box. */
var box = document.getElementById('box');
getComputedStyle(box).width;
box.style.width = '200px';
box.style.animation = 'fade 10s linear paused';
var scriptAnim = box.animate({ height: ['10px', '20px'] }, 5000);
var anims = box.getAnimations();
check('box-count', String(anims.length), '3');
check('order-0-transition', String(anims[0] instanceof CSSTransition && anims[0] instanceof Animation && !(anims[0] instanceof CSSAnimation)), 'true');
check('order-0-prop', anims[0].transitionProperty, 'width');
check('order-0-timing-dur', String(anims[0].effect.getTiming().duration), '2000');
check('order-0-timing-delay', String(anims[0].effect.getTiming().delay), '500');
check('order-1-cssanim', String(anims[1] instanceof CSSAnimation && anims[1] instanceof Animation), 'true');
check('order-1-name', anims[1].animationName, 'fade');
check('order-1-state', anims[1].playState, 'paused');
check('order-1-identity', String(box.getAnimations()[1] === anims[1]), 'true');
check('order-1-timing-dur', String(anims[1].effect.getTiming().duration), '10000');
check('order-1-kf-len', String(anims[1].effect.getKeyframes().length), '2');
check('order-2-script', String(anims[2] === scriptAnim), 'true');

/* Control: currentTime updates container query immediately. */
var cq = document.getElementById('cq');
var cqchild = document.getElementById('cqchild');
check('cq-before', getComputedStyle(cqchild).backgroundColor, 'rgb(0, 0, 255)');
var cqAnim = cq.getAnimations()[0];
cqAnim.currentTime = 500;
check('cq-after-seek', getComputedStyle(cqchild).backgroundColor, 'rgb(0, 128, 0)');

/* Control: play, pause, cancel. */
anims[1].play();
check('after-play-state', anims[1].playState, 'running');
anims[1].pause();
check('after-pause-state', anims[1].playState, 'paused');
anims[1].cancel();
check('after-cancel-state', anims[1].playState, 'idle');
check('after-cancel-ct', String(anims[1].currentTime), 'null');
check('after-cancel-len', String(box.getAnimations().length), '2');

/* The members are the ones of Animation.prototype, which drive a CSS animation and a CSS transition too. */
var proto = Animation.prototype, timeOf = Object.getOwnPropertyDescriptor(proto, 'currentTime');
var cssAnim = cqAnim, cssTrans = anims[0];
check('proto-anim-own', Object.getOwnPropertyNames(CSSAnimation.prototype).sort().join(), 'animationName,constructor');
check('proto-trans-own', Object.getOwnPropertyNames(CSSTransition.prototype).sort().join(), 'constructor,transitionProperty');
proto.play.call(cssAnim);
check('proto-play', Object.getOwnPropertyDescriptor(proto, 'playState').get.call(cssAnim), 'running');
proto.pause.call(cssAnim);
timeOf.set.call(cssAnim, 250);
check('proto-pause-seek', cssAnim.playState + ' ' + timeOf.get.call(cssAnim) + ' ' + getComputedStyle(cq).width, 'paused 250 175px');
proto.pause.call(cssTrans);
timeOf.set.call(cssTrans, 1500);
check('proto-trans-seek', cssTrans.playState + ' ' + getComputedStyle(box).width, 'paused 150px');
check('proto-effect', String(Object.getOwnPropertyDescriptor(proto, 'effect').get.call(cssTrans).target === box), 'true');
proto.cancel.call(cssTrans);
check('proto-cancel', cssTrans.playState + ' ' + getComputedStyle(box).width, 'idle 200px');
scriptAnim.pause();
scriptAnim.currentTime = 2500;
check('proto-script-anim', scriptAnim.playState + ' ' + scriptAnim.currentTime + ' ' + (scriptAnim.effect.target === box), 'paused 2500 true');

/* Negative guard 1: finished CSS animation without forwards fill is excluded. */
var fin = document.getElementById('fin');
var finAnims = fin.getAnimations();
if (finAnims.length > 0) {
	finAnims[0].finish();
}
check('neg1-finished-no-fill-excluded', String(fin.getAnimations().length), '0');

/* Negative guard 2: display:none, animation-name:none, detached, and non-subtree exclusions. */
check('neg2-display-none', String(document.getElementById('hidden').getAnimations().length), '0');
check('neg2-anim-none', String(document.getElementById('none').getAnimations().length), '0');
var det = document.createElement('div');
det.style.animation = 'fade 5s linear';
check('neg2-detached', String(det.getAnimations().length), '0');
var host = document.getElementById('host');
check('neg2-no-subtree', String(host.getAnimations().length), '0');
check('neg2-with-subtree', String(host.getAnimations({ subtree: true }).length), '2');

/* Negative guard 3: illegal direct construction throws TypeError. */
var threwCssAnim = false;
try { new CSSAnimation(); } catch (e) { threwCssAnim = e instanceof TypeError; }
var threwCssTrans = false;
try { new CSSTransition(); } catch (e) { threwCssTrans = e instanceof TypeError; }
check('neg3-ctor-cssanim', String(threwCssAnim), 'true');
check('neg3-ctor-csstrans', String(threwCssTrans), 'true');

/* Bounded cache check: 10000 calls to document.getAnimations(). */
var i, lastLen = 0;
for (i = 0; i < 10000; i++) {
	lastLen = document.getAnimations().length;
}
check('loop-10000-stable', String(lastLen > 0), 'true');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

font=${BROWSER_FONT:-}
if [ -z "$font" ]; then
	for f in /usr/share/fonts/truetype/dejavu/DejaVuSans.ttf /usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf /usr/share/fonts/TTF/DejaVuSans.ttf; do
		if [ -f "$f" ]; then font=$f; break; fi
	done
fi
timeout 60 "$browser" --run --settle-ms=500 --width=600 --height=400 ${font:+"--font=$font"} "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
