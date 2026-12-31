#!/bin/sh
# Checks the named scroll timelines of CSS animations (BROWSER_SCROLL_TIMELINE=on):
# the scroller an element or one above it names, timeline-scope, a name given
# twice or both as scroll and view timeline, a boxless or unscrollable one, a
# name added, removed or moved, pseudo-elements and shadow trees, and that the
# boxes are walked for names only when one is asked for.
# Last line: browser-scroll-timeline-names-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-timeline-names-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-timeline-names}
name=browser-scroll-timeline-names-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/names.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>named scroll timelines</title>
<style>
  .scroller { width: 100px; height: 100px; overflow: scroll; }
  .tall { height: 300px; }
  .short { height: 290px; }
  @keyframes k { from { width: 100px; } to { width: 200px; } }
  .box { width: 10px; height: 10px; animation: k linear; }
  .a { animation-timeline: --a; }
  .off { display: none; }
  #own { width: 100px; height: 100px; overflow: scroll; scroll-timeline: --own; animation: k linear; animation-timeline: --own; }
  #axes { scroll-timeline: --a x, --a y; }
  #both { scroll-timeline: --b; view-timeline: --b; }
  #scope, #outer-scope, #inner-scope, #pseudo-scope, #moved-scope { timeline-scope: --a; }
  #noscroll { scroll-timeline: --a; }
  #pseudo { scroll-timeline: --a; }
  #pseudo::before { content: ""; display: block; width: 10px; height: 10px; animation: k linear; animation-timeline: --a; }
  .moving { scroll-timeline: --a; }
</style>

<div id="own" class="own"><div class="tall"></div></div>
<div class="scroller" id="direct" style="scroll-timeline: --a"><div class="box a" id="child"></div><div class="short"></div></div>
<div class="scroller" id="axes"><div class="box a" id="twice"></div><div class="short" style="width: 500px"></div></div>
<div class="scroller" id="both"><div class="box" id="shared" style="animation-timeline: --b"></div><div class="short"></div></div>
<div id="scope"><div class="box a" id="sibling"></div><div class="scroller" id="later" style="scroll-timeline: --a"><div class="tall"></div></div></div>
<div id="outer-scope">
  <div class="box a" id="outer"></div>
  <div class="scroller" id="first" style="scroll-timeline: --a"><div class="tall"></div></div>
  <div class="off" style="scroll-timeline: --a"></div>
  <div id="inner-scope"><div class="scroller" id="held" style="scroll-timeline: --a"><div class="tall"></div></div></div>
</div>
<div id="noscroll"><div class="box a" id="unscrollable"></div></div>
<div class="scroller" id="pseudo"><div class="short"></div></div>
<div id="moved-scope">
  <div class="box a" id="follower"></div>
  <div class="scroller moving" id="from"><div class="tall"></div></div>
  <div class="scroller" id="to"><div class="tall"></div></div>
</div>
<div id="shadowed"><div class="box a" id="light"></div></div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got !== expected) {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}
function $(id) { return document.getElementById(id); }
function width(id) { return getComputedStyle($(id)).width; }
function frame() {
	return new Promise(function (resolve) { requestAnimationFrame(function () { requestAnimationFrame(resolve); }); });
}
var shadow = $('shadowed').attachShadow({ mode: 'open' });
shadow.innerHTML = '<style>#s{width:100px;height:100px;overflow:scroll;scroll-timeline:--a}#t{height:290px}</style><div id="s"><slot></slot><div id="t"></div></div>';
(async function () {
	await frame();
	check('at the start', width('child'), '100px');

	/* Every scroller to its middle (the range is 200px), and some further. */
	$('own').scrollTop = 100;
	$('direct').scrollTop = 100;
	$('axes').scrollTop = 50;
	$('axes').scrollLeft = 300;
	$('both').scrollTop = 100;
	$('later').scrollTop = 100;
	$('first').scrollTop = 50;
	$('held').scrollTop = 150;
	$('pseudo').scrollTop = 100;
	$('from').scrollTop = 50;
	$('to').scrollTop = 150;
	shadow.getElementById('s').scrollTop = 100;
	await frame();
	check('the element itself', getComputedStyle($('own')).width, '150px');
	check('an element above', width('child'), '150px');
	check('the last of a list, along y', width('twice'), '125px');
	check('scroll wins over view', width('shared'), '150px');
	check('timeline-scope finds a later sibling', width('sibling'), '150px');
	/* Within the outer scope: not the nested scope's scroller, nor the boxless one after it. */
	check('a nested scope keeps its own, a boxless element gives none', width('outer'), '125px');
	check('a name on no scroll container', width('unscrollable'), '10px');
	check('a pseudo-element from its element', getComputedStyle($('pseudo'), '::before').width, '150px');
	check('the first one of the scope', width('follower'), '125px');
	check('the flat tree: a slot in a shadow scroller', width('light'), '150px');

	/* A second definer in the scope, after the first: the last one in tree order. */
	$('to').classList.add('moving');
	await frame();
	check('the second definer', width('follower'), '175px');
	$('to').classList.remove('moving');
	await frame();
	check('back to the first', width('follower'), '125px');

	/* The name moves to a scroller of the same range: the source changes without a scroll. */
	$('from').classList.remove('moving');
	$('to').classList.add('moving');
	await frame();
	check('the name moved', width('follower'), '175px');
	$('to').remove();
	await frame();
	check('no definer in the scope', width('follower'), '10px');
	console.log(failed ? 'RESULT FAIL' : 'RESULT PASS');
})();
</script>
HTML

# Scrolls that move timelines: %s is the animated element's timeline.
for page in unnamed:'scroll()' named:'--a'; do
	cat > "$work/${page%%:*}.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><title>walks</title>
<style>
  body { margin: 0; }
  #s { width: 100px; height: 100px; overflow: scroll; scroll-timeline: --a; }
  @keyframes k { from { width: 100px; } to { width: 200px; } }
  #t { width: 10px; height: 10px; animation: k linear; animation-timeline: ${page#*:}; }
</style>
<div id="s"><div id="t"></div><div style="height: 600px"></div></div>
<script>
var n = 0;
function step() {
	s.scrollTop = ++n * 5;
	if (n < 40)
		requestAnimationFrame(step);
	else
		requestAnimationFrame(function () { console.log('RESULT ' + getComputedStyle(t).width); });
}
requestAnimationFrame(step);
</script>
HTML
done

run() {
	BROWSER_SCROLL_TIMELINE=on timeout 60 "$browser" --run --stats --settle-ms=2000 "file://$work/$1.html" > "$work/$1.out" 2>&1
}

count() {
	sed -n "s/.*STATS.* $2=\([0-9]*\).*/\1/p" "$work/$1.out" | tail -1
}

failed=0

run names
grep -q 'RESULT PASS' "$work/names.out" || { grep 'FAIL\|RESULT' "$work/names.out" | head -30; failed=1; }

run unnamed
run named
grep -q 'RESULT' "$work/unnamed.out" || { echo "unnamed: did not finish"; failed=1; }
grep -q 'RESULT' "$work/named.out" || { echo "named: did not finish"; failed=1; }
# A counter still at 0 is not reported.
walks=$(count unnamed timeline.walk.count)
[ -z "$walks" ] || { echo "unnamed: $walks walks"; failed=1; }
# The names are gathered of a layout when asked for: at most once a layout.
walks=$(count named timeline.walk.count)
layouts=$(count named layout.count)
[ -n "$walks" ] && [ "$walks" -ge 1 ] && [ "$walks" -le "$layouts" ] || { echo "named: $walks walks, $layouts layouts"; failed=1; }

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($work)"
exit 1
