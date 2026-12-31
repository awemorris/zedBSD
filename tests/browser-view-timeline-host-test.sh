#!/bin/sh
# Checks CSS animations along view timelines and animation-range
# (BROWSER_SCROLL_TIMELINE=on): the named ranges of a subject smaller and
# larger than the scrollport, offsets, fill outside a range, the insets and
# scroll-padding, moves that do not count, right-to-left and vertical scrollers,
# a pseudo-element and an svg shape, a subject that changes size, zoom, sticky
# subjects and sticky boxes around them (in a scroller, the document and from
# the right), and that a subject out of sight costs no layout as the document
# scrolls.
# Last line: browser-view-timeline-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-view-timeline-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-view-timeline}
name=browser-view-timeline-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The scroller is 100px high; a subject starts 200px down and is 40px high (or
# 150px).  So it enters at 100, is wholly in at 140 (250), starts leaving at
# 200 and has left at 240 (350).  Every range below is worked out from these.
cat > "$work/view.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>view timeline</title>
<style>
  body { margin: 0; }
  .scroller { width: 100px; height: 100px; overflow: scroll; }
  .before { height: 200px; }
  .after { height: 300px; }
  .s { width: 10px; height: 40px; view-timeline: --s; position: relative; }
  .s.big { height: 150px; }
  @keyframes k { from { z-index: 0; } to { z-index: 100; } }
  .p { position: absolute; z-index: -1; animation: k linear both; animation-timeline: --s; }
  .p.nofill { animation-fill-mode: none; }
  .c { animation-range: cover; }
  .n { animation-range: contain; }
  .e { animation-range: entry; }
  .x { animation-range: exit; }
  .ec { animation-range: entry-crossing; }
  .xc { animation-range: exit-crossing; }
  .r1 { animation-range: entry 25% entry 100%; }
  .r2 { animation-range-start: 100px; }
  .r3 { animation-range-start: calc(50% + 10px); }
  .own { width: 10px; height: 40px; z-index: -1; animation: k linear both; animation-timeline: view(); }
  .inset1 { animation-timeline: view(10px 20px); }
  .inset2 { animation-timeline: view(10%); }
  .padded { scroll-padding: 30px 0 10px 0; }
  .moved { transform: translateY(50px); }
  .relative { position: relative; top: 30px; }
  #transformed { transform: translateY(40px); }
  #rtl { direction: rtl; height: 30px; }
  #rtl > div { width: 540px; height: 10px; }
  #rtl .own { margin-right: 200px; width: 40px; height: 10px; animation-timeline: view(inline); }
  #vertical { writing-mode: vertical-rl; height: 30px; }
  #vertical > div { width: 540px; height: 10px; }
  #vertical .own { margin-right: 200px; width: 40px; height: 10px; }
  #host { height: 40px; }
  #host::before { content: ""; display: block; height: 40px; z-index: -1; animation: k linear both; animation-timeline: view(); }
  #shape { display: block; }
  #r { z-index: -1; animation: k linear both; animation-timeline: view(); }
  #zoomed { zoom: 1.5; }
  .hold { height: 200px; }
  .hold.low { height: 100px; }
  .spacer { height: 160px; }
  .stuck { position: sticky; top: 30px; }
  .stuck.below { top: auto; bottom: 10px; }
  .stuck.wrap { height: 60px; }
  .inner { position: sticky; top: 50px; }
  .contain { animation-range: contain; }
  .crossing { animation-range: entry-crossing; }
  #srtl { direction: rtl; height: 30px; }
  #srtl > div { width: 540px; height: 10px; white-space: nowrap; font-size: 0; line-height: 0; }
  #srtl i { display: inline-block; vertical-align: top; width: 200px; height: 10px; }
  #srtl .own { display: inline-block; vertical-align: top; position: sticky; right: 30px; width: 40px; height: 10px; animation-timeline: view(inline); }
</style>
<div class="scroller" id="small"><div class="before"></div><div class="s">
  <div class="p c"></div><div class="p n"></div><div class="p e"></div><div class="p x"></div><div class="p ec"></div><div class="p xc"></div>
  <div class="p r1"></div><div class="p r2"></div><div class="p r3"></div>
  <div class="p nofill c"></div><div class="p nofill n"></div></div><div class="after"></div></div>
<div class="scroller" id="large"><div class="before"></div><div class="s big">
  <div class="p c"></div><div class="p n"></div><div class="p e"></div><div class="p x"></div><div class="p ec"></div><div class="p xc"></div></div><div class="after"></div></div>
<div class="scroller" id="insets1"><div class="before"></div><div class="own inset1"></div><div class="after"></div></div>
<div class="scroller" id="insets2"><div class="before"></div><div class="own inset2"></div><div class="after"></div></div>
<div class="scroller padded" id="padded"><div class="before"></div><div class="own"></div><div class="after"></div></div>
<div class="scroller" id="translated"><div class="before"></div><div class="own moved"></div><div class="after"></div></div>
<div class="scroller" id="shifted"><div class="before"></div><div class="own relative"></div><div class="after"></div></div>
<div class="scroller" id="wrapped"><div class="before"></div><div id="transformed"><div class="own"></div></div><div class="after"></div></div>
<div class="scroller" id="rtl"><div><div class="own"></div></div></div>
<div class="scroller" id="vertical"><div><div class="own"></div></div></div>
<div class="scroller" id="pseudo"><div class="before"></div><div id="host"></div><div class="after"></div></div>
<div class="scroller" id="drawn"><div class="before"></div><svg id="shape" width="100" height="40"><rect id="r" x="0" y="0" width="100" height="40"></rect></svg><div class="after"></div></div>
<div class="scroller" id="growing"><div class="before"></div><div class="own" id="grows"></div><div class="after"></div></div>
<div class="scroller" id="zoomed"><div class="before"></div><div class="own"></div><div class="after"></div></div>
<div class="scroller" id="zoominset"><div class="before"></div><div class="own inset1" style="zoom: 1.5"></div><div class="after"></div></div>
<div class="scroller" id="stuck"><div class="before"></div><div class="hold"><div class="own stuck"></div></div><div class="after"></div></div>
<div class="scroller" id="stuckin"><div class="before"></div><div class="hold"><div class="own stuck contain"></div></div><div class="after"></div></div>
<div class="scroller" id="stuckcross"><div class="before"></div><div class="hold"><div class="own stuck below crossing"></div></div><div class="after"></div></div>
<div class="scroller" id="stuckend"><div class="before"></div><div class="hold"><div class="spacer"></div><div class="own stuck below"></div></div><div class="after"></div></div>
<div class="scroller" id="stuckendin"><div class="before"></div><div class="hold"><div class="spacer"></div><div class="own stuck below contain"></div></div><div class="after"></div></div>
<div class="scroller" id="limited"><div class="before"></div><div class="hold low"><div class="own stuck"></div></div><div class="after"></div></div>
<div class="scroller" id="limitedin"><div class="before"></div><div class="hold low"><div class="own stuck contain"></div></div><div class="after"></div></div>
<div class="scroller" id="nested"><div class="before"></div><div class="hold"><div class="stuck wrap"><div class="own inner"></div></div></div><div class="after"></div></div>
<div class="scroller" id="within"><div class="before"></div><div class="hold"><div class="stuck wrap"><div class="own"></div></div></div><div class="after"></div></div>
<div class="scroller" id="srtl"><div><i></i><div class="own"></div></div></div>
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
function z(element, pseudo) { return getComputedStyle(element, pseudo).zIndex; }
function probes(id, scroll, expected) {
	var list = $(id).querySelectorAll('.p');
	for (var i = 0; i < expected.length; i++)
		check(id + ' at ' + scroll + ' probe ' + list[i].className, z(list[i]), expected[i]);
}
function own(id) { return $(id).querySelector('.own'); }
async function at(id, x, y) {
	var scroller = $(id);
	scroller.scrollLeft = x;
	scroller.scrollTop = y;
	await frame();
}
(async function () {
	await frame();

	/* cover [100,240], contain [140,200], entry [100,140], exit [200,240], the crossings alike. */
	await at('small', 0, 110);
	probes('small', 110, ['7', '0', '25', '0', '25', '0']);
	await at('small', 0, 170);
	probes('small', 170, ['50', '50', '100', '0', '100', '0']);
	await at('small', 0, 230);
	probes('small', 230, ['93', '100', '100', '75', '100', '75']);

	/* Larger than the scrollport: cover [100,350], contain [200,250], entry [100,200], exit [250,350], crossings [100,250] and [200,350]. */
	await at('large', 0, 125);
	probes('large', 125, ['10', '0', '25', '0', '17', '0']);
	await at('large', 0, 225);
	probes('large', 225, ['50', '50', '100', '0', '83', '17']);
	await at('large', 0, 325);
	probes('large', 325, ['90', '100', '100', '75', '100', '83']);

	/* entry 25% is [110,140]; 100px past the start of cover is [200,240]; calc(50% + 10px) of cover is [180,240]. */
	var small = $('small').querySelectorAll('.p');
	await at('small', 0, 125);
	check('entry 25%', z(small[6]), '50');
	await at('small', 0, 210);
	check('100px', z(small[7]), '25');
	check('calc(50% + 10px)', z(small[8]), '50');

	/* Without fill: before and after the range nothing; at the ends of the timeline the value; at an inner end nothing. */
	await at('small', 0, 90);
	check('before cover', z(small[9]), '-1');
	await at('small', 0, 100);
	check('start of the timeline', z(small[9]), '0');
	await at('small', 0, 240);
	check('end of the timeline', z(small[9]), '100');
	await at('small', 0, 260);
	check('after cover', z(small[9]), '-1');
	await at('small', 0, 135);
	check('before contain', z(small[10]), '-1');
	await at('small', 0, 140);
	check('start of contain', z(small[10]), '0');
	await at('small', 0, 200);
	check('end of contain', z(small[10]), '-1');

	/* 10px at the start and 20px at the end: cover [120,230]; 10%: [110,230]; auto is the scroll-padding: [110,210]. */
	await at('insets1', 0, 175);
	check('inset px', z(own('insets1')), '50');
	await at('insets2', 0, 170);
	check('inset %', z(own('insets2')), '50');
	await at('padded', 0, 135);
	check('inset auto', z(own('padded')), '25');

	/* A transform of the subject or between it and the scroller does not count: [100,240]. */
	await at('translated', 0, 170);
	check('transform', z(own('translated')), '50');
	await at('shifted', 0, 170);
	/* A relative offset is where the subject is placed: 30px down, [130,270], and (170 - 130) / 140 is 28.6 percent. */
	check('relative', z(own('shifted')), '29');
	await at('wrapped', 0, 170);
	check('a transform between', z(own('wrapped')), '50');

	/* From the right: the subject starts 200px from the start of the writing direction, the scroll is negative. */
	await at('rtl', -170, 0);
	check('rtl', z(own('rtl')), '50');
	await at('vertical', -170, 0);
	check('vertical-rl', z(own('vertical')), '50');

	/* A pseudo-element and a shape drawn in an svg as subjects. */
	await at('pseudo', 0, 170);
	check('pseudo-element', z($('host'), '::before'), '50');
	await at('drawn', 0, 170);
	check('svg shape', z($('r')), '50');

	/* A subject grown to 80px is measured on the frame that lays it out: cover [100,280]. */
	await at('growing', 0, 170);
	check('before growing', z($('grows')), '50');
	$('grows').style.height = '80px';
	await frame();
	check('grown', z($('grows')), '39');

	/* zoom 1.5 on the scroller: everything of it is half as large again, cover [150,360] of 660px of scroll. */
	var zoomed = $('zoomed');
	zoomed.scrollTop = (zoomed.scrollHeight - zoomed.clientHeight) * 255 / 660;
	await frame();
	check('zoom', z(own('zoomed')), '50');

	/* A zoomed subject's size and insets are zoomed with it: o 200, size 60, port 100, insets 15 and 30: [130,245]. */
	await at('zoominset', 0, 187.5);
	check('zoomed insets', z(own('zoominset')), '50');

	/* Stuck 30px from the top from 170 to 330: it leaves only after that.  cover [100,400], contain [140,360]. */
	await at('stuck', 0, 250);
	check('sticky top, cover', z(own('stuck')), '50');
	await at('stuckin', 0, 195);
	check('sticky top, contain', z(own('stuckin')), '25');
	/* Stuck 10px from the bottom while the scroll is 150 to 310, so it enters at 100: cover [100,400], contain [140,360]. */
	await at('stuckend', 0, 250);
	check('sticky bottom, cover', z(own('stuckend')), '50');
	await at('stuckendin', 0, 195);
	check('sticky bottom, contain', z(own('stuckendin')), '25');
	/* Placed at the top of its block, the bottom offset never holds it: entry-crossing is [100,140] as with none. */
	await at('stuckcross', 0, 120);
	check('sticky bottom, entry crossing', z(own('stuckcross')), '50');
	/* Its block ends 60px below it: stuck from 170 to 230 only, cover [100,300], contain [140,260]. */
	await at('limited', 0, 200);
	check('sticky limited, cover', z(own('limited')), '50');
	await at('limitedin', 0, 170);
	check('sticky limited, contain', z(own('limitedin')), '25');
	/* A sticky box in a sticky box: the subject stands 50px down from 150 to 310, cover [100,400]. */
	await at('nested', 0, 250);
	check('sticky nested', z(own('nested')), '50');
	/* A plain subject in a sticky box: stuck from 170 to 310, cover [100,380]. */
	await at('within', 0, 240);
	check('sticky around', z(own('within')), '50');
	/* From the right, stuck 30px from the start from 170 on: cover [100,540], contain [140,500]. */
	await at('srtl', -320, 0);
	check('sticky rtl', z(own('srtl')), '50');
	console.log(failed ? 'RESULT FAIL' : 'RESULT PASS');
})();
</script>
HTML

# The document's scroller: a sticky subject at the top from 2000 to 2560, so cover runs from 2000 less the height to 2600.
cat > "$work/document.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>sticky in the document</title>
<style>
  body { margin: 0; }
  @keyframes k { from { z-index: 0; } to { z-index: 100; } }
  .space { height: 2000px; }
  .hold { height: 600px; }
  #s { position: sticky; top: 0; width: 10px; height: 40px; z-index: -1; animation: k linear both; animation-timeline: view(); }
</style>
<div class="space"></div><div class="hold"><div id="s"></div></div><div class="space"></div>
<script>
function frame() {
	return new Promise(function (resolve) { requestAnimationFrame(function () { requestAnimationFrame(resolve); }); });
}
(async function () {
	await frame();
	window.scrollTo(0, 2300 - innerHeight / 2);
	await frame();
	var got = getComputedStyle(document.getElementById('s')).zIndex;
	console.log(got === '50' ? 'RESULT PASS' : 'RESULT FAIL ' + got);
})();
</script>
HTML

# 40 frames that each scroll the document by 5px; %s is the animated element's style, its subject out of sight.
for page in none:'' away:'#t { animation: k linear; animation-timeline: view(); }'; do
	cat > "$work/${page%%:*}.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><title>scrolls</title>
<style>
  body { height: 6000px; margin: 0; }
  @keyframes k { from { width: 100px; } to { width: 200px; } }
  #t { position: absolute; top: 4000px; width: 10px; height: 10px; }
  ${page#*:}
</style>
<div id="t"></div>
<script>
var n = 0;
function step() {
	window.scrollTo(0, ++n * 5);
	if (n < 40)
		requestAnimationFrame(step);
	else
		requestAnimationFrame(function () { console.log('RESULT done'); });
}
requestAnimationFrame(step);
</script>
HTML
done

run() {
	BROWSER_SCROLL_TIMELINE=on timeout 60 "$browser" --run --stats --settle-ms=2000 "file://$work/$1.html" > "$work/$1.out" 2>&1
}

layouts() {
	sed -n 's/.*STATS.* layout\.count=\([0-9]*\).*/\1/p' "$work/$1.out" | tail -1
}

failed=0

run view
grep -q 'RESULT PASS' "$work/view.out" || { grep 'FAIL\|RESULT' "$work/view.out" | head -40; failed=1; }

run document
grep -q 'RESULT PASS' "$work/document.out" || { grep 'RESULT' "$work/document.out"; failed=1; }

run none
run away
for page in none away; do
	grep -q 'RESULT done' "$work/$page.out" || { echo "$page: did not finish"; failed=1; }
done
none=$(layouts none)
away=$(layouts away)
[ -n "$none" ] && [ -n "$away" ] && [ "$away" -le $((none + 1)) ] || { echo "away: $away layouts, $none without"; failed=1; }

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($work)"
exit 1
