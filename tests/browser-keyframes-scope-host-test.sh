#!/bin/sh
# Checks which @keyframes rule an animation takes: the one of the tree (the document or a shadow tree) whose style rule wrote
# animation-name, among the rules whose media hold. Each keyframes rule gives an opacity, which the computed style shows.
# Last line: browser-keyframes-scope-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-keyframes-scope-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-keyframes-scope}
name=browser-keyframes-scope-host-test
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

# Document rules and names against one shadow tree, :host, ::slotted() and ::part().
cat > "$work/tree.html" <<'HTML'
<!DOCTYPE html><style>
@keyframes shared { from, to { opacity: .3 } }
@keyframes docOnly { from, to { opacity: .4 } }
#c1 { animation: shadowOnly 1s paused both }
#c2 { animation: shared 1s paused both }
#h6 { animation: shared 1s paused both }
#h8::part(p) { animation: shared 1s paused both }
#h8::part(q) { animation: shared 1s paused both }
</style><div id=c1>a</div><div id=c2>a</div><div id=h3></div><div id=h5></div><div id=h6></div><div id=h7><span id=sl>a</span></div><div id=h8></div><script>
const C = (...a) => console.log('CHK', a.join(' | '));
const op = (e) => getComputedStyle(e).opacity;
const S = '@keyframes shared { from, to { opacity: .7 } } @keyframes shadowOnly { from, to { opacity: .2 } }';
function shadow(id, css, html) {
  const r = document.getElementById(id).attachShadow({mode: 'open'});
  r.innerHTML = '<style>' + S + css + '</style>' + html;
  return r;
}
const r3 = shadow('h3', '#c3 { animation: shared 1s paused both } #c4 { animation: docOnly 1s paused both }', '<div id=c3>a</div><div id=c4>a</div>');
shadow('h5', ':host { animation: shared 1s paused both }', '<slot></slot>');
shadow('h6', '', '<slot></slot>');
shadow('h7', '::slotted(span) { animation: shared 1s paused both }', '<slot></slot>');
const r8 = shadow('h8', '@keyframes shared { from, to { opacity: .75 } } #a { animation-duration: 2s } #b { animation-duration: 2s !important }',
  '<div part=p id=a>a</div><div part=q id=b>a</div>');
const c4 = r3.getElementById('c4');
C(op(c1), op(c2), op(r3.getElementById('c3')), op(c4));
C(op(h5), op(h6), op(sl), op(r8.getElementById('a')), op(r8.getElementById('b')));
C(c1.getAnimations().length, c2.getAnimations().length, c4.getAnimations().length);
</script>
HTML
run_js_check tree 'CHK 1 | 0.3 | 0.7 | 1|CHK 0.7 | 0.3 | 0.7 | 0.3 | 0.3|CHK 0 | 1 | 0'

# Adopted sheets, nested trees, the style attribute, ::before, var(), inherit, and three trees with the same rules.
cat > "$work/nested.html" <<'HTML'
<!DOCTYPE html><style>
@keyframes shared { from, to { opacity: .3 } }
@keyframes docOnly { from, to { opacity: .4 } }
#d9 { animation: ad 1s paused both }
#h14 { animation: shared 1s paused both }
</style><div id=d9>a</div><div id=h9></div><div id=h10></div><div id=h11></div><div id=h14></div><div id=z1></div><div id=z2></div><div id=z3></div><script>
const C = (...a) => console.log('CHK', a.join(' | '));
const op = (e, p) => getComputedStyle(e, p).opacity;
const S = '@keyframes shared { from, to { opacity: .7 } } @keyframes shadowOnly { from, to { opacity: .2 } }';
function shadow(host, css, html) {
  const r = host.attachShadow({mode: 'open'});
  r.innerHTML = '<style>' + css + '</style>' + html;
  return r;
}
const run = 'animation: %s 1s paused both';
const use = (name) => run.replace('%s', name);
const r9 = shadow(h9, '', '<div id=in9>a</div>');
const sheet = new CSSStyleSheet();
sheet.replaceSync('@keyframes ad { from, to { opacity: .6 } } #in9 { ' + use('ad') + ' }');
r9.adoptedStyleSheets = [sheet];
C(op(r9.getElementById('in9')), op(d9));
const s1 = shadow(h10, '@keyframes nest { from, to { opacity: .25 } } @keyframes outerOnly { from, to { opacity: .5 } } #o1 { ' + use('nest') +
  ' } #o2 { ' + use('innerOnly') + ' }', '<div id=o1>a</div><div id=o2>a</div><div id=inner></div>');
