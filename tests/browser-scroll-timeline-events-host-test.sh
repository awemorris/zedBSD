#!/bin/sh
# Checks the events of CSS animations along scroll and view timelines
# (BROWSER_SCROLL_TIMELINE=on): animationstart, animationiteration,
# animationend and animationcancel as the scroll moves the animation through
# its range, and that the events of an animation along the document's time
# are as before.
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
</style>
<div class="scroller" id="s1"><div class="before"></div><div class="box one" id="one"></div><div class="after"></div></div>
<div class="scroller" id="s2"><div class="before"></div><div class="box three" id="three"></div><div class="after"></div></div>
<div class="scroller" id="s3"><div class="before"></div><div class="box none" id="none"></div><div class="after"></div></div>
<div class="box" id="timed"></div>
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
