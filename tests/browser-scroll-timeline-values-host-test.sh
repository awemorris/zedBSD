#!/bin/sh
# Checks the scroll timeline properties (animation-timeline, animation-range,
# scroll-timeline, view-timeline and timeline-scope): what reads and what does
# not, the computed and declared texts, the shorthands, and that the
# properties are unknown only with BROWSER_SCROLL_TIMELINE=off.
# Last line: browser-scroll-timeline-values-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-timeline-values-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-timeline-values}
name=browser-scroll-timeline-values-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/on.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>scroll timeline values</title>
<style>
  body { font-size: 16px; }
  @keyframes k { from { width: 100px; animation-timeline: --in; animation-range: entry; } to { width: 100px; } }
  #moving { width: 50px; animation: k 1s paused; }
  #reset { animation-timeline: --a; animation-range: entry; animation: x 1s; }
  #held { animation: x 1s; animation-timeline: --a; }
</style>
<div id="outer"><div id="target"></div></div>
<div id="moving"></div><div id="reset"></div><div id="held"></div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got !== expected) {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}
function computed(property, specified) {
	target.style.cssText = '';
	target.style.setProperty(property, specified);
	return getComputedStyle(target).getPropertyValue(property);
}
function declared(property, specified) {
	target.style.cssText = '';
	target.style.setProperty(property, specified);
	return target.style.getPropertyValue(property);
}
function accepts(property, value) {
	check('accept ' + property + ': ' + value, CSS.supports(property, value), true);
}
function rejects(property, value) {
	check('reject ' + property + ': ' + value, CSS.supports(property, value), false);
}
function both(property, specified, text) {
	check('computed ' + property + ': ' + specified, computed(property, specified), text);
	check('declared ' + property + ': ' + specified, declared(property, specified), text);
}

/* animation-timeline. */
check('initial timeline', computed('animation-timeline', 'initial'), 'auto');
both('animation-timeline', 'auto, none, --aBc', 'auto, none, --aBc');
both('animation-timeline', 'scroll(nearest block)', 'scroll()');
both('animation-timeline', 'scroll(inline root)', 'scroll(root inline)');
both('animation-timeline', 'scroll(self y)', 'scroll(self y)');
both('animation-timeline', 'view(block auto)', 'view()');
both('animation-timeline', 'view(10px 10px x)', 'view(x 10px)');
both('animation-timeline', 'view(auto 5%)', 'view(auto 5%)');
check('computed view(2em)', computed('animation-timeline', 'view(2em)'), 'view(32px)');
check('declared view(2em)', declared('animation-timeline', 'view(2em)'), 'view(2em)');
rejects('animation-timeline', 'scroll(abc)');
rejects('animation-timeline', 'scroll(x y)');
rejects('animation-timeline', 'view(1px x 2px)');
rejects('animation-timeline', 'foo');
rejects('animation-timeline', '--a --b');
rejects('animation-timeline', '--a,');
accepts('animation-timeline', '--a,--b,--c,--d,--e,--f,--g,--h,--i');
check('nine entries', computed('animation-timeline', '--a,--b,--c,--d,--e,--f,--g,--h,--i'),
    '--a, --b, --c, --d, --e, --f, --g, --h');

/* The timelines' names, axes and insets, and timeline-scope. */
both('scroll-timeline-name', '--a, none', '--a, none');
both('view-timeline-name', 'none', 'none');
rejects('scroll-timeline-name', 'a');
rejects('view-timeline-name', 'auto');
both('scroll-timeline-axis', 'x, inline, y, block', 'x, inline, y, block');
both('view-timeline-axis', 'inline', 'inline');
rejects('scroll-timeline-axis', 'z');
both('view-timeline-inset', '1px 1px, auto', '1px, auto');
both('view-timeline-inset', '1px 2px, auto 3px', '1px 2px, auto 3px');
check('computed inset em', computed('view-timeline-inset', 'calc(1px + 1em) 2px'), '17px 2px');
rejects('view-timeline-inset', '1px 2px 3px');
rejects('view-timeline-inset', 'none');
both('timeline-scope', 'all', 'all');
both('timeline-scope', 'none', 'none');
both('timeline-scope', '--a, --b', '--a, --b');
rejects('timeline-scope', 'none, --a');
rejects('timeline-scope', '--a, all');

