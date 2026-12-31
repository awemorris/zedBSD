#!/bin/sh
# Checks the ScrollTimeline and ViewTimeline objects scripts make
# (BROWSER_SCROLL_TIMELINE=on): their options and errors, currentTime,
# duration, the view timeline's offsets and insets, the sample a script reads
# between frames, a range that comes to be, the document's scroller, a frame's
# document, a page that breaks the built-ins, and that the cascade's state is
# left alone.  Then tests/browser-scroll-timeline-api-host-test.c, which reads
# the number of timelines the window samples after they are thrown away.
# Last line: browser-scroll-timeline-api-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-timeline-api-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
build=${BUILD_DIR:-$root/build/browser-linux}
work=${1:-$root/build/tmp/browser-scroll-timeline-api}
name=browser-scroll-timeline-api-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The scroller is 100px high over 500px: it scrolls 400px.  The subject starts
# 200px down and is 50px high, so it enters at 100 and has left at 250: a view
# timeline's cover range.  An inset moves the edge of the scrollport it names
# in: the start inset moves the end of the range (250 - inset), the end inset
# its start (200 - (100 - inset)).
cat > "$work/api.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>timelines of scripts</title>
<style>
  body { margin: 0; }
  .scroller { width: 100px; height: 100px; overflow: auto; }
  .before { height: 200px; }
  .sub { width: 10px; height: 50px; }
  .after { height: 250px; }
  #font { font-size: 20px; line-height: 30px; }
  #other { font-size: 30px; width: 2em; height: 1lh; line-height: 1.5; }
  .tall { height: 3000px; }
