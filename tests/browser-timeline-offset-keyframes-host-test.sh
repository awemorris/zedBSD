#!/bin/sh
# Checks keyframe offsets with a timeline range name (BROWSER_SCROLL_TIMELINE=on):
# the @keyframes selectors read and their keyText, offsets computed below 0 and
# above 1, the neutral 0 and 1 keyframes getKeyframes adds, the names left out on
# the document's timeline, keyframes of one computed offset kept apart, the
# offsets element.animate takes and refuses, and a script's offsets following
# the range and the subject.  Without the switch the selectors are not read.
# Last line: browser-timeline-offset-keyframes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-timeline-offset-keyframes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-timeline-offset-keyframes}
name=browser-timeline-offset-keyframes-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The scroller is 200px high; the subject, 100px high, is 500px down of 1100px:
# cover (the whole view timeline) is 300..600, entry 300..400, contain 400..500,
# exit 500..600.
cat > "$work/offsets.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>keyframe offsets with a range name</title>
<style>
  body { margin: 0; }
  .scroller { width: 100px; height: 200px; overflow: auto; }
  .space { height: 500px; }
  #target { width: 10px; height: 100px; view-timeline: --v; }
  #target > div { width: 10px; height: 10px; animation: linear both; animation-timeline: --v; }
  /* entry 50% is 350 and exit 50% is 550: in contain they are -0.5 and 1.5. */
  @keyframes wide { entry 50% { margin-left: 0px } exit 50% { margin-left: 200px } }
  #target > #wide { animation-name: wide; animation-range: contain; }
  /* entry 30% is 330: 0.1 of cover.  The ends are the element's own margin. */
  @keyframes one { ENTRY 30% { margin-left: 100px } }
  #target > #one { animation-name: one; margin-left: 20px; }
  /* entry 100% and contain 0% are both 400, a third of cover. */
  @keyframes same { entry 100% { margin-left: 10px } contain 0% { margin-right: 20px } entry 100% { padding-left: 5px } }
  #target > #same { animation-name: same; }
  @keyframes clock { from { margin-left: 0px } entry 30% { margin-left: 500px } to { margin-left: 100px } }
  #clock { width: 10px; height: 10px; animation: clock 100s linear -50s both paused; }
  @keyframes page { from { margin-left: 0px } 150% { margin-left: 500px } -50% { margin-left: 500px } to { margin-left: 100px } }
  #page { width: 10px; height: 10px; animation: page 100s linear -50s both paused; }
