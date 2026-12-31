#!/bin/sh
# Checks getAnimations() of CSS animations along scroll and view timelines
# (BROWSER_SCROLL_TIMELINE=on): the timeline objects, times and timing in
# percent, what a script may write, pauses and a timeline that is inactive.
# Last line: browser-scroll-timeline-css-animation-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-timeline-css-animation-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-timeline-css-animation}
name=browser-scroll-timeline-css-animation-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Each scroller is 100px high.  One of 500px of content scrolls 400px (100px
# is 25 percent; a box of 40px and 460px of the rest).  A view timeline's subject starts 200px down and is 40px
# high: cover runs from a scroll of 100px to 240px (170px is 50 percent).
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>css animation timelines</title>
<style>
  body { margin: 0; }
  .scroller { width: 100px; height: 100px; overflow: scroll; }
  .wide { width: 100px; height: 100px; overflow: scroll; scroll-timeline: --named x; }
  .wide > div { width: 500px; height: 10px; }
  .tall { height: 460px; }
  .before { height: 200px; }
  .after { height: 300px; }
  @keyframes k { from { z-index: 0; } to { z-index: 100; } }
  .box { width: 10px; height: 40px; z-index: -1; animation: k linear both; }
  .s { width: 10px; height: 40px; view-timeline: --v; }
  #a, #b { animation-timeline: scroll(); }
  #named { animation-timeline: --named; }
  #own { animation-timeline: view(); }
  #follow { animation-timeline: --v; }
  #none { animation-timeline: none; }
  #unknown { animation-timeline: --nothing; }
  #rooted { animation-timeline: scroll(root); }
  #idle { animation-timeline: scroll(); }
  #held { animation-timeline: scroll(); }
  #self { animation-timeline: scroll(self); }
  #still { margin-top: 50px; animation-timeline: view(); }
  #empty { height: 0; animation-timeline: view(50px); }
  #change { animation-timeline: scroll(); }
  #end { animation: k linear; animation-timeline: view(); animation-range: contain; }
  #offset { position: relative; top: 20px; animation-timeline: view(); }
  #timed { animation: k linear 100s; }
</style>
<div class="scroller" id="s1"><div class="box" id="a"></div><div class="box" id="b"></div><div style="height: 420px"></div></div>
<div class="wide" id="s2"><div><div class="box" id="named"></div></div></div>
<div class="scroller" id="s3"><div class="before"></div><div class="box" id="own"></div><div class="after"></div></div>
<div class="scroller" id="s4"><div class="before"></div><div class="s" id="subject"><div class="box" id="follow"></div></div><div class="after"></div></div>
<div class="scroller" id="s5"><div class="box" id="none"></div><div class="box" id="unknown"></div><div class="tall"></div></div>
<div class="box" id="rooted"></div>
<div class="box" id="self"></div>
<div class="scroller" id="s9"><div class="box" id="still"></div></div>
<div class="scroller" id="s10"><div class="box" id="empty"></div></div>
<div class="scroller" id="s11"><div class="box" id="end"></div></div>
<div class="scroller" id="s12"><div class="before"></div><div class="box" id="offset"></div><div class="after"></div></div>
<div class="scroller" id="s6"><div class="box" id="idle"></div><div id="grow"></div></div>
<div class="scroller" id="s7"><div class="box" id="held"></div><div class="tall"></div></div>
<div class="scroller" id="s8"><div class="box" id="change"></div><div class="tall"></div></div>
<div class="box" id="timed"></div>
<div style="height: 3000px"></div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got !== expected) {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}
function $(id) { return document.getElementById(id); }
function frame() {
	return new Promise(function (resolve) { requestAnimationFrame(function () { requestAnimationFrame(resolve); }); });
}
function percent(label, got, expected) {
	if (got === null || typeof got !== 'object' || got.unit !== 'percent') {
		console.log('FAIL ' + label + ': not a percentage: ' + String(got));
		failed = 1;
		return;
	}
	check(label, Math.round(got.value * 1000) / 1000, expected);
}
function throwsType(label, run) {
	try { run(); } catch (e) { check(label, e.name, 'TypeError'); return; }
	check(label, 'no error', 'TypeError');
}
function anim(id) { return $(id).getAnimations()[0]; }
(async function () {
	await frame();
	$('s1').scrollTop = 100;
	$('s2').scrollLeft = 100;
	$('s3').scrollTop = 170;
	$('s4').scrollTop = 170;
	$('s7').scrollTop = 100;
	$('s12').scrollTop = 170;
	await frame();

	/* The timeline of scroll(): a ScrollTimeline of its own, the same object each time. */
	var a = anim('a'), b = anim('b');
	check('scroll() class', a.timeline instanceof ScrollTimeline, true);
	check('scroll() not a view', a.timeline instanceof ViewTimeline, false);
	check('scroll() source', a.timeline.source === $('s1'), true);
	check('scroll() axis', a.timeline.axis, 'block');
	check('same object', a.timeline === a.timeline, true);
	check('siblings differ', a.timeline !== b.timeline, true);
	percent('timeline time', a.timeline.currentTime, 25);
	percent('currentTime', a.currentTime, 25);
	percent('startTime', a.startTime, 0);
	check('play state', a.playState, 'running');

	/* Its timing: what was written, and what the range makes of it. */
	check('getTiming duration', a.effect.getTiming().duration, 'auto');
	var t = a.effect.getComputedTiming();
	percent('duration', t.duration, 100);
	percent('delay', t.delay, 0);
	percent('endTime', t.endTime, 100);
	percent('activeDuration', t.activeDuration, 100);
	percent('localTime', t.localTime, 25);
	check('progress', Math.round(t.progress * 1000), 250);
	check('currentIteration', t.currentIteration, 0);

	/* A named scroll timeline, view() and a named view timeline. */
	var named = anim('named');
	check('named class', named.timeline instanceof ScrollTimeline, true);
	check('named axis', named.timeline.axis, 'x');
	check('named source', named.timeline.source === $('s2'), true);
	percent('named time', named.currentTime, 25);
	var own = anim('own');
	check('view() class', own.timeline instanceof ViewTimeline, true);
	check('view() subject', own.timeline.subject === $('own'), true);
	check('view() source', own.timeline.source === $('s3'), true);
	percent('view() time', own.currentTime, 50);
	check('startOffset', own.timeline.startOffset.value, 100);
	check('endOffset', own.timeline.endOffset.value, 240);
	var follow = anim('follow');
	check('named view class', follow.timeline instanceof ViewTimeline, true);
	check('named view subject', follow.timeline.subject === $('subject'), true);
	percent('named view time', follow.currentTime, 50);

	/* view() on a scroller with no overflow: the subject's way is 140px, from 50px before the top; a way of no length is inactive. */
	percent('view() without overflow', anim('still').currentTime, 35.714);
	check('view() of no length', anim('empty').currentTime, null);

	/* A relative offset moves the subject along its timeline: cover runs from 120px to 260px. */
	percent('relative subject', anim('offset').currentTime, 35.714);

	/* The end of a range where the scroller can go no further still shows the end, without fill. */
	check('end at the limit', anim('end').effect.getComputedTiming().progress, 1);
	check('end value', getComputedStyle($('end')).zIndex, '100');

	/* scroll(self) of an element that does not scroll: inactive, the element its source. */
	check('self source', anim('self').timeline.source === $('self'), true);
	check('self time', anim('self').currentTime, null);

	/* The root scroller. */
	check('root source', anim('rooted').timeline.source === document.scrollingElement, true);

	/* None and an unknown name: no timeline, no time, still listed. */
	var none = anim('none'), unknown = anim('unknown');
	check('none timeline', none.timeline, null);
	check('unknown timeline', unknown.timeline, null);
	check('none time', none.currentTime, null);
	check('none listed', document.getAnimations().indexOf(none) >= 0, true);
	check('unknown listed', document.getAnimations().indexOf(unknown) >= 0, true);

	/* What a script may write. */
	throwsType('currentTime number', function () { a.currentTime = 10; });
	throwsType('currentTime ms', function () { a.currentTime = CSS.ms(10); });
	throwsType('startTime number', function () { a.startTime = 10; });
	throwsType('currentTime null', function () { a.currentTime = null; });
	a.startTime = CSS.percent(10);
	percent('set startTime', a.startTime, 10);
	percent('current after start', a.currentTime, 15);
	a.currentTime = CSS.percent(50);
	percent('set currentTime', a.currentTime, 50);
	percent('start after current', a.startTime, -25);
	$('s1').scrollTop = 200;
	await frame();
	percent('keeps moving', a.currentTime, 75);

	/* A pause holds the time; a play follows the range again. */
	var held = anim('held');
	held.pause();
	await held.ready;
	$('s7').scrollTop = 200;
	await frame();
	percent('held', held.currentTime, 25);
	check('held state', held.playState, 'paused');
	held.play();
	await held.ready;
	await frame();
	percent('played', held.currentTime, 50);
	$('held').style.animationPlayState = 'paused';
	await frame();
	$('s7').scrollTop = 100;
	await frame();
	percent('paused by style', held.currentTime, 50);

	/* A timeline that is inactive: listed, no time, pending until it has one. */
	var idle = anim('idle'), ready = false;
	idle.ready.then(function () { ready = true; });
	await frame();
	check('idle class', idle.timeline instanceof ScrollTimeline, true);
	check('idle timeline time', idle.timeline.currentTime, null);
	check('idle time', idle.currentTime, null);
	check('idle start', idle.startTime, null);
	check('idle pending', idle.pending, true);
	check('idle ready', ready, false);
	idle.currentTime = null;
	check('idle listed', document.getAnimations().indexOf(idle) >= 0, true);
	$('grow').style.height = '500px';
	await idle.ready;
	await frame();
	check('ready resolved', ready, true);
	percent('active time', idle.currentTime, 0);

	/* Another timeline for the animation: another object, then the document's. */
	var change = anim('change'), first = change.timeline;
	$('change').style.animationTimeline = 'view()';
	await frame();
	check('changed class', change.timeline instanceof ViewTimeline, true);
	check('changed object', change.timeline !== first, true);
	$('change').style.animationTimeline = 'auto';
	await frame();
	check('document timeline again', change.timeline === document.timeline, true);
	check('a number again', typeof change.currentTime, 'number');

	/* A document-timeline animation is as before and takes no percentage. */
	var timed = anim('timed');
	check('document timeline', timed.timeline === document.timeline, true);
	check('number time', typeof timed.currentTime, 'number');
	check('duration', timed.effect.getComputedTiming().duration, 100000);
	throwsType('percent on document', function () { timed.currentTime = CSS.percent(10); });
	throwsType('percent start on document', function () { timed.startTime = CSS.percent(10); });
	console.log(failed ? 'RESULT FAIL' : 'RESULT PASS');
})().catch(function (error) { console.log('FAIL ' + error.name + ': ' + error.message); });
</script>
HTML

