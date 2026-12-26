#!/bin/sh
# Checks that a list item with an outside marker and no laid-out lines takes at
# least one line height so consecutive markers do not overlap, while preserving
# list-style: none, explicit height, min-height, line-height, and overflow:
# hidden behavior (CSS Lists 3 section 3.1).
# Last line: browser-list-marker-empty-li-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-marker-empty-li-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-marker-empty-li}
name=browser-list-marker-empty-li-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>
body { margin: 8px; font: 16px/24px sans-serif; background: #fff; color: #000; }
ol { margin: 0; padding-left: 40px; }
</style>
<ol start="7">
  <li id="e_empty"></li>
  <li id="e_p"><p style="margin:0"></p></li>
  <li id="e_hr"><hr style="margin:0"></li>
  <li id="e_div10"><div style="height:10px"></div></li>
  <li id="e_div40"><div style="height:40px"></div></li>
  <li id="e_float"><div style="float:left;width:20px;height:30px"></div></li>
  <li id="e_img10"><img width="30" height="10" style="display:block"></li>
  <li id="e_img30"><img width="30" height="30" style="display:block"></li>
  <li id="e_none" style="list-style:none"></li>
  <li id="e_none_p" style="list-style:none"><p style="margin:0"></p></li>
  <li id="e_lh40" style="line-height:40px"></li>
  <li id="e_h10" style="height:10px"></li>
  <li id="e_minh40" style="min-height:40px"></li>
  <li id="e_ovh" style="overflow:hidden"></li>
  <li id="e_after">after</li>
</ol>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + got + ' want ' + want);
		failed = 1;
	}
}
function geom(id) {
	var r = document.getElementById(id).getBoundingClientRect();
	return Math.round(r.top) + ',' + Math.round(r.height);
}
check('empty', geom('e_empty'), '8,24');
check('empty-p', geom('e_p'), '32,24');
check('hr', geom('e_hr'), '56,24');
check('div-10', geom('e_div10'), '80,24');
check('div-40', geom('e_div40'), '104,40');
check('float-only', geom('e_float'), '144,24');
check('img-10', geom('e_img10'), '168,24');
check('img-30', geom('e_img30'), '192,30');
check('none-empty', geom('e_none'), '222,0');
check('none-empty-p', geom('e_none_p'), '222,0');
check('line-height-40', geom('e_lh40'), '222,40');
check('explicit-height-10', geom('e_h10'), '262,10');
check('min-height-40', geom('e_minh40'), '272,40');
check('overflow-hidden', geom('e_ovh'), '312,24');
check('after', geom('e_after'), '336,24');
console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=600 "$work/test.html" > "$work/run.txt" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
timeout 60 "$browser" --dump=paint --width=400 --height=600 "$work/test.html" > "$work/paint.txt" 2>&1 || {
	echo "$name: FAIL (dump)"
	exit 1
}

grep -E '^(PASS|FAIL|DONE) ' "$work/run.txt"
/usr/bin/python3 - "$work/paint.txt" <<'PY'
import re
import sys

ys = {}
with open(sys.argv[1], 'r', encoding='utf-8', errors='replace') as f:
	for line in f:
		m = re.match(r'^text ([-\d.]+) ([-\d.]+) \d+px face \d+ bold \d+ #[0-9a-fA-F]{8} "(.*)"$', line.strip())
		if m and m.group(3).endswith('.'):
			ys[m.group(3)] = float(m.group(2))

ok = True
for a, b in [('7.', '8.'), ('8.', '9.'), ('9.', '10.'), ('10.', '11.'), ('11.', '12.'), ('12.', '13.'), ('13.', '14.'), ('14.', '17.')]:
	if a not in ys or b not in ys or ys[b] - ys[a] < 15.0:
		print(f'FAIL marker-spacing {a}->{b}: ys={ys}')
		ok = False
if ok:
	print('PASS marker-no-overlap')
sys.exit(0 if ok else 1)
PY
py_rc=$?
if [ "$py_rc" -eq 0 ] && grep -q '^DONE PASS$' "$work/run.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
