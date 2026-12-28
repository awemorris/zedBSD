#!/bin/sh
# Checks CSS Containment 2 propagation stopping (overflow, background,
# writing-mode, direction), body self-scrolling (scrollTop, window.scrollTo,
# hit testing, fixed-position boxes), style containment scoping for counters,
# quotes, and ordered list items (nested, sibling, reversed), contain syntax
# parsing and canonical serialization, and dynamic script toggling with layout
# cache and flex memo verification.
# Last line: browser-containment-scope-host-test: PASS or FAIL.
#   BROWSER=path/to/browser BROWSER_FONT=path/to/font.ttf sh tests/browser-containment-scope-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
font=${BROWSER_FONT:-}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-containment-scope.XXXXXX")}
name=browser-containment-scope-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

run_browser() {
	if [ -n "$font" ]; then
		BROWSER_LAYOUT_CACHE=verify BROWSER_LAYOUT_CACHE_STATS=1 BROWSER_LAYOUT_MEMO_VERIFY=1 \
			timeout 60 "$browser" "--font=$font" "$@"
	else
		BROWSER_LAYOUT_CACHE=verify BROWSER_LAYOUT_CACHE_STATS=1 BROWSER_LAYOUT_MEMO_VERIFY=1 \
			timeout 60 "$browser" "$@"
	fi
}

# 1. Propagation stopping: background, overflow, writing-mode, direction, and
#    body self-scrolling with hit test, window.scrollTo, and fixed boxes.
cat > "$work/prop-bg-stop.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html, body { margin: 0; width: 100px; height: 100px; }
body { background: rgb(255, 0, 0); contain: style; }
</style>
<body></body>
HTML

cat > "$work/prop-bg-html-stop.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html { margin: 0; width: 100px; height: 100px; contain: size; }
body { margin: 0; width: 100px; height: 100px; background: rgb(255, 0, 0); }
</style>
<body></body>
HTML

cat > "$work/prop-bg-normal.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html, body { margin: 0; width: 100px; height: 100px; }
body { background: rgb(0, 128, 0); }
</style>
<body></body>
HTML

cat > "$work/prop-bg-toggle-fresh.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html, body { margin: 0; width: 100px; height: 100px; }
body { background: rgb(255, 0, 0); contain: layout; }
</style>
<body></body>
HTML

cat > "$work/prop-bg-toggle.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html, body { margin: 0; width: 100px; height: 100px; }
body { background: rgb(255, 0, 0); }
</style>
<body><script>
document.body.offsetHeight;
document.body.style.contain = 'layout';
document.body.offsetHeight;
</script></body>
HTML

cat > "$work/prop-bg-ct-toggle.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html, body { margin: 0; width: 100px; height: 100px; }
body { background: rgb(255, 0, 0); }
</style>
<body><script>
document.body.offsetHeight;
document.body.style.containerType = 'inline-size';
document.body.offsetHeight;
</script></body>
HTML

cat > "$work/prop-bg-cv-toggle.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html, body { margin: 0; width: 100px; height: 100px; }
body { background: rgb(255, 0, 0); }
</style>
<body><script>
document.body.offsetHeight;
document.body.style.contentVisibility = 'auto';
document.body.offsetHeight;
</script></body>
HTML

cat > "$work/prop-wm-dir.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html { margin: 0; }
body { margin: 0; width: 120px; height: 120px; direction: rtl; contain: layout; }
</style>
<body><p>text</p>
<script>
document.body.offsetHeight;
console.log('CASE dir-init-laid', getComputedStyle(document.documentElement).direction);
document.body.style.contain = 'none';
console.log('CASE dir-none-dirty', getComputedStyle(document.documentElement).direction);
document.body.offsetHeight;
console.log('CASE dir-none-laid', getComputedStyle(document.documentElement).direction);
document.body.style.contain = 'style';
console.log('CASE dir-style-dirty', getComputedStyle(document.documentElement).direction);
document.body.offsetHeight;
console.log('CASE dir-style-laid', getComputedStyle(document.documentElement).direction);
document.body.style.contain = 'none';
document.documentElement.style.contain = 'paint';
console.log('CASE dir-html-dirty', getComputedStyle(document.documentElement).direction);
document.body.offsetHeight;
console.log('CASE dir-html-laid', getComputedStyle(document.documentElement).direction);
document.documentElement.style.contain = 'none';
document.body.style.writingMode = 'vertical-rl';
console.log('CASE wm-prop', getComputedStyle(document.documentElement).writingMode);
document.body.style.containerType = 'inline-size';
console.log('CASE wm-ct-stop', getComputedStyle(document.documentElement).writingMode);
document.body.style.containerType = 'normal';
document.body.style.contentVisibility = 'auto';
console.log('CASE wm-cv-stop', getComputedStyle(document.documentElement).writingMode);
</script></body>
HTML

