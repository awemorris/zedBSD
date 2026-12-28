#!/bin/sh
# Checks the order of the events of CSS animations and transitions that begin,
# or are cancelled, together, against the lines Chromium 156 gives: of the
# events of one time a transition's come before an animation's, whichever
# element comes first in the document, in a frame's update, in a task and in a
# layout a script asks for (in an iframe too).  An event of a later time (after
# a delay) comes later whatever it is of.  Of what goes together with its
# elements, the animations are told first.
# Last line: browser-motion-event-order-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-motion-event-order-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-motion-event-order}
name=browser-motion-event-order-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body><script>
var STYLE = '@keyframes k { from { left: 1px } to { left: 9px } } div { height: 5px; width: 20px; position: relative }' +
  '.t { transition: height 5s linear } .t.x { height: 50px } .a.x { animation: k 5s linear }' +
  '.d.t { transition-delay: .1s } .d.a.x { animation-delay: .1s } .n.t { transition-delay: -1s } .n.a.x { animation-delay: -1s }';
var NAMES = ['transitionrun', 'transitionstart', 'transitioncancel', 'animationstart', 'animationcancel'];
var wait = ms => new Promise(r => setTimeout(r, ms));
async function all(D, W, where, ways) {
  var ev = [], style = D.createElement('style');
  style.textContent = STYLE;
  D.head.append(style);
  NAMES.forEach(n => D.addEventListener(n, e => ev.push(e.target.id + ':' + n)));
  async function one(label, how, specs, change) {
    var made = specs.map(s => { var d = D.createElement('div'); d.id = s[0]; d.className = s[1]; D.body.append(d); return d; });
    D.body.offsetWidth;
    await wait(60);
    async function go(act) {
      if (how === 'frame') await new Promise(r => W.requestAnimationFrame(() => { act(); r(); }));
      else act();
      if (how === 'layout') D.body.offsetWidth;
    }
    await go(() => made.forEach(e => e.classList.add('x')));
    await wait(300);
    if (change) {
      ev.length = 0;
      await go(() => change(made));
      await wait(150);
    }
    console.log('CHK ' + where + ' ' + label + ' ' + how + ': ' + ev.join(' '));
    made.forEach(e => e.remove());
    D.body.offsetWidth;
    await wait(60);
    ev.length = 0;
  }
  for (var how of ways) {
    await one('same', how, [['s', 't a']]);
    await one('animation-first', how, [['a', 'a'], ['t', 't']]);
    await one('transition-first', how, [['t', 't'], ['a', 'a']]);
    await one('transition-later', how, [['a', 'a'], ['t', 'd t']]);
    await one('animation-later', how, [['a', 'd a'], ['t', 't']]);
    await one('animation-begun', how, [['a', 'n a'], ['t', 't']]);
    await one('transition-begun', how, [['a', 'a'], ['t', 'n t']]);
    await one('hidden', how, [['a', 'a'], ['t', 't']], made => made.forEach(e => { e.style.display = 'none'; }));
  }
}
(async function () {
  await wait(50);
  await all(document, window, 'page', ['layout', 'frame', 'task']);
  var f = document.createElement('iframe');
  f.style.cssText = 'width:500px;height:300px';
  document.body.append(f);
  await wait(50);
  await all(f.contentDocument, f.contentWindow, 'frame', ['layout']);
  console.log('CHK END');
})();
</script>
HTML

# The lines, the same in each place and way.
expect() {
	cat <<EXPECTED
CHK $1 same $2: s:transitionrun s:transitionstart s:animationstart
CHK $1 animation-first $2: t:transitionrun t:transitionstart a:animationstart
CHK $1 transition-first $2: t:transitionrun t:transitionstart a:animationstart
CHK $1 transition-later $2: t:transitionrun a:animationstart t:transitionstart
CHK $1 animation-later $2: t:transitionrun t:transitionstart a:animationstart
CHK $1 animation-begun $2: t:transitionrun t:transitionstart a:animationstart
CHK $1 transition-begun $2: t:transitionrun t:transitionstart a:animationstart
CHK $1 hidden $2: a:animationcancel t:transitioncancel
EXPECTED
}
{
	expect page layout
	expect page frame
	expect page task
	expect frame layout
} > "$work/expected"
echo 'CHK END' >> "$work/expected"

for way in --async --threads; do
	timeout 120 "$browser" --run "$way" --settle-ms=60000 "$work/page.html" > "$work/out$way" 2>&1
	grep '^CHK ' "$work/out$way" > "$work/lines$way"
	if cmp -s "$work/expected" "$work/lines$way"; then
		echo "PASS $way"
	else
		echo "FAIL $way"
		diff "$work/expected" "$work/lines$way"
		failed=1
	fi
done

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
