#!/bin/sh
# Checks that nested list items preserve outer outside markers on the same
# baseline across 2+ and 3+ levels, intermediate blocks, list-style-position
# inside/outside combinations, differing font sizes/colors, and table/flex/
# block-image children, while keeping markers excluded from DOM text and
# selection (CSS Lists 3 section 3.1).
# Last line: browser-list-marker-nested-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-marker-nested-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-marker-nested}
name=browser-list-marker-nested-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>
body { margin: 8px; font: 16px/24px sans-serif; background: #fff; color: #000; }
ol, ul { margin: 0 0 8px 0; padding-left: 40px; }
.in { list-style-position: inside; }
.out { list-style-position: outside; }
.big { font-size: 24px; color: #ff0000; }
.small { font-size: 12px; color: #0000ff; }
table { border-collapse: collapse; }
td { border: 1px solid #999; padding: 2px 6px; }
.fl { display: flex; gap: 8px; }
</style>
<ol start="7" id="c1"><li><ol><li>q</ol><li>w</ol>
<ol start="7" id="c2"><li><ol start="3"><li><ol start="5"><li>deep</ol></ol><li>w</ol>
<ol start="7" id="c3"><li><div><ol><li>in-div</ol></div><li>w</ol>
<ol start="7" class="out" id="c4a"><li><ol class="out"><li>out-out</ol></ol>
<ol start="7" class="out" id="c4b"><li><ol class="in"><li>out-in</ol></ol>
<ol start="7" class="in" id="c4c"><li><ol class="out"><li>in-out</ol></ol>
<ol start="7" class="in" id="c4d"><li><ol class="in"><li>in-in</ol></ol>
<ol start="7" id="c5a"><li class="big"><ol><li class="small">big-outer-small-inner</ol></ol>
<ol start="7" id="c5b"><li class="small"><ol><li class="big">small-outer-big-inner</ol></ol>
<ol start="7" id="c6a"><li><table><tr><td>tbl</td></tr></table></ol>
<ol start="7" id="c6b"><li><div class="fl"><span>f1</span><span>f2</span></div></ol>
<ol start="7" id="c6c"><li><img width="30" height="20" style="display:block;background:#008000"></ol>
<script>
var sel = window.getSelection();
var r = document.createRange();
r.selectNodeContents(document.getElementById('c1'));
sel.removeAllRanges();
sel.addRange(r);
var s = sel.toString().replace(/\s+/g, '');
console.log('SEL=' + s);
</script>
HTML

timeout 60 "$browser" --dump=paint --width=400 --height=650 "$work/test.html" > "$work/paint.txt" 2>&1 || {
	echo "$name: FAIL (dump)"
	exit 1
}
timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=650 "$work/test.html" > "$work/run.txt" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}

/usr/bin/python3 - "$work/paint.txt" "$work/run.txt" <<'PY'
import re
import sys

texts = []
rects = []
with open(sys.argv[1], 'r', encoding='utf-8', errors='replace') as f:
	for line in f:
		m = re.match(r'^text ([-\d.]+) ([-\d.]+) (\d+)px face \d+ bold \d+ (#[0-9a-fA-F]{8}) "(.*)"$', line.strip())
		if m:
			texts.append({
				'x': float(m.group(1)),
				'y': float(m.group(2)),
				'size': int(m.group(3)),
				'color': m.group(4).lower(),
				'text': m.group(5),
			})
		rm = re.match(r'^rect ([-\d.]+) ([-\d.]+) ([-\d.]+) ([-\d.]+) (#[0-9a-fA-F]{8})$', line.strip())
		if rm:
			rects.append({
				'x': float(rm.group(1)),
				'y': float(rm.group(2)),
				'w': float(rm.group(3)),
				'h': float(rm.group(4)),
				'color': rm.group(5).lower(),
			})

with open(sys.argv[2], 'r', encoding='utf-8', errors='replace') as f:
	run_out = f.read()

failed = 0
def check(label, ok, detail=''):
	global failed
	if ok:
		print('PASS ' + label)
	else:
		print('FAIL ' + label + (': ' + detail if detail else ''))
		failed = 1

def by_text(s):
	return [t for t in texts if t['text'] == s]

def at_y(y, s):
	return [t for t in texts if t['text'] == s and abs(t['y'] - y) < 0.5]

# 1. basic: 7. and 1. on same baseline as q
qs = by_text('q')
if qs:
	qy = qs[0]['y']
	m7 = at_y(qy, '7.')
	m1 = at_y(qy, '1.')
	check('basic-nested', len(m7) == 1 and len(m1) == 1 and m7[0]['x'] < m1[0]['x'] < qs[0]['x'],
		f'm7={m7} m1={m1} q={qs[0]}')
else:
	check('basic-nested', False, 'no q')

# 2. 3 levels: 7., 3., 5. on same baseline as deep
ds = by_text('deep')
if ds:
	dy = ds[0]['y']
	m7 = at_y(dy, '7.')
	m3 = at_y(dy, '3.')
	m5 = at_y(dy, '5.')
	check('three-levels', len(m7) == 1 and len(m3) == 1 and len(m5) == 1 and
		m7[0]['x'] < m3[0]['x'] < m5[0]['x'] < ds[0]['x'],
		f'm7={m7} m3={m3} m5={m5}')
else:
	check('three-levels', False, 'no deep')

# 3. li > div > ol
divs = by_text('div')
if divs:
	dy = divs[0]['y']
	m7 = at_y(dy, '7.')
	m1 = at_y(dy, '1.')
	check('li-div-ol', len(m7) == 1 and len(m1) == 1 and m7[0]['x'] < m1[0]['x'],
		f'm7={m7} m1={m1}')
else:
	check('li-div-ol', False, 'no div')

# 4. inside/outside combos
oo = by_text('out')
if len(oo) >= 2:
	# c4a: out-out -> first 'out'
	y4a = oo[0]['y']
	check('combo-out-out', len(at_y(y4a, '7.')) == 1 and len(at_y(y4a, '1.')) == 1)
	# c4c: in-out -> second 'out', outer 7. is on line above
	y4c = oo[1]['y']
	above7 = [t for t in texts if t['text'] == '7.' and 10 < (y4c - t['y']) < 35]
	check('combo-in-out', len(above7) == 1 and len(at_y(y4c, '1.')) == 1, f'above7={above7}')
else:
	check('combo-out-out', False, 'missing out')
	check('combo-in-out', False, 'missing out')

ins = by_text('in')
if len(ins) >= 2:
	# c4b: out-in -> 7. and 1. on same line
	y4b = ins[0]['y']
	m7 = at_y(y4b, '7.')
	m1 = at_y(y4b, '1.')
	check('combo-out-in', len(m7) == 1 and len(m1) == 1 and m7[0]['x'] < m1[0]['x'], f'm7={m7} m1={m1}')
	# c4d: in-in -> 7. on line above
	y4d = ins[1]['y']
	above7 = [t for t in texts if t['text'] == '7.' and 10 < (y4d - t['y']) < 35]
	check('combo-in-in', len(above7) == 1 and len(at_y(y4d, '1.')) == 1, f'above7={above7}')
else:
	check('combo-out-in', False, 'missing in')
	check('combo-in-in', False, 'missing in')

# 5. differing font sizes & colors
inners = by_text('inner')
if len(inners) >= 2:
	y5a = inners[0]['y']
	m7a = at_y(y5a, '7.')
	m1a = at_y(y5a, '1.')
	check('diff-size-big-outer', len(m7a) == 1 and len(m1a) == 1 and
		m7a[0]['size'] == 24 and m7a[0]['color'] == '#ffff0000' and
		m1a[0]['size'] == 12 and m1a[0]['color'] == '#ff0000ff',
		f'm7={m7a} m1={m1a}')
	y5b = inners[1]['y']
	m7b = at_y(y5b, '7.')
	m1b = at_y(y5b, '1.')
	check('diff-size-small-outer', len(m7b) == 1 and len(m1b) == 1 and
		m7b[0]['size'] == 12 and m7b[0]['color'] == '#ff0000ff' and
		m1b[0]['size'] == 24 and m1b[0]['color'] == '#ffff0000',
		f'm7={m7b} m1={m1b}')
else:
	check('diff-size-big-outer', False, 'missing inner')
	check('diff-size-small-outer', False, 'missing inner')

# 6. table / flex / block img
tbls = by_text('tbl')
if tbls:
	m7 = at_y(tbls[0]['y'], '7.')
	check('child-table', len(m7) == 1 and m7[0]['x'] < 48.0, f'm7={m7}')
else:
	check('child-table', False, 'no tbl')

f1s = by_text('f1')
if f1s:
	m7 = at_y(f1s[0]['y'], '7.')
	check('child-flex', len(m7) == 1 and m7[0]['x'] < f1s[0]['x'], f'm7={m7}')
else:
	check('child-flex', False, 'no f1')

greens = [r for r in rects if r['color'] == '#ff008000']
if greens:
	gy = greens[0]['y'] + greens[0]['h']
	m7 = at_y(gy, '7.')
	check('child-block-img', len(m7) == 1 and m7[0]['x'] < greens[0]['x'], f'm7={m7} green={greens[0]}')
else:
	check('child-block-img', False, 'no green img')

# 7. selection excludes marker text
check('selection-excludes-markers', 'SEL=qw' in run_out, run_out.strip())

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
