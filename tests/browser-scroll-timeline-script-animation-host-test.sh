#!/bin/sh
# Checks the animations scripts make on a progress timeline
# (BROWSER_SCROLL_TIMELINE=on): element.animate and new Animation with a
# ScrollTimeline follow the scroll; the times are percentages; a play waits
# for the timeline to be active; currentTime and startTime move the start; an
# inactive timeline gives no effect; a finished one runs again on the way
# back; a target without a box, a cancelled one of two and a document
# animation beside them.  Then
# tests/browser-scroll-timeline-script-animation-host-test.c, which counts the
# calls a scroll makes, also after elements are removed and animations
# cancelled.
# Last line: browser-scroll-timeline-script-animation-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-timeline-script-animation-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
build=${BUILD_DIR:-$root/build/browser-linux}
work=${1:-$root/build/tmp/browser-scroll-timeline-script-animation}
name=browser-scroll-timeline-script-animation-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The scroller is 100px high over 500px: it scrolls 400px, so 100px is 25%.
# A number of milliseconds is stretched over the range: with a delay and a
# duration of 1000 each, the delay takes the first half and the duration the
# second, so at 75% the opacity from 0 to 0.5 is 0.25.
cat > "$work/animate.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>animations on progress timelines</title>
<style>
  body { margin: 0; }
  .scroller { width: 100px; height: 100px; overflow: auto; }
  .tall { height: 500px; }
  .box { width: 10px; height: 10px; }
</style>
<div class="scroller" id="s"><div class="tall"></div></div>
<div class="scroller" id="late"><div id="grow" style="height: 50px"></div></div>
<div id="a" class="box"></div><div id="b" class="box"></div><div id="c" class="box"></div>
<div id="d" class="box"></div><div id="e" class="box"></div><div id="f" class="box"></div>
<div id="g" class="box"></div><div id="h" class="box"></div><div id="i" class="box"></div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got !== expected) {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}
function near(label, value, expected) {
	if (value === null || value === undefined || value.unit !== 'percent' || Math.abs(value.value - expected) > 0.01)
		check(label, value === null || value === undefined ? value : String(value), expected + '%');
}
function throws(label, call) {
	try { call(); check(label, 'no error', 'TypeError'); } catch (error) { check(label, error.name, 'TypeError'); }
}
function $(id) { return document.getElementById(id); }
function opacity(id) { return getComputedStyle($(id)).opacity; }
function frame() {
	return new Promise(function (resolve) { requestAnimationFrame(function () { requestAnimationFrame(resolve); }); });
}
function fade() { return [{ opacity: 0 }, { opacity: 1 }]; }
(async function () {
	await frame();
	var s = $('s');
	var line = new ScrollTimeline({ source: s });

	/* Play: ready at the first sample, the start at 0%; the effect follows the scroll. */
	var a = $('a').animate([{ transform: 'translateX(0px)', opacity: 0 }, { transform: 'translateX(100px)', opacity: 1 }], { timeline: line, duration: 100, fill: 'both' });
	check('pending', a.pending, true);
	await a.ready;
	check('running', a.playState, 'running');
	near('start', a.startTime, 0);
	near('current at 0', a.currentTime, 0);
	near('duration of the effect', a.effect.getComputedTiming().duration, 100);
	near('end of the effect', a.effect.getComputedTiming().endTime, 100);
	s.scrollTop = 100;
	near('not before the frame', a.currentTime, 0);
	await frame();
	near('current at 25', a.currentTime, 25);
	check('transform at 25', getComputedStyle($('a')).transform, 'matrix(1, 0, 0, 1, 25, 0)');
	check('opacity at 25', opacity('a'), '0.25');

	/* The times are percentages; a number is refused, and a percentage on the document's timeline. */
	throws('currentTime number', function () { a.currentTime = 100; });
	throws('startTime number', function () { a.startTime = 100; });
	var doc = $('i').animate(fade(), 100000);
	throws('document currentTime percent', function () { doc.currentTime = CSS.percent(50); });
	throws('document startTime percent', function () { doc.startTime = CSS.percent(50); });
	await frame();
	check('document time', typeof doc.currentTime, 'number');

	/* A written current time moves the start, which then follows the scroll. */
	a.currentTime = CSS.percent(50);
	near('start moved', a.startTime, -25);
	near('current written', a.currentTime, 50);
	s.scrollTop = 200;
	await frame();
	near('current after scrolling', a.currentTime, 75);
	a.startTime = CSS.percent(10);
	near('current from the start', a.currentTime, 40);

	/* A time written while a play is pending is held, and the start follows it. */
	s.scrollTop = 100;
	await frame();
	var b = new Animation(new KeyframeEffect($('b'), fade(), { duration: 100, fill: 'both' }), line);
	b.play();
	b.currentTime = CSS.percent(30);
	check('held pending', b.pending, true);
	near('held time', b.currentTime, 30);
	await b.ready;
	near('start of the held', b.startTime, -5);
	s.scrollTop = 200;
	await frame();
	near('held then moved', b.currentTime, 55);
	b.cancel();

	/* Backwards the start is at 100%. */
	s.scrollTop = 100;
	await frame();
	var back = new Animation(new KeyframeEffect($('c'), fade(), { duration: 100, fill: 'both' }), line);
	back.playbackRate = -1;
	back.play();
	await back.ready;
	near('backwards start', back.startTime, 100);
	near('backwards current', back.currentTime, 75);
	check('backwards opacity', opacity('c'), '0.75');
	back.cancel();
	check('cancelled effect', opacity('c'), '1');
	check('cancelled time', back.currentTime, null);

	/* Milliseconds are stretched: delay 1000 and duration 1000 halve the range. */
	var d = $('d').animate([{ opacity: 0 }, { opacity: 0.5 }], { timeline: line, delay: 1000, duration: 1000 });
	check('the delay as written', d.effect.getComputedTiming().delay, 1000);
	near('stretched duration', d.effect.getComputedTiming().duration, 50);
	await d.ready;
	check('before the delay', opacity('d'), '1');
	s.scrollTop = 300;
	await frame();
	check('in the stretched duration', opacity('d'), '0.25');
	var two = $('e').animate(fade(), { timeline: line, iterations: 2 });
	near('auto duration of two', two.effect.getComputedTiming().duration, 50);
	await two.ready;
	check('second iteration', opacity('e'), '0.5');
	two.cancel();
	d.cancel();

	/* An inactive timeline: a play waits for it, and an active one that stops gives no effect. */
	var lateLine = new ScrollTimeline({ source: $('late') });
	var w = $('f').animate(fade(), { timeline: lateLine, fill: 'both' });
	var ready = false;
	w.ready.then(function () { ready = true; });
	await frame();
	check('pending on inactive', w.pending, true);
	check('not ready', ready, false);
	check('no time', w.currentTime, null);
	check('no effect', opacity('f'), '1');
	$('grow').style.height = '500px';
	await frame();
	await w.ready;
	near('started when active', w.startTime, 0);
	check('active effect', opacity('f'), '0');
	$('late').style.overflow = 'visible';
	await frame();
	check('inactive time', w.currentTime, null);
	check('inactive effect', opacity('f'), '1');
	$('late').style.overflow = 'auto';
	await frame();
	near('active again', w.currentTime, 0);
	check('active effect again', opacity('f'), '0');
	w.cancel();

	/* Two on one timeline: the end finishes them, the way back runs them; a cancelled one stays gone. */
	s.scrollTop = 0;
	await frame();
	var one = $('g').animate(fade(), { timeline: line }), other = $('h').animate(fade(), { timeline: line });
	await one.ready;
	await other.ready;
	other.cancel();
	var told = new Promise(function (resolve) { one.onfinish = resolve; });
	s.scrollTop = 400;
	await frame();
	check('finished', one.playState, 'finished');
	var event = await told;
	near('event current time', event.currentTime, 100);
	near('event timeline time', event.timelineTime, 100);
	check('end at the boundary without fill', opacity('g'), '1');
	check('cancelled stays', other.playState, 'idle');
	check('cancelled has no effect', opacity('h'), '1');
	s.scrollTop = 200;
	await frame();
	check('running again', one.playState, 'running');
	check('halfway again', opacity('g'), '0.5');
	check('listed', $('g').getAnimations().length, 1);
	s.scrollTop = 0;
	await frame();
	check('start at the boundary', opacity('g'), '0');

	/* A scroller that hides its overflow still scrolls by script; a target without a box keeps its time. */
	s.style.overflow = 'hidden';
	s.scrollTop = 100;
	await frame();
	near('hidden overflow time', one.currentTime, 25);
	check('hidden overflow effect', opacity('g'), '0.25');
	$('g').style.display = 'none';
	s.scrollTop = 200;
	await frame();
	near('time without a box', one.currentTime, 50);

	/* A removed target keeps its animation, which shows again when it comes back. */
	var g = $('g');
	g.style.display = '';
	g.remove();
	await frame();
	s.scrollTop = 100;
	await frame();
	document.body.appendChild(g);
	await frame();
	await frame();
	near('returned time', one.currentTime, 25);
	check('returned effect', opacity('g'), '0.25');
	one.cancel();

	/* No timeline: no time. */
	var none = new Animation(new KeyframeEffect($('h'), fade(), 100), null);
	check('null timeline time', none.currentTime, null);
	console.log(failed ? 'RESULT FAIL' : 'RESULT PASS');
})().catch(function (error) { console.log('FAIL ' + error.name + ': ' + error.message); console.log('RESULT FAIL'); });
</script>
HTML

