#!/bin/sh
# Verifies that an HTML <optgroup> element outside a <select> lays out and
# paints its label row before its child options (HTML Standard Rendering
# section), including empty/missing label attributes and dynamic label changes.
# Last line: browser-optgroup-standalone-label-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-optgroup-standalone-label-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-optgroup-standalone-label-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-optgroup-standalone-label.XXXXXX") || exit 1
fi

cat > "$work/layout.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}</style>
<optgroup id="g1" label="Group Label"><option id="o1">Item 1</option></optgroup>
<optgroup id="g2" label=""><option id="o2">Item 2</option></optgroup>
<optgroup id="g3"><option id="o3">Item 3</option></optgroup>
<script>
var r1 = g1.getBoundingClientRect(), ro1 = o1.getBoundingClientRect();
var r2 = g2.getBoundingClientRect(), ro2 = o2.getBoundingClientRect();
var r3 = g3.getBoundingClientRect(), ro3 = o3.getBoundingClientRect();
var ok = (Math.round(r1.height) >= 38 && Math.round(ro1.y) >= 18 &&
          Math.round(r2.height) >= 38 && Math.round(ro2.y - r2.y) >= 18 &&
          Math.round(r3.height) >= 38 && Math.round(ro3.y - r3.y) >= 18);
console.log((ok ? 'PASS' : 'FAIL') + ' layout g1=' + Math.round(r1.height) + ' o1y=' + Math.round(ro1.y) +
            ' g2=' + Math.round(r2.height) + ' o2dy=' + Math.round(ro2.y - r2.y) +
            ' g3=' + Math.round(r3.height) + ' o3dy=' + Math.round(ro3.y - r3.y));
</script>
HTML

cat > "$work/render.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff;color:#000}</style>
<optgroup id="g" label="MMMMMM"><option id="o">Item</option></optgroup>
HTML

cat > "$work/dyn.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff;color:#000}</style>
<optgroup id="g"><option id="o">Item</option></optgroup>
<script>setTimeout(function () { g.setAttribute('label', 'MMMMMM'); }, 200);</script>
HTML

failed=0

timeout 60 "$browser" --run --width=400 --height=200 --settle-ms=300 "$work/layout.html" > "$work/layout.out" 2>&1
line=$(grep -E '^(PASS|FAIL) ' "$work/layout.out" | head -n 1)
if [ -z "$line" ]; then
	echo "FAIL layout: no output"
	failed=1
else
	echo "$line"
	case "$line" in
		PASS\ *) ;;
		*) failed=1 ;;
	esac
fi

for case_name in render dyn; do
	settle=300
	[ "$case_name" = "dyn" ] && settle=600
	timeout 60 "$browser" --render --output="$work/$case_name.ppm" --width=200 --height=60 --settle-ms="$settle" "$work/$case_name.html" > "$work/$case_name.out" 2>&1 || {
		echo "FAIL $case_name (render)"
		failed=1
		continue
	}
	/usr/bin/python3 - "$work/$case_name.ppm" "$case_name" <<'PY' || failed=1
import sys
with open(sys.argv[1], 'rb') as f:
	f.readline()
	l = f.readline()
	while l.startswith(b'#'): l = f.readline()
	w, h = map(int, l.split())
	f.readline()
	pix = f.read()

# Top band y in [0..19) is the optgroup label row; y in [20..40) is the option row.
ink_label = 0
ink_option = 0
for y in range(0, 19):
	for x in range(0, 120):
		r, g, b = pix[(y * w + x) * 3:(y * w + x) * 3 + 3]
		if r < 180 or g < 180 or b < 180:
			ink_label += 1
for y in range(20, 40):
	for x in range(0, 120):
		r, g, b = pix[(y * w + x) * 3:(y * w + x) * 3 + 3]
		if r < 180 or g < 180 or b < 180:
			ink_option += 1
ok = ink_label >= 40 and ink_option >= 20
print(('PASS ' if ok else 'FAIL ') + sys.argv[2] + f' ink_label={ink_label} ink_option={ink_option}')
sys.exit(0 if ok else 1)
PY
done

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
