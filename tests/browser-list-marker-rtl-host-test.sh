#!/bin/sh
# Checks that right-to-left list markers are placed on the right side of the
# list item (both outside and inside), follow the list item's direction, stay
# at the right outside edge under text-align: left and unicode-bidi, display
# decimal periods to the left of digits, work when nested, and leave vertical
# writing modes unchanged (CSS Lists 3 section 3.1).
# Last line: browser-list-marker-rtl-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-marker-rtl-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-marker-rtl}
name=browser-list-marker-rtl-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>
body { margin: 8px; font: 16px/24px sans-serif; background: #fff; color: #000; width: 300px; }
ul, ol { margin: 0 0 8px 0; padding: 0 40px; border: 1px solid #ddd; }
.rtl { direction: rtl; }
.in { list-style-position: inside; }
.tl { text-align: left; }
.bo { unicode-bidi: bidi-override; }
.iso { unicode-bidi: isolate; }
.vrl { writing-mode: vertical-rl; height: 100px; padding: 30px 0; }
.vlr { writing-mode: vertical-lr; height: 100px; padding: 30px 0; }
</style>
<ul dir="rtl" style="padding-right:40px"><li>rtl</ul>
<ul><li class="rtl">li-only-rtl</ul>
<ul class="rtl"><li style="direction:ltr">ul-rtl-li-ltr</ul>
<ul class="rtl"><li class="bo">bo-text</ul>
<ul class="rtl"><li class="iso">iso-text</ul>
<ul class="rtl"><li class="tl">rtl-align-left</ul>
<ul class="rtl in"><li>rtl-inside-ul</ul>
<ol class="rtl in"><li>rtl-inside-ol</ol>
<ol dir="rtl"><li>rtl-num-1<li>rtl-num-2</ol>
<ol start="7" dir="rtl"><li><ol><li>nested-rtl</ol></ol>
<ol class="vrl"><li>vrl-1<li>vrl-2</ol>
<ol class="vlr"><li>vlr-1<li>vlr-2</ol>
HTML

timeout 60 "$browser" --dump=paint --width=400 --height=760 "$work/test.html" > "$work/paint.txt" 2>&1 || {
	echo "$name: FAIL (dump)"
	exit 1
}

/usr/bin/python3 - "$work/paint.txt" <<'PY'
import re
import sys

texts = []
discs = []
with open(sys.argv[1], 'r', encoding='utf-8', errors='replace') as f:
	for line in f:
		m = re.match(r'^text ([-\d.]+) ([-\d.]+) (\d+)px face \d+ bold \d+ #[0-9a-fA-F]{8} "(.*)"$', line.strip())
		if m:
			texts.append({'x': float(m.group(1)), 'y': float(m.group(2)), 'text': m.group(4)})

		# A disc is a small black round rectangle, which stands above the
		# baseline of its line.
		m = re.match(r'^rect ([-\d.]+) ([-\d.]+) ([\d.]+) ([\d.]+) #ff000000', line.strip())
		if m:
			discs.append({'x': float(m.group(1)), 'y': float(m.group(2)) + float(m.group(4)), 'text': '•'})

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
	if s == '•':
		return [d for d in discs if -10.0 < d['y'] - y < 0.5]
	return [t for t in texts if t['text'] == s and abs(t['y'] - y) < 0.5]

# Content box of ul/ol is x in [49, 267], right outside marker sits at x > 267.
# 1. basic ul dir=rtl
t = by_text('rtl')[0]
m = at_y(t['y'], '•')
check('basic-ul-dir-rtl', len(m) == 1 and m[0]['x'] > t['x'] and m[0]['x'] > 267.0, f'm={m} t={t}')

# 2. li only rtl
t = by_text('only')[0]
m = at_y(t['y'], '•')
check('li-only-rtl', len(m) == 1 and m[0]['x'] > 267.0, f'm={m}')

# 3. ul rtl + li ltr -> left outside
t = by_text('ltr')[0]
m = at_y(t['y'], '•')
check('ul-rtl-li-ltr', len(m) == 1 and m[0]['x'] < 49.0, f'm={m}')

# 4. unicode-bidi bidi-override & isolate
t = by_text('bo')[0]
m = at_y(t['y'], '•')
check('unicode-bidi-override', len(m) == 1 and m[0]['x'] > 267.0, f'm={m}')

t = by_text('iso')[0]
m = at_y(t['y'], '•')
check('unicode-bidi-isolate', len(m) == 1 and m[0]['x'] > 267.0, f'm={m}')

# 5. rtl + text-align: left -> text on left, marker stays on right outside
t = by_text('align')[0]
m = at_y(t['y'], '•')
check('rtl-text-align-left', len(m) == 1 and t['x'] < 120.0 and m[0]['x'] > 267.0, f'm={m} t={t}')

# 6. inside ul & ol -> marker inside content box (< 267), to the right of text
t = by_text('ul')[0]
m = at_y(t['y'], '•')
check('rtl-inside-ul', len(m) == 1 and t['x'] < m[0]['x'] < 267.0, f'm={m} t={t}')

t = by_text('ol')[0]
m = at_y(t['y'], '.1')
check('rtl-inside-ol', len(m) == 1 and t['x'] < m[0]['x'] < 267.0, f'm={m} t={t}')

# 7. numeric ol dir=rtl -> .1 and .2 on right outside
nums = by_text('num')
if len(nums) >= 2:
	m1 = at_y(nums[0]['y'], '.1')
	m2 = at_y(nums[1]['y'], '.2')
	check('rtl-numeric-dot', len(m1) == 1 and m1[0]['x'] > 267.0 and len(m2) == 1 and m2[0]['x'] > 267.0, f'm1={m1} m2={m2}')
else:
	check('rtl-numeric-dot', False, 'missing num')

# 8. nested rtl -> outer .7 further right than inner .1
t = by_text('nested')[0]
m7 = at_y(t['y'], '.7')
m1 = at_y(t['y'], '.1')
check('nested-rtl', len(m7) == 1 and len(m1) == 1 and t['x'] < m1[0]['x'] < m7[0]['x'], f'm7={m7} m1={m1}')

# 9. vertical-rl and vertical-lr unchanged: 1. above vrl-1 and vlr-1
vrl = by_text('vrl-')[0]
m_vrl = [x for x in texts if x['text'] == '1.' and abs(x['x'] - vrl['x']) < 0.5 and x['y'] < vrl['y']]
check('vertical-rl-unchanged', len(m_vrl) == 1, f'm_vrl={m_vrl} vrl={vrl}')

vlr = by_text('vlr-')[0]
m_vlr = [x for x in texts if x['text'] == '1.' and abs(x['x'] - vlr['x']) < 0.5 and x['y'] < vlr['y']]
check('vertical-lr-unchanged', len(m_vlr) == 1, f'm_vlr={m_vlr} vlr={vlr}')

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
