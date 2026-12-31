#!/bin/sh
# Checks CSS animations along scroll() timelines (BROWSER_SCROLL_TIMELINE=on):
# the values as the scroller moves, the auto and written durations, the nearest
# scroller, when a sample is taken, a removed scroller, and that scrolls cost
# no layout where no timeline shows another value.
# Last line: browser-scroll-timeline-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-timeline-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-scroll-timeline}
name=browser-scroll-timeline-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/values.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>scroll timeline</title>
<style>
  .scroller { width: 100px; height: 100px; overflow: scroll; }
  .tall { height: 300px; }
  @keyframes k { from { width: 100px; } to { width: 200px; } }
  .box { width: 10px; height: 10px; animation: k linear; animation-timeline: scroll(); }
  #delayed { animation: k 1s linear 1s; animation-timeline: scroll(); }
  #filled { animation: k 1s linear both; animation-timeline: scroll(); }
  #held { animation: k linear paused; animation-timeline: scroll(); }
  #hidden { width: 100px; height: 100px; overflow: hidden; }
  #outer { position: relative; width: 100px; height: 100px; overflow: scroll; }
  #inner { width: 100px; height: 100px; overflow: scroll; }
  #absolute { position: absolute; top: 0; }
</style>
<div class="scroller" id="s"><div class="box" id="plain"></div><div class="box" id="delayed"></div><div class="box" id="filled"></div><div class="box" id="held"></div><div class="tall"></div></div>
<div id="hidden"><div class="box" id="clipped"></div><div class="tall"></div></div>
<div id="outer"><div id="inner"><div class="box" id="absolute"></div><div class="tall"></div></div><div class="tall"></div></div>
<div class="scroller" id="gone"><div class="box" id="moved"></div><div class="tall"></div></div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got !== expected) {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}
function width(id) {
	return getComputedStyle(document.getElementById(id)).width;
}
function frame() {
	return new Promise(function (resolve) { requestAnimationFrame(function () { requestAnimationFrame(resolve); }); });
}
var moved = document.getElementById('moved');
(async function () {
	await frame();
	check('0%', width('plain'), '100px');
	check('before the delay', width('delayed'), '10px');
	check('backwards fill', width('filled'), '100px');
	check('paused at 0%', width('held'), '100px');

	/* The range is the content's height over the box's: 4 boxes of 10px and 300px in 100px. */
	s.scrollTop = 120;
	check('a forced layout keeps the sample', width('plain'), '100px');
	await frame();
	check('50%', width('plain'), '150px');
	check('at the end of the delay', width('delayed'), '100px');
	check('1s is the whole range', width('filled'), '150px');
	check('paused keeps its time', width('held'), '100px');
	s.scrollTop = 180;
	await frame();
	check('75% with delay', width('delayed'), '150px');
	s.scrollTop = 240;
	await frame();
	check('100% without fill', width('plain'), '200px');
	check('100% of the delayed one', width('delayed'), '200px');

	/* overflow: hidden scrolls by script; an absolute box skips a static scroller. */
	document.getElementById('hidden').scrollTop = 105;
	inner.scrollTop = 100;
	await frame();
	check('hidden is a scroller', width('clipped'), '150px');
	check('the static scroller is skipped', width('absolute'), '100px');
	outer.scrollTop = 150;
	await frame();
	check('the containing block scroller', width('absolute'), '150px');

	/* The box leaves its scroller, which goes, and the memory of it is used again. */
	gone.scrollTop = 105;
	await frame();
	check('before the move', width('moved'), '150px');
	document.body.appendChild(moved);
	gone.remove();
	var waste = [];
	for (var i = 0; i < 200000; i++)
		waste.push({ a: i, b: 'x' + i });
	window.scrollBy(0, 10);
	await frame();
	check('the document has nothing to scroll', width('moved'), '10px');
	console.log(failed ? 'RESULT FAIL' : 'RESULT PASS');
})();
</script>
HTML

# The animation changes the height its scroller scrolls over.
cat > "$work/grow.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>grow</title>
<style>
  @keyframes k { from { height: 500px; } to { height: 900px; } }
  #s { width: 100px; height: 100px; overflow: scroll; }
  #t { height: 300px; animation: k linear both; animation-timeline: scroll(); }
</style>
<div id="s"><div id="t"></div></div>
<script>requestAnimationFrame(function () { requestAnimationFrame(function () { console.log('RESULT ' + getComputedStyle(t).height); }); });</script>
HTML

# 40 frames that each scroll the document by 5px; %s is the animated element's style.
for page in none:'' still:'#t { animation: k 1s linear 1s; animation-timeline: scroll(); }' seen:'#t { animation: k linear; animation-timeline: scroll(); }'; do
	cat > "$work/${page%%:*}.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><title>scrolls</title>
<style>
  body { height: 3000px; margin: 0; }
  @keyframes k { from { width: 100px; } to { width: 200px; } }
  #t { width: 10px; height: 10px; }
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
	# run NAME on|off: the page's console lines and its STATS line in NAME-MODE.out.
	if [ "$2" = on ]; then
		BROWSER_SCROLL_TIMELINE=on timeout 60 "$browser" --run --stats --settle-ms=2000 "file://$work/$1.html" > "$work/$1-$2.out" 2>&1
	else
		env -u BROWSER_SCROLL_TIMELINE timeout 60 "$browser" --run --stats --settle-ms=2000 "file://$work/$1.html" > "$work/$1-$2.out" 2>&1
	fi
}

layouts() {
	sed -n 's/.*STATS.* layout\.count=\([0-9]*\).*/\1/p' "$work/$1.out" | tail -1
}

failed=0

run values on
grep -q 'RESULT PASS' "$work/values-on.out" || { grep 'FAIL\|RESULT' "$work/values-on.out" | head -30; failed=1; }

# The first layout and one more for the sample, and one more for the range the sample changed.
run grow on
grep -q 'RESULT 500px' "$work/grow-on.out" || { echo "grow: $(grep RESULT "$work/grow-on.out")"; failed=1; }
count=$(layouts grow-on)
[ -n "$count" ] && [ "$count" -le 3 ] || { echo "grow: $count layouts"; failed=1; }

for page in none still seen; do
	run "$page" on
	run "$page" off
	grep -q 'RESULT done' "$work/$page-on.out" || { echo "$page: did not finish"; failed=1; }
done
none=$(layouts none-on)
[ -n "$none" ] && [ "$none" = "$(layouts none-off)" ] || { echo "none: $none layouts on, $(layouts none-off) off"; failed=1; }
# Before its delay all the way, the timeline's element is laid out once for its first sample and not for the scrolls.
still=$(layouts still-on)
[ -n "$still" ] && [ "$still" -le $((none + 1)) ] || { echo "still: $still layouts, $none without"; failed=1; }
seen=$(layouts seen-on)
[ -n "$seen" ] && [ "$seen" -gt $((none + 20)) ] || { echo "seen: $seen layouts, $none without"; failed=1; }

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($work)"
exit 1
