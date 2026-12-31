#!/bin/sh
# Checks the playback of a script's animation on a progress timeline
# (BROWSER_SCROLL_TIMELINE=on): pause, finish, reverse, the playback rate, the
# finished state and its events at the end of the range, the timing such an
# animation may not have, and animation.timeline = another one, beside the
# same calls on the document's timeline where they differ.
# Last line: browser-scroll-timeline-playback-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-timeline-playback-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-timeline-playback}
name=browser-scroll-timeline-playback-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The scrollers are 100px high over 500px: they scroll 400px, so 100px is 25%.
cat > "$work/playback.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>playback on progress timelines</title>
<style>
  body { margin: 0; }
  .scroller { width: 100px; height: 100px; overflow: auto; }
  .tall { height: 500px; }
  .box { width: 10px; height: 10px; }
</style>
<div class="scroller" id="s"><div class="tall"></div></div>
<div class="scroller" id="t"><div class="tall"></div></div>
<div id="boxes"></div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (!Object.is(got, expected)) {
		console.log('FAIL ' + label + ': expected ' + String(expected) + ', got ' + String(got));
		failed = 1;
	}
}
function near(label, value, expected) {
	if (value === null || value === undefined || value.unit !== 'percent' || Math.abs(value.value - expected) > 0.01)
		check(label, value === null || value === undefined ? value : String(value), expected + '%');
}
function about(label, value, expected) {
	if (typeof value !== 'number' || Math.abs(value - expected) > 0.01) check(label, value, expected);
}
function throws(label, type, call) {
	try { call(); check(label, 'no error', type); } catch (error) { check(label, error.name, type); }
}
function $(id) { return document.getElementById(id); }
function box() {
	var div = document.createElement('div');
	div.className = 'box';
	$('boxes').appendChild(div);
	return div;
}
function opacity(anim) { return getComputedStyle(anim.effect.target).opacity; }
function frame() {
	return new Promise(function (resolve) { requestAnimationFrame(function () { requestAnimationFrame(resolve); }); });
}
function task() { return new Promise(function (resolve) { setTimeout(resolve, 0); }); }
function fade() { return [{ opacity: 0 }, { opacity: 1 }]; }
(async function () {
	await frame();
	var s = $('s'), t = $('t');
	var line = new ScrollTimeline({ source: s }), other = new ScrollTimeline({ source: t });
	function make(timing, timeline) {
		return new Animation(new KeyframeEffect(box(), fade(), timing || { duration: 100, fill: 'both' }), timeline || line);
	}
	async function scrollTo(y) { s.scrollTop = y; await frame(); }
	await scrollTo(100);

	/* Pause: an idle one is held at the start of the range, or its end when it runs backwards, and does not scroll. */
	var a = make();
	a.pause();
	near('paused idle', a.currentTime, 0);
	check('pause pending', a.pending, true);
	await a.ready;
	check('pause start', a.startTime, null);
	await scrollTo(200);
	near('paused does not move', a.currentTime, 0);
	check('paused opacity', opacity(a), '0');
	await scrollTo(100);
	var b = make();
	b.playbackRate = -1;
	b.pause();
	near('paused backwards', b.currentTime, 100);

	/* A pause on an inactive timeline waits, and takes the range's time when it is active. */
	t.scrollTop = 100;
	await frame();
	t.style.overflow = 'visible';
	await frame();
	var p = make(null, other);
	p.pause();
	check('no time while inactive', p.currentTime, null);
	await frame();
	check('pause waits', p.pending, true);
	t.style.overflow = 'auto';
	await p.ready;
	near('time of the range', p.currentTime, 25);
	check('no start of a paused', p.startTime, null);

	/* Finish: the end it runs towards, the promise at once, the event in a task. */
	var events = 0, last = null;
	var c = make();
	c.onfinish = function (event) { events++; last = event; };
	var done = false;
	c.finished.then(function () { done = true; });
	c.finish();
	check('finished state', c.playState, 'finished');
	near('finished time', c.currentTime, 100);
	near('finished start', c.startTime, -75);
	check('no event yet', events, 0);
	await c.finished;
	check('promise at once', done, true);
	check('the awaiting script comes before the event', events, 0);
	await task();
	check('one event', events, 1);
	near('event time', last.currentTime, 100);
	near('event timeline time', last.timelineTime, 25);
	c.currentTime = CSS.percent(101);
	c.finish();
	near('finish again goes back to the end', c.currentTime, 100);
	await task();
	check('no second event', events, 1);
	/* A finish() taken back in the same task by cancel() or play() is not told. */
	var gone = 0;
	var x = make(), w = make();
	x.onfinish = w.onfinish = function () { gone++; };
	x.finish();
	x.cancel();
	w.finish();
	w.play();
	await task();
	await frame();
	check('no event after cancel or play', gone, 0);
	var twice = 0;
	var q = make();
	q.onfinish = function () { twice++; };
	q.finish();
	q.cancel();
	q.finish();
	await task();
	check('one event for the second finish', twice, 1);
	var r = make();
	r.playbackRate = -1;
	r.finish();
	near('backwards finish', r.currentTime, 0);
	near('backwards finish start', r.startTime, 25);
	var z = make();
	z.playbackRate = 0;
	throws('finish at rate 0', 'InvalidStateError', function () { z.finish(); });
	t.style.overflow = 'visible';
	await frame();
	var held = make(null, other);
	held.finish();
	check('finish while inactive pauses', held.playState, 'paused');
	near('finish while inactive time', held.currentTime, 100);
	throws('reverse while inactive', 'InvalidStateError', function () { held.reverse(); });
	t.style.overflow = 'auto';
	await frame();

	/* Reverse: the rate turns at the next sample, the start at the other end; a standing one keeps 0. */
	var v = make();
	v.play();
	await v.ready;
	v.currentTime = CSS.percent(40);
	v.reverse();
	check('rate before the sample', v.playbackRate, 1);
	await v.ready;
	check('reversed rate', v.playbackRate, -1);
	near('reversed start', v.startTime, 100);
	near('reversed time', v.currentTime, 75);
	var y = make();
	y.playbackRate = 0;
	y.reverse();
	await y.ready;
	check('standing rate', y.playbackRate, 0);

	/* The rate keeps the start time, taken from the other end when the direction turns. */
	var m = make();
	m.play();
	await m.ready;
	m.playbackRate = 2;
	near('doubled', m.currentTime, 50);
	m.playbackRate = -1;
	near('turned', m.currentTime, 75);
	near('turned start', m.startTime, 100);
	m.playbackRate = 1;
	m.startTime = CSS.percent(5);
	m.playbackRate = 2;
	near('written start kept', m.currentTime, 40);
	m.playbackRate = 0;
	near('rate 0 keeps the start', m.currentTime, 0);
	/* The document's timeline keeps the time instead. */
	var doc = box().animate(fade(), { duration: 100000, fill: 'both' });
	await doc.ready;
	doc.currentTime = 5000;
	doc.playbackRate = 2;
	about('document time kept', doc.currentTime, 5000);
	var u = make();
	u.play();
	await u.ready;
	u.updatePlaybackRate(2);
	check('rate waits', u.playbackRate, 1);
	check('update pending', u.pending, true);
	await u.ready;
	check('rate updated', u.playbackRate, 2);
	near('time kept by the update', u.currentTime, 25);

	/* The finished state at the end of the range: one event for each time it gets there, in the frame that reaches it. */
	var order = [];
	var g = make();
	g.onfinish = function () { order.push('event'); };
	g.play();
	await g.ready;
	var first = g.finished;
	first.then(function () { order.push('promise'); });
	s.scrollTop = 400;
	await new Promise(function (resolve) {
		requestAnimationFrame(async function () {
			/* The microtasks of this frame's first callback: no task has run since the sample. */
			await null;
			await null;
			await null;
			check('told in the frame', order.join(), 'promise,event');
			resolve();
		});
	});
	check('at the end', g.playState, 'finished');
	near('end time', g.currentTime, 100);
	for (var i = 0; i < 10; i++) await scrollTo(400);
	await task();
	check('events at a standing end', order.join(), 'promise,event');
	check('same promise', g.finished === first, true);
	await scrollTo(200);
	check('back to running', g.playState, 'running');
	near('back time', g.currentTime, 50);
	check('new promise', g.finished === first, false);
	await scrollTo(400);
	await task();
	check('events again', order.join(), 'promise,event,event');
	await scrollTo(100);
	var h = make();
	h.play();
	await h.ready;
	h.currentTime = CSS.percent(200);
	await scrollTo(300);
	near('seeked past the end stays', h.currentTime, 200);
	await scrollTo(100);
	var seen = 0;
	var k = make();
	k.play();
	await k.ready;
	k.onfinish = function () { seen++; };
	k.finished.then(function () { seen++; });
	k.currentTime = CSS.percent(100);
	k.currentTime = CSS.percent(0);
	await frame();
	await task();
	check('a seek back is not told', seen, 0);

	/* The timing: an animation on a progress timeline has an end. */
	throws('iterations', 'TypeError', function () { make({ duration: 1, iterations: Infinity }); });
	throws('delay', 'TypeError', function () { make({ delay: Infinity }); });
	throws('end delay', 'TypeError', function () { box().animate(fade(), { timeline: line, endDelay: -Infinity }); });
	var forever = make({ duration: Infinity });
	near('infinite duration fills the range', forever.effect.getComputedTiming().duration, 100);
	throws('update iterations', 'TypeError', function () { forever.effect.updateTiming({ iterations: Infinity }); });
	throws('update delay', 'TypeError', function () { forever.effect.updateTiming({ delay: NaN }); });
	throws('update iteration start', 'TypeError', function () { forever.effect.updateTiming({ iterationStart: -1 }); });
	check('nothing changed', forever.effect.getTiming().iterations, 1);
	forever.effect.updateTiming({ delay: 5 });
	check('delay as written', forever.effect.getComputedTiming().delay, 5);
	var endless = box().animate(fade(), { duration: 100, iterations: Infinity });
	throws('endless to scroll', 'TypeError', function () { endless.timeline = line; });
	check('timeline kept', endless.timeline === document.timeline, true);
	throws('not a timeline', 'TypeError', function () { endless.timeline = {}; });

	/* A paused one keeps its share of the length from timeline to timeline. */
	var e = box().animate(fade(), { duration: 1000, fill: 'both' });
	e.pause();
	await e.ready;
	e.currentTime = 500;
	e.timeline = line;
	check('paused after the switch', e.playState, 'paused');
	near('half on the scroll', e.currentTime, 50);
	check('half opacity', opacity(e), '0.5');
	e.timeline = document.timeline;
	about('half on the document', e.currentTime, 500);
	e.timeline = null;
	about('held with no timeline', e.currentTime, 500);
	e.timeline = line;
	near('half again', e.currentTime, 50);
	/* A running one is aligned with the range, and carries its share back. */
	var f = box().animate(fade(), { duration: 1000, fill: 'both' });
	await f.ready;
	f.timeline = line;
	check('pending on the new timeline', f.pending, true);
	await f.ready;
	near('aligned', f.currentTime, 25);
	check('aligned opacity', opacity(f), '0.25');
	f.timeline = line;
	check('same timeline does nothing', f.pending, false);
	f.timeline = document.timeline;
	about('no jump to the document', f.currentTime, 250);
	check('still running', f.playState, 'running');
	f.timeline = null;
	check('no time without a timeline', f.currentTime, null);

	console.log(failed ? 'RESULT FAIL' : 'RESULT PASS');
})().catch(function (error) { console.log('FAIL ' + error.name + ': ' + error.message + ' ' + error.stack); console.log('RESULT FAIL'); });
</script>
HTML

BROWSER_SCROLL_TIMELINE=on timeout 60 "$browser" --run --settle-ms=4000 "file://$work/playback.html" > "$work/playback.out" 2>&1
if grep -q 'RESULT PASS' "$work/playback.out"; then
	echo "$name: PASS"
	exit 0
fi
grep 'FAIL\|RESULT\|rror' "$work/playback.out" | head -60
echo "$name: FAIL ($work)"
exit 1