failed=0

BROWSER_SCROLL_TIMELINE=on timeout 60 "$browser" --run --settle-ms=4000 "file://$work/animate.html" > "$work/animate.out" 2>&1
grep -q 'RESULT PASS' "$work/animate.out" || { grep 'FAIL\|RESULT\|rror' "$work/animate.out" | head -40; failed=1; }

# The calls a scroll makes, counted through the engine's objects.
link=$(make -s -f apps/browser/linux/Makefile -n CC="${CC:-cc}" MIKUSCAPE_LINUX_BUILD="${build#$root/}" \
	-W "${build#$root/}/obj/userland/desktop/libbrowser/page/timeline.o" "${build#$root/}/lib/libbrowser.so" 2>/dev/null |
	grep -- '-soname,libbrowser.so ')
objects=
libraries=
for word in $link; do
	case "$word" in
	*.o) objects="$objects $word" ;;
	-L*|-l*|-Wl,-rpath*|-Wl,--enable-new-dtags) libraries="$libraries $word" ;;
	esac
done
. ./tests/browser-host-heap.sh
heap_flags=$(browser_host_heap_flags "$build") || { echo "$name: FAIL (heap)"; exit 1; }
# shellcheck disable=SC2086
${CC:-cc} -std=gnu17 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror $heap_flags \
	-I. -Iapps/keiland/include -I"$build/include" -Iuserland/desktop/libbrowser \
	tests/browser-scroll-timeline-script-animation-host-test.c $objects $libraries -o "$work/count" 2>"$work/count-link.log" &&
	BROWSER_SCROLL_TIMELINE=on timeout 180 "$work/count" userland/desktop/fonts/mahora/Mahora-Regular.ttf > "$work/count.out" 2>&1
grep -q '^count: PASS' "$work/count.out" 2>/dev/null || { cat "$work/count-link.log" "$work/count.out" | head -20; failed=1; }

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($work)"
exit 1
