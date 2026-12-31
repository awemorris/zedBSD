#!/bin/sh
# Checks, on the Linux host, the animations a script gave an element
# (Element.animate) that is not displayed for a while: they show their effect
# again, at the time they have by then, when display comes back.  The element
# may run, be paused or have ended with a fill meanwhile, get its animation or
# another time while it is hidden, be in a frame's document or on a scroll
# timeline, and have a transition of its own.  One cancelled or ended without a
# fill meanwhile shows nothing, and a hidden one asks for no frames.
# Last line: browser-script-animation-hidden-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-script-animation-hidden-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-script-animation-hidden}
name=browser-script-animation-hidden-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html>
<div id=s style="width:100px;height:100px;overflow:auto"><div style="height:500px"></div></div>
<iframe id=f srcdoc="<p id=inner>x</p>"></iframe>
<p id=running>x</p><p id=paused>x</p><p id=filled>x</p><p id=two>x</p><p id=late>x</p><p id=moved>x</p>
<p id=mixed style="transition:color 1s">x</p><p id=scrolled>x</p><p id=cancelled>x</p><p id=ended>x</p>
<script>
var L = (...a) => console.log('CHK ' + a.map(String).join(' ')), el = id => id === 'inner' ? f.contentDocument.getElementById(id) : document.getElementById(id);
var f = document.getElementById('f'), s = document.getElementById('s'), keys = [{ opacity: 0 }, { opacity: 1 }], long = 1e7;
var frames = () => new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r)));
var shown = id => (+el(id).ownerDocument.defaultView.getComputedStyle(el(id)).opacity).toFixed(2);
var ids = ['running', 'paused', 'filled', 'two', 'late', 'moved', 'mixed', 'scrolled', 'inner', 'cancelled', 'ended'];
addEventListener('load', async () => {
	var a = {};
	for (var id of ids) if (id !== 'late' && id !== 'scrolled') a[id] = el(id).animate(keys, { duration: long, delay: -long / 2 });
	a.paused.pause();
	a.filled.cancel();
	a.filled = el('filled').animate([{ opacity: 0 }, { opacity: 0.25 }], { duration: 1, fill: 'forwards' });
	el('two').animate([{ marginLeft: '0px' }, { marginLeft: '40px' }], { duration: long, delay: -long / 2 });
	s.scrollTop = 100;
	a.scrolled = el('scrolled').animate(keys, { timeline: new ScrollTimeline({ source: s }), fill: 'both' });
	await a.filled.finished;
	await frames();
	L('before', ids.map(shown).join(' '));
	for (var id of ids) el(id).style.display = 'none';
	await frames();
	a.late = el('late').animate(keys, { duration: long, delay: -long / 2 });
	a.moved.currentTime = 0.75 * long - long / 2;
	a.cancelled.cancel();
	a.ended.finish();
	s.scrollTop = 200;
	await frames();
	L('states', ids.map(id => a[id].playState).join(' '));
	for (var id of ids) el(id).style.display = '';
	L('at once', ids.map(shown).join(' '));
	await frames();
	L('after', ids.map(shown).join(' '), parseFloat(getComputedStyle(el('two')).marginLeft).toFixed(1));
	a.paused.currentTime = 0.1 * long - long / 2;
	el('running').style.display = 'none';
	el('running').style.display = '';
	L('again', shown('paused'), shown('running'));
});
</script>
HTML
cat > "$work/expected" <<'EOF2'
CHK before 0.50 0.50 0.25 0.50 1.00 0.50 0.50 0.25 0.50 0.50 0.50
CHK states running paused finished running running running running running running idle finished
CHK at once 0.50 0.50 0.25 0.50 0.50 0.75 0.50 0.50 0.50 1.00 1.00
CHK after 0.50 0.50 0.25 0.50 0.50 0.75 0.50 0.50 0.50 1.00 1.00 20.0
CHK again 0.10 0.50
EOF2
failed=0
BROWSER_SCROLL_TIMELINE=on timeout 60 "$browser" --run --settle-ms=2000 "$work/page.html" > "$work/out" 2>&1
grep -a '^CHK' "$work/out" > "$work/actual"
diff -u "$work/expected" "$work/actual" || failed=1

# An endless one of a hidden element: a style computed for each of the 300 frames of 5 seconds would count as many.
cat > "$work/idle.html" <<'HTML'
<!DOCTYPE html><p id=a>x</p><script>
var a = document.getElementById('a');
a.animate([{ opacity: 0 }, { opacity: 1 }], { duration: 1000, iterations: Infinity });
requestAnimationFrame(() => requestAnimationFrame(() => { a.style.display = 'none'; console.log('CHK hidden'); }));
</script>
HTML
timeout 60 "$browser" --run --stats --settle-ms=5000 "$work/idle.html" > "$work/idle.out" 2>&1
styles=$(sed -n 's/^ZBROWSER STATS final .* style\.share\.miss\.count=\([0-9]*\).*/\1/p' "$work/idle.out")
if ! grep -q '^CHK hidden' "$work/idle.out" || [ -z "$styles" ] || [ "$styles" -gt 50 ]; then
	echo "a hidden animation: ${styles:-no} styles were computed"
	failed=1
fi

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($work)"
exit 1
