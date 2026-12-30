#!/bin/sh
# # The events of the CSS animations of ::before and ::after come to the element,
# # with the pseudo-element named, each as its own beside the element's animation
# # of the same name.
# Last line: browser-animation-pseudo-events-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-animation-pseudo-events-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-animation-pseudo-events.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-animation-pseudo-events-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html>
<style>
@keyframes a { from { opacity: 0; } to { opacity: 1; } }
@keyframes b { from { transform: rotate(0deg); } to { transform: rotate(90deg); } }
div { height: 20px; }
div::before, div::after { content: "x"; display: inline-block; }
#one.on::before { animation: a 100ms; }
#one.on::after { animation: b 100ms 2; }
#two.on, #two.on::before { animation: a 100ms; }
#two.on::before { animation-duration: 200ms; }
#three.on::before { animation: a 10s; }
#four.on::before { animation: a 100ms paused; }
</style>
<div id="one"></div><div id="two"></div><div id="three"></div><div id="four"></div>
<script>
var log = [];
function check(name, got, want) {
  console.log((got === want ? 'PASS ' : 'FAIL ') + name + (got === want ? '' : ': ' + got + ' want ' + want));
}
['animationstart', 'animationiteration', 'animationend', 'animationcancel'].forEach(function (type) {
  document.addEventListener(type, function (e) {
    log.push(e.target.id + e.pseudoElement + ' ' + e.animationName + ' ' + type.slice(9) + ' ' + Math.round(e.elapsedTime * 10));
  });
});
function wait(ms) { return new Promise(function (done) { setTimeout(done, ms); }); }
function of(text) { return log.filter(function (line) { return line.startsWith(text + ' '); }).map(function (line) { return line.slice(text.length + 1); }).join(', '); }
function $(id) { return document.getElementById(id); }
async function run() {
  await wait(100);
  ['one', 'two', 'three', 'four'].forEach(function (id) { $(id).className = 'on'; });
  var listed = $('one').getAnimations({ subtree: true });
  check('the animations listed', listed.map(function (a) { return a.effect.target.id + a.effect.pseudoElement + ' ' + a.animationName; }).join(', '), 'one::before a, one::after b');
  check('not without the subtree', $('one').getAnimations().length, 0);
  var second = $('two').getAnimations({ subtree: true })[1], before = 0;
  second.finished.then(function () { before = of('two::before'); });
  await wait(1000);
  check('of the ::before', of('one::before'), 'a start 0, a end 1');
  check('of the ::after', of('one::after'), 'b start 0, b iteration 1, b end 2');
  check('of the element', of('two'), 'a start 0, a end 1');
  check('of its ::before with the same name', of('two::before'), 'a start 0, a end 2');
  check('the promise of its object', before === 0, false);
  check('the end of the element first', log.indexOf('two a end 1') < log.indexOf('two::before a end 2'), true);
  check('one that goes on', of('three::before'), 'a start 0');
  check('a paused one', of('four::before'), 'a start 0');
  $('three').className = '';
  await wait(200);
  check('one stopped', of('three::before').replace(/\d+$/, ''), 'a start 0, a cancel ');
  $('four').getAnimations({ subtree: true })[0].play();
  await wait(500);
  check('one played', of('four::before'), 'a start 0, a end 1');
  var parent = $('one').parentNode, one = $('one');
  log = [];
  one.remove();
  await wait(100);
  parent.appendChild(one);
  await wait(600);
  check('put back', of('one::before') + '; ' + of('one::after'), 'a start 0, a end 1; b start 0, b iteration 1, b end 2');
  console.log('done');
}
run();
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --width=800 --height=600 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