cat > "$work/prop-scroll-body.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html { margin: 0; width: 300px; height: 600px; }
body { margin: 0; width: 120px; height: 120px; overflow: auto; contain: layout; }
#top { width: 100px; height: 100px; background: rgb(0, 128, 0); }
#bot { width: 100px; height: 100px; background: rgb(0, 0, 255); }
#fix { position: fixed; top: 10px; left: 10px; width: 20px; height: 20px; background: rgb(255, 255, 0); }
</style>
<body><div id=top></div><div id=bot></div><div id=fix></div>
<script>
var ext = document.createElement('div');
ext.id = 'ext';
ext.style.cssText = 'width:50px;height:500px;';
document.documentElement.appendChild(ext);
console.log('CASE layout-init',
	document.elementFromPoint(50, 50).id,
	document.elementFromPoint(50, 150).id || 'none',
	Math.round(document.getElementById('fix').getBoundingClientRect().top));
document.body.scrollTop = 80;
console.log('CASE layout-scrolled',
	document.body.scrollTop,
	window.scrollY,
	document.elementFromPoint(50, 50).id,
	Math.round(document.getElementById('fix').getBoundingClientRect().top));
window.scrollTo(0, 100);
console.log('CASE layout-win-scrolled',
	document.body.scrollTop,
	window.scrollY,
	Math.round(document.getElementById('fix').getBoundingClientRect().top));
window.scrollTo(0, 0);
document.body.style.contain = 'style';
console.log('CASE style-fixed',
	document.body.scrollTop,
	Math.round(document.getElementById('fix').getBoundingClientRect().top));
window.scrollTo(0, 100);
console.log('CASE style-win-fixed',
	window.scrollY,
	Math.round(document.getElementById('fix').getBoundingClientRect().top));
</script></body>
HTML

cat > "$work/prop-scroll-toggle.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
html { margin: 0; width: 100px; height: 100px; contain: layout; }
body { margin: 0; width: 100px; height: 100px; display: flow-root; overflow: hidden; }
#a { width: 100px; height: 100px; background: rgb(0, 128, 0); }
#b { width: 100px; height: 100px; background: rgb(255, 0, 0); }
</style>
<body><div id=a></div><div id=b></div>
<script>
document.body.scrollTop = 100;
console.log('CASE tog-1', document.body.scrollTop, Math.round(document.getElementById('a').getBoundingClientRect().top));
document.documentElement.style.contain = 'none';
console.log('CASE tog-2', document.body.scrollTop, Math.round(document.getElementById('a').getBoundingClientRect().top));
document.documentElement.style.contain = 'layout';
console.log('CASE tog-3', document.body.scrollTop, Math.round(document.getElementById('a').getBoundingClientRect().top));
document.documentElement.style.contain = 'none';
console.log('CASE tog-4', document.body.scrollTop, Math.round(document.getElementById('a').getBoundingClientRect().top));
</script></body>
HTML

