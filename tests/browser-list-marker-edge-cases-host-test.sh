#!/bin/sh
# Checks list marker edge cases: RTL negative decimal order (.7-), unshifted
# marker baseline when the first child has position: relative; top, and outside
# marker placement for block buttons, controls and replaced elements (CSS Lists
# 3 section 3.1).
# Last line: browser-list-marker-edge-cases-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-marker-edge-cases-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-marker-edge-cases}
name=browser-list-marker-edge-cases-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>
body { margin: 8px; font: 16px/24px sans-serif; background: #fff; color: #000; width: 300px; }
ol { margin: 0 0 8px 0; padding: 0 40px; }
</style>
<ol start="-7" dir="rtl"><li>neg-rtl</li></ol>
<ol start="7"><li><div style="position:relative;top:15px">rel-div</div></li></ol>
<ol start="7"><li><button style="display:block">btn</button></li></ol>
<ol start="7"><li><input style="display:block" value="inp"></li></ol>
HTML

timeout 60 "$browser" --dump=paint --width=350 --height=250 "$work/test.html" > "$work/paint.txt" 2>&1 || {
	echo "$name: FAIL (dump)"
	exit 1
}

/usr/bin/python3 - "$work/paint.txt" <<'PY'
import re
import sys

texts = []
with open(sys.argv[1], 'r', encoding='utf-8', errors='replace') as f:
	for line in f:
		m = re.match(r'^text ([-\d.]+) ([-\d.]+) \d+px face \d+ bold \d+ #[0-9a-fA-F]{8} "(.*)"$', line.strip())
		if m:
			texts.append({'x': float(m.group(1)), 'y': float(m.group(2)), 'text': m.group(3)})

failed = 0
def check(label, ok, detail=''):
	global failed
	if ok:
		print('PASS ' + label)
	else:
		print('FAIL ' + label + (': ' + detail if detail else ''))
		failed = 1

# 1. RTL negative decimal: .7- on the right of neg-rtl
rtl_neg = [t for t in texts if t['text'] == '.7-']
rtl_txt = [t for t in texts if t['text'] == 'rtl']
check('rtl-negative-order', len(rtl_neg) == 1 and len(rtl_txt) == 1 and rtl_neg[0]['x'] > rtl_txt[0]['x'],
	f'neg={rtl_neg} txt={rtl_txt}')

# 2. position: relative; top: 15px on first child: marker stays 15px above rel-div
rel_txt = [t for t in texts if t['text'] == 'rel-']
m7s = [t for t in texts if t['text'] == '7.']
if rel_txt and m7s:
	ry = rel_txt[0]['y']
	unshifted = [t for t in m7s if abs((ry - t['y']) - 15.0) < 1.0 and t['x'] < 48.0]
	check('relative-child-marker-unshifted', len(unshifted) == 1, f'rel_y={ry} m7s={m7s}')
else:
	check('relative-child-marker-unshifted', False, f'rel={rel_txt} m7s={m7s}')

# 3. block button: marker outside li (< 48px) and aligned with btn baseline
btn_txt = [t for t in texts if t['text'] == 'btn']
if btn_txt:
	by = btn_txt[0]['y']
	bm = [t for t in m7s if abs(t['y'] - by) < 1.0 and t['x'] < 48.0]
	check('block-button-marker-outside', len(bm) == 1, f'btn={btn_txt} m7s={m7s}')
else:
	check('block-button-marker-outside', False, 'no btn')

# 4. block input control: marker outside li (< 48px)
inp_txt = [t for t in texts if t['text'] == 'inp']
if inp_txt:
	iy = inp_txt[0]['y']
	im = [t for t in m7s if abs(t['y'] - iy) < 5.0 and t['x'] < 48.0]
	check('block-input-marker-outside', len(im) == 1, f'inp={inp_txt} m7s={m7s}')
else:
	check('block-input-marker-outside', False, 'no inp')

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