const s2 = shadow(s1.getElementById('inner'), '@keyframes nest { from, to { opacity: .85 } } @keyframes innerOnly { from, to { opacity: .5 } } #i1 { ' +
  use('nest') + ' } #i2 { ' + use('outerOnly') + ' }', '<div id=i1>a</div><div id=i2>a</div>');
C(op(s1.getElementById('o1')), op(s2.getElementById('i1')), op(s1.getElementById('o2')), op(s2.getElementById('i2')));
const r11 = shadow(h11, S + " #y::before { content: ''; " + use('shared') + ' } #v { --n: shared; animation: var(--n) 1s paused both }',
  '<div id=a1 style="' + use('shared') + '">a</div><div id=a2 style="' + use('docOnly') + '">a</div><div id=y>a</div><div id=v>a</div>');
C(op(r11.getElementById('a1')), op(r11.getElementById('a2')), op(r11.getElementById('y'), '::before'), op(r11.getElementById('v')));
const r14 = shadow(h14, S + ' #k { animation: inherit }', '<div id=k>a</div>');
C(op(h14), op(r14.getElementById('k')));
const zs = [z1, z2, z3].map((host, i) => shadow(host, '#q { ' + use('z') + ' } @keyframes z { from, to { opacity: .' + (i + 1) + ' } }', '<div id=q>a</div>'));
C(zs.map(r => op(r.getElementById('q'))).join());
</script>
HTML
run_js_check nested 'CHK 0.6 | 1|CHK 0.25 | 0.85 | 1 | 1|CHK 0.7 | 1 | 0.7 | 0.7|CHK 0.3 | 0.3|CHK 0.1,0.2,0.3'

# Media: @media and <style media> around keyframes rules, and a frame whose width makes its rule hold.
cat > "$work/media.html" <<'HTML'
<!DOCTYPE html><style>
@media print { @keyframes mp { from, to { opacity: .5 } } }
@keyframes mq { from, to { opacity: .12 } }
@media print { @keyframes mq { from, to { opacity: .13 } } }
#e16 { animation: mp 1s paused both }
#e17 { animation: mq 1s paused both }
#e18 { animation: sp 1s paused both }
</style><style media=print>@keyframes sp { from, to { opacity: .5 } }</style><div id=e16>a</div><div id=e17>a</div><div id=e18>a</div><body><script>
const C = (...a) => console.log('CHK', a.join(' | '));
const wait = (ms) => new Promise(ok => setTimeout(ok, ms));
C(getComputedStyle(e16).opacity, getComputedStyle(e17).opacity, getComputedStyle(e18).opacity, e16.getAnimations().length);
(async () => {
  const m = document.createElement('iframe');
  m.style.cssText = 'width:600px;height:200px;border:0';
  m.srcdoc = '<style>@media (min-width:700px){@keyframes w{from,to{opacity:.5}}}#w{animation:w 1s paused both}</style><div id=w>a</div>';
  await new Promise(ok => { m.onload = ok; document.body.appendChild(m); });
  const W = () => m.contentWindow.getComputedStyle(m.contentDocument.getElementById('w')).opacity;
  await wait(100);
  C(W());
  m.style.width = '900px';
  await wait(100);
  C(W());
})();
</script></body>
HTML
run_js_check media 'CHK 1 | 0.12 | 1 | 0|CHK 1|CHK 0.5'

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