# 2. Counter and quote scoping: nested, sibling, list-item, and dynamic toggle.
cat > "$work/scope-counters-fresh.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
body { margin: 0; counter-reset: n 10; quotes: "A" "Z" "1" "9" "(" ")"; }
.sc { contain: style; }
.self { contain: style; counter-increment: n 1; }
.self::before, .self::after { content: counters(n, '.') " "; }
.self::after { counter-increment: n 2; }
.set { contain: style; counter-set: s 1; }
.set::before, .set::after { content: counters(s, '.') " "; }
.set::after { counter-set: s 2; }
.sib { counter-increment: n 4; }
.out::after { content: "[" counter(n) "]"; }
.q::before { content: open-quote; }
.q::after { content: close-quote; }
.qo::before { content: open-quote; }
.qc::after { content: close-quote; }
.qno::before { content: no-open-quote; }
.qnc::after { content: no-close-quote; }
li::before { content: counter(list-item) ":"; }
</style>
<body>
<div id=d1 class=self></div>
<div id=ds class=set></div>
<div id=d2 class=sc><span class=sib></span><span class=sib></span><div id=dn class=sc><span class=sib></span><div class=out></div></div><div class=out></div></div>
<div id=d3 class=out></div>
<div class=q><span id=q1 class="sc qo"></span></div>
<div class=q><span id=q2 class="sc qc"></span></div>
<div class=q><span id=q3 class="sc qno"></span></div>
<div class=q><span id=q4 class="sc qnc"></span></div>
<ol reversed>
  <li>A</li>
  <li>B</li>
  <div id=olw class=sc>
    <li>X</li>
    <li>Y</li>
  </div>
  <li>C</li>
  <li>D</li>
</ol>
</body>
HTML

cat > "$work/scope-counters-toggle.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
body { margin: 0; counter-reset: n 10; quotes: "A" "Z" "1" "9" "(" ")"; }
.sc { contain: style; }
.self { counter-increment: n 1; }
.self::before, .self::after { content: counters(n, '.') " "; }
.self::after { counter-increment: n 2; }
.set { counter-set: s 1; }
.set::before, .set::after { content: counters(s, '.') " "; }
.set::after { counter-set: s 2; }
.sib { counter-increment: n 4; }
.out::after { content: "[" counter(n) "]"; }
.q::before { content: open-quote; }
.q::after { content: close-quote; }
.qo::before { content: open-quote; }
.qc::after { content: close-quote; }
.qno::before { content: no-open-quote; }
.qnc::after { content: no-close-quote; }
li::before { content: counter(list-item) ":"; }
</style>
<body>
<div id=d1 class=self></div>
<div id=ds class=set></div>
<div id=d2><span class=sib></span><span class=sib></span><div id=dn><span class=sib></span><div class=out></div></div><div class=out></div></div>
<div id=d3 class=out></div>
<div class=q><span id=q1 class=qo></span></div>
<div class=q><span id=q2 class=qc></span></div>
<div class=q><span id=q3 class=qno></span></div>
<div class=q><span id=q4 class=qnc></span></div>
<ol reversed>
  <li>A</li>
  <li>B</li>
  <div id=olw>
    <li>X</li>
    <li>Y</li>
  </div>
  <li>C</li>
  <li>D</li>
</ol>
<script>
document.body.offsetHeight;
['d1', 'ds', 'd2', 'dn', 'q1', 'q2', 'q3', 'q4', 'olw'].forEach(function (id) {
	document.getElementById(id).style.contain = 'style';
});
document.body.offsetHeight;
</script>
</body>
HTML

# 3. Syntax parsing, canonical serialization, stylesheet rules, and flex memo check.
cat > "$work/syntax-and-flex.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
.flex { display: flex; width: 300px; counter-reset: f 5; }
.item { flex: 1; }
.inc { counter-increment: f 2; }
.inc::before { content: counters(f, '.'); }
</style>
<body>
<div id=box></div>
<div class=flex>
  <div id=f1 class=item><div class=inc></div><div class=inc></div></div>
  <div id=f2 class=item><div class=inc></div></div>