</style>
<div class="scroller" id="s"><div class="before"></div><div class="sub" id="sub"></div><div class="after"></div></div>
<div class="scroller" id="f"><div class="before"></div><div class="sub" id="font"></div><div class="after"></div></div>
<div class="scroller" id="late"><div class="before" id="grow" style="height: 50px"></div></div>
<div class="scroller" id="hidden"><div class="before"></div><div class="sub" id="none" style="display: none"></div><div class="after"></div></div>
<div id="other"></div>
<iframe id="frame" width="300" height="300" srcdoc="<style>body{margin:0}#s{width:100px;height:100px;overflow:auto}</style><div id=s><div style='height:500px'></div></div>"></iframe>
<div class="tall"></div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got !== expected) {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}
function near(label, value, unit, expected) {
	if (value === null || value === undefined || value.unit !== unit || Math.abs(value.value - expected) > 0.01)
		check(label, value === null ? null : String(value), expected + unit);
}
function throws(label, call) {
	try { call(); check(label, 'no error', 'TypeError'); } catch (error) { check(label, error.name, 'TypeError'); }
}
function $(id) { return document.getElementById(id); }
function frame() {
	return new Promise(function (resolve) { requestAnimationFrame(function () { requestAnimationFrame(resolve); }); });
}
(async function () {
	await frame();
	var s = $('s'), sub = $('sub');

	/* The options, their errors and the interfaces. */
	var timeline = new ScrollTimeline({ source: s });
	check('source', timeline.source === s, true);
	check('axis default', timeline.axis, 'block');
	near('duration', timeline.duration, 'percent', 100);
	near('at the start', timeline.currentTime, 'percent', 0);
	check('default source', new ScrollTimeline().source === document.scrollingElement, true);
	check('null source', new ScrollTimeline({ source: null }).source, null);
	check('null source time', new ScrollTimeline({ source: null }).currentTime, null);
	near('null source duration', new ScrollTimeline({ source: null }).duration, 'percent', 100);
	['block', 'inline', 'x', 'y'].forEach(function (axis) {
		check('axis ' + axis, new ScrollTimeline({ source: s, axis: axis }).axis, axis);
	});
	check('no room across', new ScrollTimeline({ source: s, axis: 'x' }).currentTime, null);
	check('not a scroller', new ScrollTimeline({ source: sub }).currentTime, null);
	throws('source 5', function () { new ScrollTimeline({ source: 5 }); });
	throws('source document', function () { new ScrollTimeline({ source: document }); });
	throws('axis z', function () { new ScrollTimeline({ axis: 'z' }); });
	throws('options 5', function () { new ScrollTimeline(5); });
	throws('no new', function () { ScrollTimeline(); });
	var view = new ViewTimeline({ subject: sub });
	check('view is a scroll timeline', view instanceof ScrollTimeline && view instanceof AnimationTimeline, true);
	check('scroll timeline is not a view timeline', timeline instanceof ViewTimeline, false);
	check('class string', Object.prototype.toString.call(view), '[object ViewTimeline]');
	check('length', ScrollTimeline.length + ViewTimeline.length, 0);
	check('name', ViewTimeline.name, 'ViewTimeline');
	check('enumerable', Object.getOwnPropertyDescriptor(ScrollTimeline.prototype, 'source').enumerable &&
	    Object.getOwnPropertyDescriptor(ViewTimeline.prototype, 'startOffset').enumerable, true);
	throws('source of another', function () { Object.getOwnPropertyDescriptor(ScrollTimeline.prototype, 'source').get.call({}); });
	throws('startOffset of a scroll timeline', function () { Object.getOwnPropertyDescriptor(ViewTimeline.prototype, 'startOffset').get.call(timeline); });
	throws('subject null', function () { new ViewTimeline({ subject: null }); });
	throws('subject 5', function () { new ViewTimeline({ subject: 5 }); });
	throws('view axis z', function () { new ViewTimeline({ subject: sub, axis: 'z' }); });
	throws('inset word', function () { new ViewTimeline({ subject: sub, inset: 'foo' }); });
	throws('inset three', function () { new ViewTimeline({ subject: sub, inset: ['1px', '2px', '3px'] }); });
	throws('inset none', function () { new ViewTimeline({ subject: sub, inset: [] }); });
	var none = new ViewTimeline();
	check('no subject', none.subject === null && none.source === null && none.currentTime === null && none.startOffset === null && none.endOffset === null, true);
	near('no subject duration', none.duration, 'percent', 100);
	check('hidden subject', new ViewTimeline({ subject: $('none') }).currentTime, null);
	check('document timeline', document.timeline.duration === null && typeof document.timeline.currentTime === 'number', true);

	/* The view timeline's scroller, offsets and insets. */
	check('view source', view.source === s, true);
	check('subject', view.subject === sub, true);
	near('start', view.startOffset, 'px', 100);
	near('end', view.endOffset, 'px', 250);
	function offsets(label, subject, inset, start, end) {
		var t = new ViewTimeline({ subject: subject, inset: inset });
		near(label + ' start', t.startOffset, 'px', start);
		near(label + ' end', t.endOffset, 'px', end);
	}
	offsets('two px', sub, '10px 20px', 120, 240);
	offsets('percent', sub, '20%', 120, 230);
	offsets('one of a list', sub, [CSS.px(10)], 110, 240);
	offsets('auto', sub, [CSS.px(10), new CSSKeywordValue('auto')], 100, 240);
	offsets('negated', sub, new CSSMathNegate(CSS.px(10)), 90, 260);
	offsets('calc', sub, 'calc(10px + 10%)', 120, 230);
	offsets('em of the subject', $('font'), '1em', 120, 230);
	offsets('lh of the subject', $('font'), '1lh', 130, 220);

	/* A sample stands until the next frame; before cover and after it the view timeline's time goes on. */
	s.scrollTop = 100;
	near('held', timeline.currentTime, 'percent', 0);
	await frame();
	near('next frame', timeline.currentTime, 'percent', 25);
	near('view at cover start', view.currentTime, 'percent', 0);
	s.scrollTop = 175;
	await frame();
	near('view halfway', view.currentTime, 'percent', 50);
	s.scrollTop = 0;
	await frame();
	near('view before cover', view.currentTime, 'percent', -66.6667);

	/* A new timeline reads where the scroller is now. */
	s.scrollTop = 200;
	near('new one', new ScrollTimeline({ source: s }).currentTime, 'percent', 50);

	/* A range that grows is measured on the frame that lays it out. */
	s.scrollTop = 100;
	await frame();
	near('before growing', timeline.currentTime, 'percent', 25);
	s.lastElementChild.style.height = '650px';
	await frame();
	near('grown', timeline.currentTime, 'percent', 12.5);

	/* A scroller with nothing to scroll is inactive; once it has, it reads at once. */
	var late = new ScrollTimeline({ source: $('late') });
	check('nothing to scroll', late.currentTime, null);
	$('grow').style.height = '500px';
	near('room now', late.currentTime, 'percent', 0);

	/* The document's scroller. */
	var page = new ScrollTimeline();
	await frame();
	var max = document.documentElement.scrollHeight - document.documentElement.clientHeight;
	window.scrollTo(0, max);
	await frame();
	near('document at the end', page.currentTime, 'percent', 100);
	window.scrollTo(0, 0);
	await frame();
	near('document at the start', page.currentTime, 'percent', 0);

	/* A frame's document has timelines of its own. */
	var inner = $('frame').contentWindow, innerScroller = inner.document.getElementById('s');
	var framed = new inner.ScrollTimeline({ source: innerScroller });
	near('frame start', framed.currentTime, 'percent', 0);
	innerScroller.scrollTop = 100;
	await new Promise(function (resolve) { inner.requestAnimationFrame(function () { inner.requestAnimationFrame(resolve); }); });
	near('frame next', framed.currentTime, 'percent', 25);
	check('a scroller of another document', new ScrollTimeline({ source: innerScroller }).currentTime, null);

	/* The cascade's state is left as it was: what follows computes as before. */
	var other = $('other');
	other.style.color = 'red';
	check('em after insets', getComputedStyle(other).width, '60px');
	check('lh after insets', getComputedStyle(other).height, '45px');

	/* A page that breaks the built-ins does not reach the frame's sample. */
	var errors = 0;
	window.onerror = function () { errors++; };
	Array.prototype.push = function () { throw new Error('push'); };
	Object.defineProperty(Array.prototype, '0', { set: function () { throw new Error('index'); }, configurable: true });
	WeakRef.prototype.deref = function () { throw new Error('deref'); };
	WeakSet.prototype.add = WeakSet.prototype.has = function () { throw new Error('set'); };
	s.scrollTop = 400;
	await new Promise(function (resolve) { requestAnimationFrame(function () { requestAnimationFrame(resolve); }); });
	near('broken built-ins', timeline.currentTime, 'percent', 50);
	check('no errors', errors, 0);
	console.log(failed ? 'RESULT FAIL' : 'RESULT PASS');
})().catch(function (error) { console.log('FAIL ' + error.name + ': ' + error.message); });
</script>
HTML