BROWSER_SCROLL_TIMELINE=on timeout 60 "$browser" --run --settle-ms=2000 "file://$work/page.html" > "$work/page.out" 2>&1

if ! grep -q 'RESULT PASS' "$work/page.out"; then
	grep 'FAIL\|RESULT' "$work/page.out" | head -60
	echo "$name: FAIL ($work)"
	exit 1
fi

# An animation that moves its own subject (top of a relative box, 0 to 100px).
# Scrolled to 170px: the frame reads 50 percent (top 50px), the layout puts the
# subject there, and the one sample after it gives (170 - 150) / 140 = 14.286
# percent.  Nothing measures again by itself or for a script's question, and
# the page asks for no more updates: it lays out as often in 4s as in 1s.
cat > "$work/moving.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>a subject its animation moves</title>
<style>
  body { margin: 0; }
  .scroller { width: 100px; height: 100px; overflow: scroll; }
  .before { height: 200px; }
  .after { height: 300px; }
  @keyframes m { from { top: 0px; } to { top: 100px; } }
  #moving { position: relative; width: 10px; height: 40px; animation: m linear both; animation-timeline: view(); }
</style>
<div class="scroller" id="s"><div class="before"></div><div id="moving"></div><div class="after"></div></div>
<script>
function time() { return Math.round(document.getElementById('moving').getAnimations()[0].currentTime.value * 1000) / 1000; }
setTimeout(function () { document.getElementById('s').scrollTop = 170; }, 100);
setTimeout(function () {
	var first = time();
	setTimeout(function () {
		var again = time();
		console.log(first === 14.286 && again === 14.286 ? 'RESULT PASS' : 'FAIL moving subject: ' + first + ', ' + again);
	}, 100);
}, 500);
</script>
HTML

short=
for settle in 1000 4000; do
	BROWSER_SCROLL_TIMELINE=on timeout 60 "$browser" --run --stats --settle-ms=$settle "file://$work/moving.html" > "$work/moving.out" 2> "$work/moving.err"
	if ! grep -q 'RESULT PASS' "$work/moving.out"; then
		grep 'FAIL\|RESULT' "$work/moving.out" | head -10
		echo "$name: FAIL ($work)"
		exit 1
	fi
	layouts=$(sed -n 's/.*STATS final .* layout\.count=\([0-9]*\).*/\1/p' "$work/moving.err")
	if [ -z "$layouts" ] || { [ -n "$short" ] && [ "$layouts" != "$short" ]; }; then
		echo "$name: FAIL (layouts: $short then $layouts)"
		exit 1
	fi
	short=$layouts
done
echo "$name: PASS"
exit 0
