#!/bin/sh
# Checks the events of CSS animations along scroll and view timelines
# (BROWSER_SCROLL_TIMELINE=on): animationstart, animationiteration,
# animationend and animationcancel as the scroll moves the animation through
# its range, that the events of an animation along the document's time are as
# before, the playback rate of such an animation (playbackRate,
# updatePlaybackRate, reverse()), and rangeStart and rangeEnd of a CSSAnimation: what they read, what
# a script writes, which the style no longer changes, and the writes that
# nothing takes (a removed element, a removed frame, a document with no view).
# Last line: browser-scroll-timeline-events-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-timeline-events-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-timeline-events}
name=browser-scroll-timeline-events-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Each scroller is 100px high over a subject of 40px that starts 200px down:
# contain (the subject whole in view) runs from a scroll of 140px to 200px.
# 0 is before it, 170 in it, 250 after it.  Of three iterations each takes
# 20px of the range.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>events of animation timelines</title>
<style>
  body { margin: 0; }
  .scroller { width: 100px; height: 100px; overflow: scroll; }
  .before { height: 200px; }
  .after { height: 300px; }
  .box { width: 10px; height: 40px; }
  @keyframes k { from { z-index: 0; } to { z-index: 100; } }
  .one { animation: k linear; animation-timeline: view(); animation-range: contain; }
  .three { animation: k linear 3; animation-timeline: view(); animation-range: contain; }
  .none { animation: k linear; animation-timeline: none; }
  .timed { animation: k 0.2s linear; }
  .wide { animation-range: cover; }
  .still { animation: k linear; animation-timeline: scroll(self); }
