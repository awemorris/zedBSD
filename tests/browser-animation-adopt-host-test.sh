#!/bin/sh
# Checks getAnimations() of an element moved into a frame's document: the
# Animation objects of the two documents are apart (cancelling the frame's
# leaves the page's), the moved element's animation is controlled through its
# new document, and the object taken before the move is idle.
# Last line: browser-animation-adopt-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-animation-adopt-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-animation-adopt-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-animation-adopt.XXXXXX")}
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><style>@keyframes m{from{opacity:0}to{opacity:1}}</style>
<body><iframe id=f srcdoc="<style>@keyframes m{from{opacity:0}to{opacity:1}}</style><div id=y></div>"></iframe><script>
var W = ms => new Promise(r => setTimeout(r, ms));
function say(name, value) { console.log('CHK ' + name + ' ' + JSON.stringify(value)); }
onload = async function () {
	var f = document.getElementById('f'), inner = f.contentDocument, a, A, b, B, m, M, N;
	a = document.createElement('div'); a.id = 'A'; a.style.animation = 'm 9s'; document.body.appendChild(a); A = a.getAnimations()[0];
	b = document.createElement('div'); b.id = 'B'; b.style.animation = 'm 9s'; inner.body.appendChild(b); B = b.getAnimations()[0];
	say('two', [A === B, A.effect.target.id, B && B.effect.target.id]);
	if (B) B.cancel();
	say('after-cancel', [a.getAnimations().length, b.getAnimations().length]);

	m = document.createElement('div'); m.id = 'M'; m.style.animation = 'm 9s'; document.body.appendChild(m); M = m.getAnimations()[0];
	await W(100);
	inner.body.appendChild(m);
	m.offsetTop;
	N = m.getAnimations()[0];
	say('moved', [N !== M, N.effect.target.id, inner.getAnimations().some(function (x) { return x.effect.target === m; })]);
	N.pause();
	await W(100);
	N.currentTime = 3000;
	say('moved-control', [N.playState, Math.round(N.currentTime), a.getAnimations().length, a.getAnimations()[0] === A, A.playState]);
	await W(100);
	say('old', [M.playState, M.currentTime]);
	console.log('DONE');
};
</script>
HTML
timeout 60 "$browser" --run --settle-ms=30000 --width=600 --height=400 "$work/test.html" > "$work/test.out" 2>&1
status=0
for line in \
    'CHK two [false,"A","B"]' \
    'CHK after-cancel [1,0]' \
    'CHK moved [true,"M",true]' \
    'CHK moved-control ["paused",3000,1,true,"running"]' \
    'CHK old ["idle",null]'
do
	grep -F -q "$line" "$work/test.out" || { echo "FAIL $line"; status=1; }
done
grep 'CHK ' "$work/test.out"
if [ "$status" = 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; fi
exit $status