/* The range. */
both('animation-range-start', 'normal', 'normal');
both('animation-range-start', 'entry 0%', 'entry');
both('animation-range-start', 'entry 10%', 'entry 10%');
both('animation-range-end', 'exit-crossing 100%', 'exit-crossing');
both('animation-range-end', 'scroll 10px', 'scroll 10px');
both('animation-range-start', '25%', '25%');
check('computed range em', computed('animation-range-start', 'contain 2em'), 'contain 32px');
rejects('animation-range-start', 'middle');
rejects('animation-range-start', 'entry foo');
rejects('animation-range-start', 'auto');
both('animation-range', 'entry', 'entry');
both('animation-range', 'entry 10%', 'entry 10%');
both('animation-range', 'cover 10% exit', 'cover 10% exit');
both('animation-range', '10% 20%', '10% 20%');
both('animation-range', '10%', '10%');
both('animation-range', 'entry normal', 'entry normal');
rejects('animation-range', 'entry exit cover');
target.style.cssText = '';
target.style.animationRange = 'entry 10%';
check('range longhand start', target.style.animationRangeStart, 'entry 10%');
check('range longhand end', target.style.animationRangeEnd, 'entry');
target.style.animationRange = '10%';
check('plain range end', getComputedStyle(target).animationRangeEnd, 'normal');

/* The timeline shorthands. */
both('scroll-timeline', 'none block', 'none');
both('scroll-timeline', '--a inline, --b block, --c y', '--a inline, --b, --c y');
both('view-timeline', '--a 1px 2px inline', '--a inline 1px 2px');
both('view-timeline', '--a block auto auto', '--a');
rejects('scroll-timeline', 'inline --a');
rejects('scroll-timeline', '--a 1px');
rejects('view-timeline', 'block none');
target.style.cssText = '';
target.style.viewTimeline = '--a x 3px, --b';
check('view longhand names', target.style.viewTimelineName, '--a, --b');
check('view longhand axes', target.style.viewTimelineAxis, 'x, block');
check('view longhand insets', target.style.viewTimelineInset, '3px, auto');
target.style.cssText = '';
target.style.scrollTimelineName = '--a, --b';
target.style.scrollTimelineAxis = 'x, y, x';
check('declared unequal lists', target.style.scrollTimeline, '');
check('computed unequal lists', getComputedStyle(target).scrollTimeline, '');

/* Inheritance: none of them is inherited, inherit takes the parent's. */
outer.style.scrollTimelineName = '--p';
target.style.cssText = '';
check('not inherited', getComputedStyle(target).scrollTimelineName, 'none');
target.style.scrollTimelineName = 'inherit';
check('inherit', getComputedStyle(target).scrollTimelineName, '--p');

/* A keyframe cannot set them; the animation shorthand resets them and cannot write others. */
check('keyframe applied', getComputedStyle(moving).width, '100px');
check('keyframe timeline', getComputedStyle(moving).animationTimeline, 'auto');
check('keyframe range', getComputedStyle(moving).animationRangeStart, 'normal');
check('shorthand resets timeline', getComputedStyle(reset).animationTimeline, 'auto');
check('shorthand resets range', getComputedStyle(reset).animationRangeStart, 'normal');
check('shorthand kept', getComputedStyle(reset).animation, '1s x');
check('shorthand empty', getComputedStyle(held).animation, '');
target.style.cssText = '';
target.style.animation = 'x 1s';
target.style.animationTimeline = '--a';
check('declared shorthand empty', target.style.animation, '');
check('computed shorthand empty', getComputedStyle(target).animation, '');

/* The names a computed style lists. */
var listed = Array.from(getComputedStyle(target));
check('listed timeline', listed.indexOf('animation-timeline') >= 0, true);
check('listed inset', listed.indexOf('view-timeline-inset') >= 0, true);

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

cat > "$work/off.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>scroll timelines switched off</title>
<div id="target" style="animation: x 1s; scroll-timeline-name: --a"></div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got !== expected) {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}
var names = ['animation-timeline', 'animation-range', 'animation-range-start', 'animation-range-end', 'scroll-timeline',
    'scroll-timeline-name', 'scroll-timeline-axis', 'view-timeline', 'view-timeline-name', 'view-timeline-axis',
    'view-timeline-inset', 'timeline-scope'];
var listed = Array.from(getComputedStyle(target));
names.forEach(function (property) {
	check('supports ' + property, CSS.supports(property, 'initial'), false);
	check('computed ' + property, getComputedStyle(target).getPropertyValue(property), '');
	check('listed ' + property, listed.indexOf(property), -1);
});
check('supports scroll()', CSS.supports('animation-timeline: scroll()'), false);
check('declared name ignored', target.style.getPropertyValue('scroll-timeline-name'), '');
check('no member', 'animationTimeline' in target.style, false);
check('animation shorthand', getComputedStyle(target).animation, '1s x');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

status=0
env -u BROWSER_SCROLL_TIMELINE timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/on.html" > "$work/on.out" 2>&1
grep -E '^(FAIL|DONE) ' "$work/on.out"
grep -q '^DONE PASS$' "$work/on.out" || status=1
BROWSER_SCROLL_TIMELINE=off timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/off.html" > "$work/off.out" 2>&1
grep -E '^(FAIL|DONE) ' "$work/off.out"
grep -q '^DONE PASS$' "$work/off.out" || status=1
if [ "$status" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