</style>
<div class="scroller" id="s"><div class="space"></div><div id="target"><div id="wide"></div><div id="one"></div><div id="same"></div></div><div class="space"></div></div>
<div id="clock"></div><div id="page"></div>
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
	if (value === null || value === undefined || !(Math.abs(parseFloat(value) - expected) <= 0.05)) check(label, value, expected);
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
function margin(element) { return getComputedStyle(element).marginLeft; }
function frames(id) { return $(id).getAnimations()[0].effect.getKeyframes(); }
function named(label, keyframe, range, percent, computed) {
	var offset = keyframe.offset;
	if (offset === null || typeof offset !== 'object') { check(label, offset, range + ' ' + percent + '%'); return; }
	check(label + ' name', offset.rangeName + ' ' + String(offset.offset), range + ' ' + percent + '%');
	if (computed === null) check(label + ' computed', keyframe.computedOffset, null);
	else near(label + ' computed', keyframe.computedOffset, computed);
}
function throws(label, offset) {
	try { new KeyframeEffect(box(), [{ offset: offset, opacity: 0 }]); check(label, 'no error', 'TypeError'); }
	catch (error) { check(label, error.name, 'TypeError'); }
}
function taken(offset) { return new KeyframeEffect(box(), [{ offset: offset, opacity: 0 }]).getKeyframes()[0].offset; }
(async function () {
	await frame();
	var s = $('s'), i;
	async function scrollTo(y) { s.scrollTop = y; await frame(); }

	/* The selectors read, and their keyText. */
	var rules = {};
	var sheet = document.styleSheets[0].cssRules;
	for (i = 0; i < sheet.length; i++) if (sheet[i].name !== undefined) rules[sheet[i].name] = sheet[i];
	check('wide rules', rules.wide.cssRules.length, 2);
	check('keyText', rules.wide.cssRules[0].keyText, 'entry 50%');
	check('keyText in lower case', rules.one.cssRules[0].keyText, 'entry 30%');
	check('clock rules', rules.clock.cssRules.length, 3);
	check('a page has no offset outside 0 to 100%', rules.page.cssRules.length, 2);
	check('findRule', rules.wide.findRule('exit 50%') !== null, true);

	/* -0.5 and 1.5: the margin is 200px * (progress + 0.5) / 2. */
	await scrollTo(400);
	near('wide at contain 0%', margin($('wide')), 50);
	await scrollTo(450);
	near('wide at contain 50%', margin($('wide')), 100);
	await scrollTo(500);
	near('wide at contain 100%', margin($('wide')), 150);
	await scrollTo(300);
	near('wide filled before', margin($('wide')), 50);
	await scrollTo(600);
	near('wide filled after', margin($('wide')), 150);
	/* The range names reach past both ends: no keyframe is added. */
	var list = frames('wide');
	check('wide frames', list.length, 2);
	named('wide first', list[0], 'entry', 50, -0.5);
	named('wide second', list[1], 'exit', 50, 1.5);

	/* One keyframe at 0.1 between the element's own 20px. */
	await scrollTo(315);
	near('one before its offset', margin($('one')), 60);
	await scrollTo(330);
	near('one at its offset', margin($('one')), 100);
	await scrollTo(465);
	near('one after its offset', margin($('one')), 60);
	list = frames('one');
	check('one frames', list.length, 3);
	check('neutral 0', list[0].offset + ' ' + list[0].computedOffset + ' ' + list[0].composite + ' ' + list[0].marginLeft, '0 0 replace 20px');
	check('neutral 1', list[1].offset + ' ' + list[1].computedOffset + ' ' + list[1].composite + ' ' + list[1].marginLeft, '1 1 replace 20px');
	named('one', list[2], 'entry', 30, 0.1);

	/* One computed offset, two names: two keyframes; one name twice: one. */
	await scrollTo(400);
	near('same left', margin($('same')), 10);
	near('same right', getComputedStyle($('same')).marginRight, 20);
	near('same padding', getComputedStyle($('same')).paddingLeft, 5);
	list = frames('same');
	check('same frames', list.length, 4);
	named('same contain', list[2], 'contain', 0, 1 / 3);
	named('same entry', list[3], 'entry', 100, 1 / 3);
	check('same merged', list[3].marginLeft + ' ' + list[3].paddingLeft + ' ' + String(list[3].marginRight), '10px 5px undefined');

	/* The document's timeline leaves the names out. */
	near('clock', margin($('clock')), 50);
	list = frames('clock');
	check('clock frames', list.length, 3);
	check('clock plain', list[0].computedOffset + ' ' + list[1].computedOffset, '0 1');
	named('clock named', list[2], 'entry', 30, null);
	near('page', margin($('page')), 50);

	/* What element.animate takes and refuses. */
	var refused = ['entry', 'middle 10%', 'entry 10px', '150%', '-1%', 1.5, -0.1, CSS.px(10), CSS.percent(101),
		{ rangeName: 'entry', offset: 5 }, { rangeName: 'entry' }, { rangeName: 'middle', offset: CSS.percent(1) },
		{ rangeName: 'normal', offset: CSS.percent(1) }];
	for (i = 0; i < refused.length; i++) throws('refused ' + i, refused[i]);
	check('number', taken(0.5), 0.5);
	check('percentage text', taken('50%'), 0.5);
	check('percentage value', taken(CSS.percent(25)), 0.25);
	var value = taken('entry 150%');
	check('name and percentage', value.rangeName + ' ' + String(value.offset), 'entry 150%');
	value = taken({ rangeName: 'exit', offset: CSS.percent(-20) });
	check('name and value', value.rangeName + ' ' + String(value.offset), 'exit -20%');

	/* A script's animation: as wide above, then another range and subject. */
	var view = new ViewTimeline({ subject: $('target') });
	var shown = box();
	await scrollTo(400);
	var a = shown.animate([{ offset: 'entry 50%', marginLeft: '0px' }, { offset: { rangeName: 'exit', offset: CSS.percent(50) }, marginLeft: '200px' }],
		{ timeline: view, rangeStart: 'contain 0%', rangeEnd: 'contain 100%', fill: 'both' });
	await a.ready;
	await frame();
	near('script at contain 0%', margin(shown), 50);
	await scrollTo(450);
	near('script at contain 50%', margin(shown), 100);
	await scrollTo(500);
	near('script at contain 100%', margin(shown), 150);
	list = a.effect.getKeyframes();
	named('script first', list[0], 'entry', 50, -0.5);
	named('script second', list[1], 'exit', 50, 1.5);

	/* cover: entry 50% and exit 50% are 1/6 and 5/6; at 360 (0.2) that is 10px. */
	a.rangeStart = 'cover 0%';
	a.rangeEnd = 'cover 100%';
	await scrollTo(360);
	await frame();
	near('script in cover', margin(shown), 10);
	named('script in cover first', a.effect.getKeyframes()[0], 'entry', 50, 1 / 6);

	/* A 50px subject: cover is 300..550, the offsets 0.1 and 0.9; at 350 (0.2) that is 25px. */
	await scrollTo(350);
	$('target').style.height = '50px';
	await frame();
	await frame();
	near('script with a shorter subject', margin(shown), 25);
	named('shorter subject first', a.effect.getKeyframes()[0], 'entry', 50, 0.1);
	$('target').style.height = '';

	console.log(failed ? 'RESULT FAIL' : 'RESULT PASS');
})().catch(function (error) { console.log('FAIL ' + error.name + ': ' + error.message + ' ' + error.stack); console.log('RESULT FAIL'); });
</script>
HTML

# Without the switch a range name is not a keyframe selector.
cat > "$work/off.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>range names with scroll timelines off</title>
<style>
  @keyframes k { from { margin-left: 0px } entry 30% { margin-left: 500px } to { margin-left: 100px } }
  #a { animation: k 100s linear -50s both paused; }
</style>
<div id="a"></div>
<script>
var count = document.styleSheets[0].cssRules[0].cssRules.length, margin = getComputedStyle(document.getElementById('a')).marginLeft;
console.log(count === 2 && margin === '50px' ? 'RESULT PASS' : 'FAIL off: ' + count + ' ' + margin);
</script>
HTML

BROWSER_SCROLL_TIMELINE=on timeout 60 "$browser" --run --settle-ms=4000 "file://$work/offsets.html" > "$work/offsets.out" 2>&1
env -u BROWSER_SCROLL_TIMELINE timeout 60 "$browser" --run --settle-ms=1000 "file://$work/off.html" > "$work/off.out" 2>&1
if grep -q 'RESULT PASS' "$work/offsets.out" && grep -q 'RESULT PASS' "$work/off.out"; then
	echo "$name: PASS"
	exit 0
fi
grep -h 'FAIL\|RESULT\|rror' "$work/offsets.out" "$work/off.out" | head -60
echo "$name: FAIL ($work)"
exit 1