</div>
<script>
var d = document.getElementById('box');
var valid = [
	['none', 'none', 'none'],
	['strict', 'strict', 'strict'],
	['content', 'content', 'content'],
	['size', 'size', 'size'],
	['inline-size', 'inline-size', 'inline-size'],
	['layout', 'layout', 'layout'],
	['style', 'style', 'style'],
	['paint', 'paint', 'paint'],
	['layout size', 'size layout', 'size layout'],
	['paint style', 'style paint', 'style paint'],
	['layout style paint', 'layout style paint', 'content'],
	['layout paint style size', 'size layout style paint', 'strict'],
	['layout inline-size', 'inline-size layout', 'inline-size layout'],
	['paint style layout inline-size', 'inline-size layout style paint', 'inline-size layout style paint'],
	['LAYOUT', 'layout', 'layout'],
	['PAINT  STYLE', 'style paint', 'style paint']
];
var invalid = [
	'auto', 'layout layout', 'strict layout', 'paint strict',
	'paint layout style paint', 'none none', 'none strict',
	'strict strict', 'strict none', 'strict content',
	'size layout size', 'paint content', 'size inline-size',
	'inline-size inline-size'
];
var syn_bad = 0;
valid.forEach(function (row) {
	d.style.cssText = '';
	d.style.setProperty('contain', row[0]);
	var spec = d.style.getPropertyValue('contain');
	var comp = getComputedStyle(d).getPropertyValue('contain');
	d.style.cssText = '';
	d.style.setProperty('contain', spec);
	var rt = d.style.getPropertyValue('contain');
	if (spec !== row[1] || comp !== row[2] || rt !== row[1]) {
		console.log('SYN_ERR valid', row[0], spec, comp, rt);
		syn_bad++;
	}
});
invalid.forEach(function (val) {
	d.style.cssText = '';
	d.style.setProperty('contain', val);
	var spec = d.style.getPropertyValue('contain');
	if (spec !== '') {
		console.log('SYN_ERR invalid', val, spec);
		syn_bad++;
	}
});
var st = document.createElement('style');
st.textContent = '#a { contain: layout paint style size; } #b { contain: layout style paint; }';
document.head.appendChild(st);
var s0 = st.sheet.cssRules[0].style.contain;
var s1 = st.sheet.cssRules[1].style.contain;
if (s0 !== 'size layout style paint' || s1 !== 'layout style paint') {
	console.log('SYN_ERR sheet', s0, s1);
	syn_bad++;
}
console.log('CASE syn-bad', syn_bad);

var f1 = document.getElementById('f1');
['style', 'content', 'strict', 'none', 'inline-size layout', 'none'].forEach(function (v) {
	f1.style.contain = v;
	f1.offsetHeight;
});
console.log('CASE flex-done', f1.offsetHeight > 0 ? 'ok' : 'bad');
</script>
</body>
HTML

run_browser --render --width=200 --height=200 --settle-ms=200 --output="$work/prop-bg-stop.ppm" "$work/prop-bg-stop.html" > "$work/prop-bg-stop.log" 2>&1 || { echo "$name: FAIL (render prop-bg-stop)"; exit 1; }
run_browser --render --width=200 --height=200 --settle-ms=200 --output="$work/prop-bg-html-stop.ppm" "$work/prop-bg-html-stop.html" > "$work/prop-bg-html-stop.log" 2>&1 || { echo "$name: FAIL (render prop-bg-html-stop)"; exit 1; }
run_browser --render --width=200 --height=200 --settle-ms=200 --output="$work/prop-bg-normal.ppm" "$work/prop-bg-normal.html" > "$work/prop-bg-normal.log" 2>&1 || { echo "$name: FAIL (render prop-bg-normal)"; exit 1; }
run_browser --render --width=200 --height=200 --settle-ms=200 --output="$work/prop-bg-toggle-fresh.ppm" "$work/prop-bg-toggle-fresh.html" > "$work/prop-bg-toggle-fresh.log" 2>&1 || { echo "$name: FAIL (render prop-bg-toggle-fresh)"; exit 1; }
run_browser --render --width=200 --height=200 --settle-ms=200 --output="$work/prop-bg-toggle.ppm" "$work/prop-bg-toggle.html" > "$work/prop-bg-toggle.log" 2>&1 || { echo "$name: FAIL (render prop-bg-toggle)"; exit 1; }
run_browser --render --width=200 --height=200 --settle-ms=200 --output="$work/prop-bg-ct-toggle.ppm" "$work/prop-bg-ct-toggle.html" > "$work/prop-bg-ct-toggle.log" 2>&1 || { echo "$name: FAIL (render prop-bg-ct-toggle)"; exit 1; }
run_browser --render --width=200 --height=200 --settle-ms=200 --output="$work/prop-bg-cv-toggle.ppm" "$work/prop-bg-cv-toggle.html" > "$work/prop-bg-cv-toggle.log" 2>&1 || { echo "$name: FAIL (render prop-bg-cv-toggle)"; exit 1; }
run_browser --run --width=300 --height=300 --settle-ms=200 "$work/prop-wm-dir.html" > "$work/prop-wm-dir.log" 2>&1 || { echo "$name: FAIL (run prop-wm-dir)"; exit 1; }
run_browser --run --width=300 --height=300 --settle-ms=200 "$work/prop-scroll-body.html" > "$work/prop-scroll-body.log" 2>&1 || { echo "$name: FAIL (run prop-scroll-body)"; exit 1; }
run_browser --render --width=200 --height=200 --settle-ms=200 --output="$work/prop-scroll-toggle.ppm" "$work/prop-scroll-toggle.html" > "$work/prop-scroll-toggle.log" 2>&1 || { echo "$name: FAIL (render prop-scroll-toggle)"; exit 1; }
run_browser --dump=paint --width=400 --height=400 --settle-ms=200 "$work/scope-counters-fresh.html" > "$work/scope-counters-fresh.paint" 2> "$work/scope-counters-fresh.err" || { echo "$name: FAIL (dump scope-counters-fresh)"; exit 1; }
run_browser --dump=paint --width=400 --height=400 --settle-ms=200 "$work/scope-counters-toggle.html" > "$work/scope-counters-toggle.paint" 2> "$work/scope-counters-toggle.err" || { echo "$name: FAIL (dump scope-counters-toggle)"; exit 1; }
run_browser --run --width=400 --height=400 --settle-ms=200 "$work/syntax-and-flex.html" > "$work/syntax-and-flex.log" 2>&1 || { echo "$name: FAIL (run syntax-and-flex)"; exit 1; }