# Without the switch there are no classes and the document's timeline is as it was.
cat > "$work/off.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>off</title>
<script>
console.log(typeof ScrollTimeline === 'undefined' && typeof ViewTimeline === 'undefined' && document.timeline.duration === null ? 'RESULT PASS' : 'RESULT FAIL');
</script>
HTML

failed=0

BROWSER_SCROLL_TIMELINE=on timeout 60 "$browser" --run --stats --settle-ms=4000 "file://$work/api.html" > "$work/api.out" 2>&1
grep -q 'RESULT PASS' "$work/api.out" || { grep 'FAIL\|RESULT\|rror' "$work/api.out" | head -40; failed=1; }
env -u BROWSER_SCROLL_TIMELINE timeout 60 "$browser" --run --settle-ms=2000 "file://$work/off.html" > "$work/off.out" 2>&1
grep -q 'RESULT PASS' "$work/off.out" || { echo "off: classes without the switch"; failed=1; }

# The count of the timelines the window samples, read through the engine's objects.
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
	tests/browser-scroll-timeline-api-host-test.c $objects $libraries -o "$work/count" 2>"$work/count-link.log" &&
	BROWSER_SCROLL_TIMELINE=on timeout 120 "$work/count" userland/desktop/fonts/mahora/Mahora-Regular.ttf > "$work/count.out" 2>&1
grep -q '^count: PASS' "$work/count.out" 2>/dev/null || { cat "$work/count-link.log" "$work/count.out" | head -20; failed=1; }

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($work)"
exit 1
