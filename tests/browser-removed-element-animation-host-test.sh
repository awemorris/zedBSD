#!/bin/sh
# Checks the CSS animations and transitions of elements that leave the
# document on the Linux host: their play state is idle and their time null as
# soon as a script reads them (an element inside a removed one too, and one
# put back at once), and one that a script plays again runs.  The lines are
# those of Chromium 156.
# Last line: browser-removed-element-animation-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-removed-element-animation-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-removed-element-animation}
name=browser-removed-element-animation-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><style>@keyframes k { from { opacity: 0 } to { opacity: 1 } } .a { animation: k 10s }</style>
<div id=outer><div id=inner class=a>x</div></div><div id=plain class=a>x</div><div id=moved class=a>x</div>
<div id=played class=a>x</div><div id=kept class=a>x</div><div id=changed>x</div>
<script>
var L = (...a) => console.log('CHK ' + a.map(String).join(' '));
var el = id => document.getElementById(id), first = e => e.getAnimations()[0];
var changed = el('changed');
changed.style.opacity = 1; getComputedStyle(changed).opacity;
changed.style.transition = 'opacity 5s'; changed.style.opacity = 0;
var a = {};
for (var id of ['inner', 'plain', 'moved', 'played', 'kept', 'changed']) a[id] = first(el(id));
var moved = el('moved'), plain = el('plain');
requestAnimationFrame(() => setTimeout(() => {
	L('start', Object.values(a).map(x => x.playState).join(' '));
	el('outer').remove();
	L('inside', a.inner.playState, a.inner.startTime, a.inner.pending);
	plain.remove();
	L('plain', a.plain.currentTime, a.plain.playState);
	changed.remove();
	L('transition', a.changed.playState);
	moved.remove(); document.body.append(moved);
	L('put back', first(moved) === a.moved, a.moved.playState);
	el('played').remove();
	L('played', a.played.playState);
	a.played.play();
	L('again', a.played.playState);
	document.body.append(plain);
	L('new one', first(plain) === a.plain, a.plain.playState, first(plain).playState);
	setTimeout(() => L('later', Object.values(a).map(x => x.playState).join(' ')), 100);
}, 60));
</script>
HTML
cat > "$work/expected" <<'EOF2'
CHK start running running running running running running
CHK inside idle null false
CHK plain null idle
CHK transition idle
CHK put back false idle
CHK played idle
CHK again running
CHK new one false idle running
CHK later idle idle idle running running idle
EOF2
timeout 60 "$browser" --run --settle-ms=800 "$work/page.html" > "$work/out" 2>&1
grep -a '^CHK' "$work/out" > "$work/actual"
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
