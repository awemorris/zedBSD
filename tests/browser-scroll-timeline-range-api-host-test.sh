#!/bin/sh
# Checks animation.rangeStart and rangeEnd of a script's animation and the
# range options of element.animate (BROWSER_SCROLL_TIMELINE=on): the values
# taken and the ones refused, what is read back, the range each name covers on
# a view timeline beside a CSS animation's animation-range, a range that
# follows the subject's size, calc() and em offsets, a scroll timeline, the
# document's timeline and a subject with no box.
# Last line: browser-scroll-timeline-range-api-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-timeline-range-api-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-timeline-range-api}
name=browser-scroll-timeline-range-api-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Each scroller is 200px high; its subject, 100px high, is 500px down of 1100px:
# entry is 300..400, contain 400..500, exit 500..600, cover 300..600, and the
# whole scroll 0..900.
cat > "$work/range.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>animation-range of a script's animation</title>
<style>
  body { margin: 0; }
  .scroller { width: 100px; height: 200px; overflow: auto; }
  .space { height: 500px; }
  .subject { width: 10px; height: 100px; font-size: 10px; }
  @keyframes fade { from { opacity: 0 } to { opacity: 1 } }
  #css { animation: fade linear both; animation-timeline: view(); animation-range: entry; }
</style>
<div class="scroller" id="s"><div class="space"></div><div class="subject" id="target"></div><div class="space"></div></div>
<div class="scroller" id="c"><div class="space"></div><div class="subject" id="css"></div><div class="space"></div></div>
<div id="boxes"></div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (!Object.is(got, expected)) {
		console.log('FAIL ' + label + ': expected ' + String(expected) + ', got ' + String(got));
		failed = 1;
	}
}
function about(label, value, expected) {
	if (Math.abs(parseFloat(value) - expected) > 0.001) check(label, value, expected);
}
function percent(label, value, expected) {
	if (value === null || value === undefined || value.unit !== 'percent' || Math.abs(value.value - expected) > 0.01)
		check(label, value === null || value === undefined ? value : String(value), expected + '%');
}
function edge(label, got, name, offset) {
	if (got === 'normal') { check(label, got, name + ' ' + offset); return; }
	check(label, got.rangeName + ' ' + String(got.offset), name + ' ' + offset);
}
function throws(label, call) {
	try { call(); check(label, 'no error', 'TypeError'); } catch (error) { check(label, error.name, 'TypeError'); }
}
function $(id) { return document.getElementById(id); }
function box() {
	var div = document.createElement('div');
	$('boxes').appendChild(div);
	return div;
}
function frame() {
	return new Promise(function (resolve) { requestAnimationFrame(function () { requestAnimationFrame(resolve); }); });
}
function fade() { return [{ opacity: 0 }, { opacity: 1 }]; }
(async function () {
	await frame();
	var s = $('s'), c = $('c'), target = $('target');
	var view = new ViewTimeline({ subject: target });
	async function scrollTo(y) { s.scrollTop = y; c.scrollTop = y; await frame(); }
	var shown = box();
	var a = shown.animate(fade(), { timeline: view, fill: 'both' });
	function opacity() { return getComputedStyle(shown).opacity; }
	await scrollTo(350);

	/* normal, and what a value reads back as. */
	check('normal start', a.rangeStart, 'normal');
	check('normal end', a.rangeEnd, 'normal');
	var taken = [
		['normal', 'normal'], ['entry', 'entry 0%'], ['entry 25%', 'entry 25%'], ['EXIT 10%', 'exit 10%'],
		['25%', 'none 25%'], ['100px', 'none 100px'], [CSS.px(10), 'none 10px'], [CSS.percent(5), 'none 5%'],
		[{ rangeName: 'entry' }, 'entry 0%'], [{ offset: CSS.percent(20) }, 'none 20%'], [{}, 'none 0%'],
		[{ rangeName: 'contain', offset: CSS.px(-20) }, 'contain -20px'], ['contain calc(60% + 40%)', 'contain 100%'],
		['scroll 10%', 'scroll 10%'], ['exit-crossing', 'exit-crossing 0%']
	];
	for (var i = 0; i < taken.length; i++) {
		a.rangeStart = taken[i][0];
		if (taken[i][1] === 'normal') check('taken ' + i, a.rangeStart, 'normal');
		else check('taken ' + i, a.rangeStart.rangeName + ' ' + String(a.rangeStart.offset), taken[i][1]);
	}
	a.rangeEnd = 'entry';
	edge('end of a name', a.rangeEnd, 'entry', '100%');
	a.rangeEnd = {};
	edge('end of an empty object', a.rangeEnd, 'none', '100%');
	a.rangeStart = 'contain calc(50% + 10px)';
	check('a calculation', a.rangeStart.offset instanceof CSSMathSum, true);
	a.rangeStart = 'entry 25%';
	check('a copy', a.rangeStart !== a.rangeStart, true);
	a.rangeStart.rangeName = 'exit';
	edge('a copy is not the range', a.rangeStart, 'entry', '25%');

	/* What is refused leaves the range. */
	var refused = [5, 'middle', '', 'entry, exit', 'entry 10% 20%', 'normal 10%', CSS.s(1), CSS.number(5),
		{ rangeName: 'entry', offset: 5 }, { rangeName: 'entry', offset: '10%' }, { rangeName: 'middle' }, { rangeName: 'normal' }, null, undefined];
	for (var j = 0; j < refused.length; j++) throws('refused ' + j, function () { a.rangeStart = refused[j]; });
	edge('refused kept', a.rangeStart, 'entry', '25%');
	var before = document.getAnimations().length;
	throws('refused by animate', function () { box().animate(fade(), { timeline: view, rangeEnd: 'middle' }); });
	check('no animation of a refused range', document.getAnimations().length, before);

	/* The ranges of a view timeline, taken at once by a write; a CSS animation's range: entry is the same. */
	a.rangeStart = 'entry 0%';
	a.rangeEnd = 'entry 100%';
	await a.ready;
	about('entry at 350', opacity(), 0.5);
	about('css entry at 350', getComputedStyle($('css')).opacity, 0.5);
	await scrollTo(320);
	about('entry at 320', opacity(), 0.2);
	about('css entry at 320', getComputedStyle($('css')).opacity, 0.2);
	percent('entry start time', a.startTime, 0);
	percent('entry duration', a.effect.getComputedTiming().duration, 100 / 3);
	await scrollTo(450);
	a.rangeStart = 'contain 0%';
	a.rangeEnd = 'contain 100%';
	about('contain at 450', opacity(), 0.5);
	percent('contain start time', a.startTime, 100 / 3);
	await scrollTo(550);
	a.rangeStart = 'exit';
	a.rangeEnd = 'exit';
	about('exit at 550', opacity(), 0.5);
	a.rangeStart = 'entry-crossing';
	a.rangeEnd = 'exit-crossing';
	about('crossings at 450', (await scrollTo(450), opacity()), 0.5);
	a.rangeStart = 'scroll 10%';
	a.rangeEnd = 'scroll 90%';
	about('scroll at 450', opacity(), 0.5);
	a.rangeStart = 'normal';
	a.rangeEnd = 'normal';
	about('normal at 450', opacity(), 0.5);
	percent('normal start time', a.startTime, 0);

	/* calc() and em offsets in the subject's style. */
	await scrollTo(380);
	a.rangeStart = 'entry calc(50% + 10px)';
	a.rangeEnd = 'entry 100%';
	about('calc at 380', opacity(), 0.5);
	a.rangeStart = 'entry 2em';
	await scrollTo(360);
	about('em at 360', opacity(), 0.5);
	a.rangeStart = { rangeName: 'entry', offset: CSS.px(20) };
	about('px at 360', opacity(), 0.5);

	/* The range follows the subject's size. */
	a.rangeStart = 'entry 0%';
	await scrollTo(350);
	target.style.height = '50px';
	await frame();
	about('shorter subject ends', opacity(), 1);
	await scrollTo(325);
	about('shorter subject midway', opacity(), 0.5);
	target.style.height = '';
	await frame();
	about('subject back', opacity(), 0.25);

	/* Written times are scaled to the range, and a negative rate starts at its end. */
	a.effect.updateTiming({ delay: 100, duration: 100 });
	await scrollTo(375);
	about('delay in the range', opacity(), 0.5);
	a.effect.updateTiming({ delay: 0, duration: 'auto' });
	a.reverse();
	await a.ready;
	percent('reversed start', a.startTime, 100 / 3);
	about('reversed at 375', opacity(), 0.25);
	a.reverse();
	await a.ready;
	percent('forward again', a.startTime, 0);
	a.cancel();

	/* The options of animate(), before the play is ready. */
	var given = box().animate(fade(), { timeline: view, rangeStart: 'contain 0%', rangeEnd: 'contain 100%', fill: 'both' });
	edge('option start', given.rangeStart, 'contain', '0%');
	await scrollTo(450);
	await given.ready;
	percent('option start time', given.startTime, 100 / 3);
	about('option at 450', getComputedStyle(given.effect.target).opacity, 0.5);
	given.cancel();

	/* A scroll timeline has no subject: a name is the whole of it. */
	var line = new ScrollTimeline({ source: s });
	var across = box().animate(fade(), { timeline: line, rangeStart: 'entry 25%', rangeEnd: 'exit 75%', fill: 'both' });
	await scrollTo(450);
	await across.ready;
	about('scroll timeline at 450', getComputedStyle(across.effect.target).opacity, 0.5);
	percent('scroll timeline start', across.startTime, 25);
	across.cancel();

	/* The document's timeline holds a range but does not take it. */
	var doc = box().animate(fade(), { duration: 100000, rangeStart: 'entry 25%', fill: 'both' });
	edge('held on the document', doc.rangeStart, 'entry', '25%');
	doc.rangeEnd = '50%';
	edge('held write', doc.rangeEnd, 'none', '50%');
	check('duration unchanged', doc.effect.getComputedTiming().duration, 100000);
	await doc.ready;
	check('runs', doc.playState, 'running');
	doc.cancel();

	/* A subject with no box: inactive, the range held; with a box again the range is taken. */
	target.style.display = 'none';
	await frame();
	var hidden = box().animate([{ opacity: 0 }, { opacity: 0.5 }], { timeline: new ViewTimeline({ subject: target }) });
	hidden.rangeStart = 'entry 2em';
	hidden.rangeEnd = 'entry 100%';
	edge('held with no box', hidden.rangeStart, 'entry', '2em');
	await frame();
	check('inactive with no box', hidden.currentTime, null);
	check('no effect with no box', getComputedStyle(hidden.effect.target).opacity, '1');
	target.style.display = '';
	await scrollTo(360);
	await hidden.ready;
	await frame();
	about('range once there is a box', getComputedStyle(hidden.effect.target).opacity, 0.25);

	console.log(failed ? 'RESULT FAIL' : 'RESULT PASS');
})().catch(function (error) { console.log('FAIL ' + error.name + ': ' + error.message + ' ' + error.stack); console.log('RESULT FAIL'); });
</script>
HTML

BROWSER_SCROLL_TIMELINE=on timeout 60 "$browser" --run --settle-ms=4000 "file://$work/range.html" > "$work/range.out" 2>&1
if grep -q 'RESULT PASS' "$work/range.out"; then
	echo "$name: PASS"
	exit 0
fi
grep 'FAIL\|RESULT\|rror' "$work/range.out" | head -60
echo "$name: FAIL ($work)"
exit 1