/usr/bin/python3 - "$work" <<'PY'
import os
import re
import sys

work = sys.argv[1]
failed = 0

def check(label, ok, detail=''):
	global failed
	if ok:
		print('PASS ' + label)
	else:
		print('FAIL ' + label + (': ' + detail if detail else ''))
		failed = 1

def ppm_bytes(name):
	with open(os.path.join(work, name), 'rb') as f:
		return f.read()

def ppm_pixel(name, x, y):
	data = ppm_bytes(name)
	m = re.match(rb'P6\s+(\d+)\s+(\d+)\s+255\s', data)
	assert m, name
	w = int(m.group(1))
	pix = data[m.end():]
	off = (y * w + x) * 3
	return (pix[off], pix[off + 1], pix[off + 2])

def cases(log_name):
	out = {}
	with open(os.path.join(work, log_name), 'r', encoding='utf-8', errors='replace') as f:
		text = f.read()
	for line in text.splitlines():
		i = line.find('CASE ')
		if i >= 0:
			parts = line[i:].strip().split()
			out[parts[1]] = ' '.join(parts[2:])
	mm = re.findall(r'mismatches=(\d+)', text)
	bad_mm = [v for v in mm if v != '0']
	return out, bad_mm

# Background propagation stopping and script toggle parity.
check('bg-body-contain-stop', ppm_pixel('prop-bg-stop.ppm', 150, 150) == (255, 255, 255) and ppm_pixel('prop-bg-stop.ppm', 50, 50) == (255, 0, 0))
check('bg-html-contain-stop', ppm_pixel('prop-bg-html-stop.ppm', 150, 150) == (255, 255, 255) and ppm_pixel('prop-bg-html-stop.ppm', 50, 50) == (255, 0, 0))
check('bg-normal-propagates', ppm_pixel('prop-bg-normal.ppm', 150, 150) == (0, 128, 0))
fresh_bg = ppm_bytes('prop-bg-toggle-fresh.ppm')
check('bg-toggle-contain-parity', ppm_bytes('prop-bg-toggle.ppm') == fresh_bg)
check('bg-toggle-ct-parity', ppm_bytes('prop-bg-ct-toggle.ppm') == fresh_bg)
check('bg-toggle-cv-parity', ppm_bytes('prop-bg-cv-toggle.ppm') == fresh_bg)

