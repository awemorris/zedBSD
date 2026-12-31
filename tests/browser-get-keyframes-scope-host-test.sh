#!/bin/sh
# Checks which @keyframes rule a script reads for a CSS animation (getKeyframes(), and the animated values the script side makes):
# the rule of the shadow tree whose style rule wrote animation-name, adopted sheets included, and no rule of a sheet or a group whose
# condition does not hold.
# Last line: browser-get-keyframes-scope-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-get-keyframes-scope-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-get-keyframes-scope}
name=browser-get-keyframes-scope-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

failed=0

run_js_check() {
	label=$1
	want=$2
	out="$work/$label.out"
	timeout 60 "$browser" --run --settle-ms=600 "$work/$label.html" > "$out" 2>&1 || {
		echo "FAIL $label (run)"
		failed=1
		return
	}
	got=$(grep '^CHK ' "$out" | tr '\n' '|' | sed 's/|$//')
	if [ "$got" = "$want" ]; then
		echo "PASS $label"
	else
		echo "FAIL $label"
		echo "  want: $want"
		echo "  got:  $got"
		failed=1
	fi
}

# A closed shadow tree whose keyframes have the names of the document's: its own rules, ::before, the host, an adopted sheet, and the
# values the script side animates.
cat > "$work/shadow.html" <<'HTML'
<!DOCTYPE html><style>
@keyframes s { from, to { opacity: .3 } }
@keyframes bg { from, to { background-color: rgb(1, 1, 1) } }
#h1 { animation: s 1s paused both }
</style><div id=h1></div><script>
const C = (...a) => console.log('CHK', a.join(' | '));
const K = (a, p) => a.length ? a[0].effect.getKeyframes().map(k => k[p]).join() : 'none';
const r = h1.attachShadow({mode: 'closed'});
r.innerHTML = `<style>
@keyframes s { from, to { opacity: .7 } }
@keyframes bg { from, to { background-color: rgb(7, 7, 7); backdrop-filter: blur(7px) } }
#x { animation: s 1s paused both }
#y::before { content: ''; animation: s 1s paused both }
#b { animation: bg 1s paused both }
</style><div id=x>a</div><div id=y></div><div id=b>a</div><div id=ad>a</div>`;
const sheet = new CSSStyleSheet();
sheet.replaceSync('@keyframes ad { from, to { opacity: .6 } } #ad { animation: ad 1s paused both }');
r.adoptedStyleSheets = [sheet];
const x = r.getElementById('x'), y = r.getElementById('y'), b = r.getElementById('b'), ad = r.getElementById('ad');
C(K(x.getAnimations(), 'opacity'), K(y.getAnimations({subtree: true}), 'opacity'), K(h1.getAnimations(), 'opacity'), K(ad.getAnimations(), 'opacity'));
C(K(b.getAnimations(), 'backgroundColor'), getComputedStyle(b).backdropFilter);
</script>
HTML
run_js_check shadow 'CHK 0.7,0.7 | 0.7,0.7 | 0.3,0.3 | 0.6,0.6|CHK rgb(7, 7, 7),rgb(7, 7, 7) | blur(7px)'

# The document's rules under conditions, a disabled sheet and an adopted sheet.
cat > "$work/conditions.html" <<'HTML'
<!DOCTYPE html><style>
@media screen { @keyframes q { from, to { opacity: .21 } } }
@media print { @keyframes q { from, to { opacity: .22 } } }
@supports (display: block) { @media screen { @keyframes q { from, to { opacity: .23 } } } }
@supports (nope: 1) { @keyframes q { from, to { opacity: .24 } } }
#q { animation: q 1s paused both }
#a { animation: ad2 1s paused both }
</style><style media=print>@keyframes q { from, to { opacity: .25 } }</style><div id=q>a</div><div id=a>a</div><script>
const C = (...a) => console.log('CHK', a.join(' | '));
const K = (a, p) => a.length ? a[0].effect.getKeyframes().map(k => k[p]).join() : 'none';
C(K(q.getAnimations(), 'opacity'));
const late = document.createElement('style');
late.textContent = '@keyframes q { from, to { opacity: .26 } }';
document.head.appendChild(late);
late.sheet.disabled = true;
C(K(q.getAnimations(), 'opacity'));
const sheet = new CSSStyleSheet();
sheet.replaceSync('@keyframes ad2 { from, to { opacity: .55 } }');
document.adoptedStyleSheets = [sheet];
C(K(a.getAnimations(), 'opacity'));
</script>
HTML
run_js_check conditions 'CHK 0.23,0.23|CHK 0.23,0.23|CHK 0.55,0.55'

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