</style>
<div class="scroller" id="s1"><div class="before"></div><div class="box one" id="one"></div><div class="after"></div></div>
<div class="scroller" id="s2"><div class="before"></div><div class="box three" id="three"></div><div class="after"></div></div>
<div class="scroller" id="s3"><div class="before"></div><div class="box none" id="none"></div><div class="after"></div></div>
<div class="box" id="timed"></div>
<div class="scroller" id="s4"><div class="before"></div><div class="box one" id="four"></div><div class="after"></div></div>
<div class="scroller" id="s5"><div class="before"></div><div class="box one" id="five"></div><div class="after"></div></div>
<div class="box still" id="still"></div>
<iframe id="frame" width="300" height="300" srcdoc="<style>body{margin:0}#s{width:100px;height:100px;overflow:scroll}@keyframes k{to{z-index:100}}#b{width:10px;height:40px;animation:k linear;animation-timeline:view()}</style><div id=s><div style='height:200px'></div><div id=b></div><div style='height:300px'></div></div>"></iframe>
<script>
var failed = 0;
var seen = {};
function check(label, got, expected) {
	if (got !== expected) {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}
function $(id) { return document.getElementById(id); }
['animationstart', 'animationiteration', 'animationend', 'animationcancel'].forEach(function (type) {
	document.addEventListener(type, function (e) {
		var list = seen[e.target.id] || (seen[e.target.id] = []);
		list.push(type.slice(9) + ':' + e.elapsedTime);
	});
});
function frame() {
	return new Promise(function (resolve) {
		requestAnimationFrame(function () { requestAnimationFrame(function () { setTimeout(resolve, 30); }); });
	});
}
/* What an element's events were since the last take. */
function take(id) {
	var list = (seen[id] || []).join(' ');
	seen[id] = [];
	return list;
}
async function at(id, scroll) {
	$(id).scrollTop = scroll;
	await frame();
	await frame();
}
(async function () {
	await frame();
	await frame();
	check('no events at load', take('one') + take('three') + take('none'), '');

	/* Before, in, after, in, before. */
	await at('s1', 170);
	check('into the range', take('one'), 'start:0');
	await at('s1', 250);
	check('past it', take('one'), 'end:0');
	await at('s1', 170);
	check('back into it', take('one'), 'start:0');
	await at('s1', 0);
	check('back before it', take('one'), 'end:0');

	/* One scroll over the whole range, each way. */
	await at('s1', 250);
	check('over it forwards', take('one'), 'start:0 end:0');
	await at('s1', 0);
	check('over it backwards', take('one'), 'start:0 end:0');

	/* Three iterations: one event for the iterations a scroll passes. */
	await at('s2', 145);
	check('first iteration', take('three'), 'start:0');
	await at('s2', 165);
	check('second iteration', take('three'), 'iteration:0');
	await at('s2', 185);
	check('third iteration', take('three'), 'iteration:0');
	await at('s2', 145);
	check('two back at once', take('three'), 'iteration:0');
	await at('s2', 250);
	check('after the last', take('three'), 'end:0');

	/* No timeline: no events. */
	await at('s3', 170);
	await at('s3', 250);
	check('none', take('none'), '');

	/* One that goes while before or in its range is cancelled. */
	await at('s1', 170);
	take('one');
	$('one').classList.remove('one');
	await frame();
	await frame();
	check('cancelled in the range', take('one'), 'cancel:0');
	$('one').classList.add('one');
	await at('s1', 0);
	take('one');
	$('one').classList.remove('one');
	await frame();
	await frame();
	check('removed before the range', take('one'), 'cancel:0');

	/* The range a script reads and writes. */
	function edge(label, value, name, number, unit) {
		if (value === 'normal' || value === null) { check(label, value, name + ' ' + number + unit); return; }
		check(label, String(value.rangeName) + ' ' + Math.round(value.offset.value * 1000) / 1000 + value.offset.unit, name + ' ' + number + unit);
	}
	function throwsType(label, run) {
		try { run(); } catch (e) { check(label, e.name, 'TypeError'); return; }
		check(label, 'no error', 'TypeError');
	}
	await at('s4', 170);
	take('four');
	var four = $('four').getAnimations()[0];
	edge('start of the style', four.rangeStart, 'contain', 0, 'percent');
	edge('end of the style', four.rangeEnd, 'contain', 100, 'percent');
	check('running', four.playState, 'running');

	/* Written: entry is from a scroll of 100px to 140px, so it is past it at once, and ends. */
	four.rangeStart = 'entry';
	four.rangeEnd = { rangeName: 'entry', offset: CSS.percent(100) };
	check('past a written range', four.playState, 'finished');
	edge('written start', four.rangeStart, 'entry', 0, 'percent');
	edge('written end', four.rangeEnd, 'entry', 100, 'percent');
	await frame();
	await frame();
	check('ended by a write', take('four'), 'end:0');
	await at('s4', 120);
	check('running in the written range', four.playState, 'running');
	check('its time', Math.round(four.currentTime.value * 1000), 14286);
	check('its duration', Math.round(four.effect.getComputedTiming().duration.value * 1000), 28571);
	check('started again', take('four'), 'start:0');

	/* The style no longer changes what was written; the other edge it still does. */
	$('four').classList.add('wide');
	await frame();
	edge('start kept', four.rangeStart, 'entry', 0, 'percent');
	edge('end kept', four.rangeEnd, 'entry', 100, 'percent');
	$('four').classList.remove('wide');

	/* The forms of a write, and what is none. */
	four.rangeStart = '25%';
	edge('an offset alone', four.rangeStart, 'null', 25, 'percent');
	four.rangeStart = CSS.px(10);
	edge('a numeric value', four.rangeStart, 'null', 10, 'px');
	four.rangeStart = { offset: CSS.percent(20) };
	edge('an offset in an object', four.rangeStart, 'null', 20, 'percent');
	four.rangeStart = 'contain calc(10% + 5px)';
	check('a calculation', four.rangeStart.offset instanceof CSSMathSum, true);
	four.rangeStart = 'normal';
	check('normal', four.rangeStart, 'normal');
	throwsType('a number', function () { four.rangeStart = 5; });
	throwsType('another word', function () { four.rangeStart = 'middle'; });
	throwsType('a number in an object', function () { four.rangeEnd = { rangeName: 'entry', offset: 5 }; });
	throwsType('two entries', function () { four.rangeEnd = 'entry, exit'; });
	check('unchanged by a wrong one', four.rangeStart, 'normal');

	/* One along the document's time: no range, and a write does not move it. */
	$('timed').classList.add('timed');
	await frame();
	var timed = $('timed').getAnimations()[0];
	check('document range', timed.rangeStart, 'normal');
	timed.rangeStart = '50%';
	edge('document range written', timed.rangeStart, 'null', 50, 'percent');
	check('document duration', timed.effect.getComputedTiming().duration, 200);
	$('timed').classList.remove('timed');
	await frame();
	await frame();
	take('timed');

	/* The playback rate: contain is 42.857% long, a scroll of 155px a quarter into it. */
	function ms(animation) { var time = animation.currentTime; return time === null ? null : Math.round(time.value * 1000); }
	function z() { return getComputedStyle($('five')).zIndex; }
	await at('s5', 155);
	take('five');
	var five = $('five').getAnimations()[0];
	check('forwards', five.playbackRate + ' ' + ms(five) + ' ' + z(), '1 10714 25');
	five.playbackRate = -1;
	check('backwards', five.playbackRate + ' ' + ms(five) + ' ' + z() + ' ' + five.playState, '-1 32143 75 running');
	await frame();
	check('no event as it turns', take('five'), '');
	await at('s5', 250);
	check('finished backwards', ms(five) + ' ' + five.playState, '0 finished');
	check('ended backwards', take('five'), 'end:0');
	await at('s5', 0);
	check('over it, backwards', take('five'), 'start:0 end:0');
	await at('s5', 155);
	take('five');

	five.reverse();
	await five.ready;
	await frame();
	check('reversed', five.playbackRate + ' ' + ms(five) + ' ' + z(), '1 10714 25');
	five.updatePlaybackRate(-1);
	check('not at once', five.playbackRate, 1);
	await five.ready;
	await frame();
	check('updated', five.playbackRate + ' ' + ms(five) + ' ' + z(), '-1 32143 75');

	/* At a rate of 0 its time stands, and follows the range again after. */
	five.playbackRate = 0;
	await at('s5', 170);
	check('standing', five.playbackRate + ' ' + ms(five) + ' ' + five.playState, '0 32143 running');
	five.playbackRate = 1;
	check('going again', ms(five), 21429);

	/* Turned while paused: the time is kept, and a play takes it from the range. */
	await at('s5', 155);
	five.pause();
	five.playbackRate = -1;
	await at('s5', 170);
	check('paused and turned', ms(five) + ' ' + five.playState, '10714 paused');
	five.play();
	await five.ready;
	await frame();
	check('played backwards', ms(five) + ' ' + five.playState, '21429 running');

	/* A time a script writes runs backwards from it. */
	five.currentTime = CSS.percent(20);
	await at('s5', 155);
	check('from a written time', ms(five), 30714);
	five.finish();
	check('finish backwards', ms(five) + ' ' + five.playState, '0 finished');

	/* A timeline with no time takes no reverse(); one along the document's time takes no rate. */
	var still = $('still').getAnimations()[0];
	try { still.reverse(); check('reverse without a time', 'no error', 'InvalidStateError'); }
	catch (e) { check('reverse without a time', e.name, 'InvalidStateError'); }
	$('timed').classList.add('timed');
	await frame();
	var plain = $('timed').getAnimations()[0];
	plain.playbackRate = -1;
	plain.updatePlaybackRate(2);
	plain.reverse();
	check('document rate', plain.playbackRate, 1);
	$('timed').classList.remove('timed');
	await frame();
	await frame();
	take('timed');

	/* A frame's document takes a write; one removed takes none, without an error. */
	var inner = $('frame').contentDocument, framed = inner.getElementById('b').getAnimations()[0];
	framed.rangeStart = 'entry 50%';
	edge('frame write', framed.rangeStart, 'entry', 50, 'percent');
	$('frame').remove();
	try { framed.rangeStart = '10%'; framed.rangeEnd = 'exit'; String(framed.rangeStart); }
	catch (e) { check('removed frame', e.name, 'no error'); }
	var gone = $('four').getAnimations()[0];
	$('four').remove();
	try { gone.rangeStart = '10%'; check('removed element', gone.rangeStart, 'normal'); }
	catch (e) { check('removed element error', e.name, 'no error'); }

	/* A document with no view has no CSS animations to reach. */
	var detached = document.implementation.createHTMLDocument('d');
	detached.body.innerHTML = '<style>@keyframes k{to{z-index:1}}div{animation:k 1s;animation-timeline:view()}</style><div></div>';
	check('detached document', detached.querySelector('div').getAnimations().length, 0);

	/* An animation along the document's time: its events as before. */
	$('timed').classList.add('timed');
	await new Promise(function (resolve) { setTimeout(resolve, 600); });
	check('document time', take('timed'), 'start:0 end:0.2');
	console.log(failed ? 'RESULT FAIL' : 'RESULT PASS');
})().catch(function (error) { console.log('FAIL ' + error.name + ': ' + error.message); });
</script>
HTML

BROWSER_SCROLL_TIMELINE=on timeout 60 "$browser" --run --settle-ms=4000 "file://$work/page.html" > "$work/page.out" 2>&1

if ! grep -q 'RESULT PASS' "$work/page.out"; then
	grep 'FAIL\|RESULT' "$work/page.out" | head -60
	echo "$name: FAIL ($work)"
	exit 1
fi
echo "$name: PASS"
exit 0