# Writing-mode and direction propagation stopping (both dirty and laid-out).
wm, wm_mm = cases('prop-wm-dir.log')
want_wm = {
	'dir-init-laid': 'ltr',
	'dir-none-dirty': 'rtl',
	'dir-none-laid': 'rtl',
	'dir-style-dirty': 'ltr',
	'dir-style-laid': 'ltr',
	'dir-html-dirty': 'ltr',
	'dir-html-laid': 'ltr',
	'wm-prop': 'vertical-rl',
	'wm-ct-stop': 'horizontal-tb',
	'wm-cv-stop': 'horizontal-tb',
}
check('wm-dir-propagation', wm == want_wm and not wm_mm, f'got={wm} mm={wm_mm}')

# Body self-scrolling, hit test, window.scrollTo, and fixed-position children.
sc, sc_mm = cases('prop-scroll-body.log')
want_sc = {
	'layout-init': 'top none 10',
	'layout-scrolled': '80 0 bot -70',
	'layout-win-scrolled': '80 100 -170',
	'style-fixed': '80 10',
	'style-win-fixed': '100 10',
}
check('body-self-scroll', sc == want_sc and not sc_mm, f'got={sc} mm={sc_mm}')

# Body scroll offset cleared visually when containment is toggled off and re-applied when toggled on.
tog, tog_mm = cases('prop-scroll-toggle.log')
want_tog = {
	'tog-1': '100 -100',
	'tog-2': '0 0',
	'tog-3': '100 -100',
	'tog-4': '0 0',
}
check('body-scroll-toggle-geom', tog == want_tog and not tog_mm, f'got={tog} mm={tog_mm}')
check('body-scroll-toggle-pixel', ppm_pixel('prop-scroll-toggle.ppm', 50, 50) == (0, 128, 0), f'got={ppm_pixel("prop-scroll-toggle.ppm", 50, 50)}')

# Counter, quote, and reversed <ol> scoping + script toggle paint parity.
with open(os.path.join(work, 'scope-counters-fresh.paint'), 'r', encoding='utf-8', errors='replace') as f:
	fresh_paint = f.read()
with open(os.path.join(work, 'scope-counters-toggle.paint'), 'r', encoding='utf-8', errors='replace') as f:
	toggle_paint = f.read()
with open(os.path.join(work, 'scope-counters-toggle.err'), 'r', encoding='utf-8', errors='replace') as f:
	toggle_err = f.read()
toggle_mm = [v for v in re.findall(r'mismatches=(\d+)', toggle_err) if v != '0']
texts = [m.group(1) for m in re.finditer(r'"([^"]*)"', fresh_paint)]
joined = '|'.join(texts)
check('counter-self-scoped', '11' in texts and '11.2' in texts and '1' in texts and '1.2' in texts, joined)
check('counter-nested-sibling-outer', '[4]|[8]|[11]' in joined, joined)
check('quote-scoping', 'A|1|Z|A|Z|Z|A|Z|A|Z' in joined, joined)
check('ol-reversed-scoping', '4:|A|4.|3:|B|3.|1:|X|1.|2:|Y|2.|2:|C|2.|1:|D|1.' in joined, joined)
check('counter-toggle-paint-parity', fresh_paint == toggle_paint and not toggle_mm, f'same={fresh_paint == toggle_paint} mm={toggle_mm}')

# Syntax, serialization, stylesheet rules, and flex memo verification.
syn, syn_mm = cases('syntax-and-flex.log')
check('syntax-and-flex', syn.get('syn-bad') == '0' and syn.get('flex-done') == 'ok' and not syn_mm, f'got={syn} mm={syn_mm}')

# Verify zero cache mismatches across all render logs too.
for log_name in ('prop-bg-stop.log', 'prop-bg-html-stop.log', 'prop-bg-normal.log',
                 'prop-bg-toggle-fresh.log', 'prop-bg-toggle.log', 'prop-bg-ct-toggle.log',
                 'prop-bg-cv-toggle.log'):
	_, mm = cases(log_name)
	if mm:
		check('cache-verify-' + log_name, False, f'mm={mm}')

print('DONE ' + ('PASS' if failed == 0 else 'FAIL'))
sys.exit(failed)
PY
status=$?
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
