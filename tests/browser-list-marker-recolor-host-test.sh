#!/bin/sh
# Checks via --render pixel inspection that a marker follows its list item (and
# its ::marker) when only a color changes after the first layout, and that it
# does not follow the block whose first line carries it (CSS Lists 3 section
# 3.1).  Each change has a page of its own: one that asks for a new layout
# would hide what the others miss.
# Last line: browser-list-marker-recolor-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-list-marker-recolor-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-list-marker-recolor}
name=browser-list-marker-recolor-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

# label, the script that changes the page, the marker's color, the text's color
check() {
	cat > "$work/$1.html" <<HTML
<!doctype html>
<style>
body { margin: 0; font: 20px/30px monospace; padding-left: 50px; }
ul { margin: 0; padding: 0; color: red; }
p { color: lime; margin: 0; }
.on::marker { color: blue; }
</style>
<ul id=u><li id=l $5><p id=t>a</p></ul>
<script>setTimeout(function () { $2 }, 600);</script>
HTML
	timeout 60 "$browser" --render --output="$work/$1.ppm" --width=200 --height=60 --settle-ms=1500 "$work/$1.html" > "$work/$1.out" 2>&1 || {
		echo "FAIL $1 (render)"
		failed=1
		return
	}
	/usr/bin/python3 - "$work/$1.ppm" "$1" "$3" "$4" <<'PY' || failed=1
import sys

with open(sys.argv[1], 'rb') as f:
	f.readline()
	line = f.readline()
	while line.startswith(b'#'):
		line = f.readline()
	w, h = map(int, line.split())
	f.readline()
	pix = f.read()

names = {(1, 0, 0): 'red', (0, 1, 0): 'lime', (0, 0, 1): 'blue', (1, 0, 1): 'magenta'}

def colors(x0, x1):
	found = set()
	for y in range(30):
		for x in range(x0, x1):
			p = pix[(y * w + x) * 3:(y * w + x) * 3 + 3]
			if max(p) - min(p) > 200:
				found.add(names.get(tuple(int(v > 127) for v in p), 'other'))
	return ' '.join(sorted(found))

got = (colors(0, 50), colors(50, 100))
want = (sys.argv[3], sys.argv[4])
print(('PASS ' if got == want else 'FAIL ') + sys.argv[2] + (': ' + repr(got) if got != want else ''))
sys.exit(got != want)
PY
}

check item "l.style.color = 'magenta'" magenta lime ""
check list "u.style.color = 'magenta'" magenta lime ""
check block "t.style.color = 'magenta'" red magenta ""
check item-with-marker-rule "l.style.color = 'magenta'" blue lime "class=on"
check marker-rule-comes "l.className = 'on'" blue lime ""
check marker-rule-goes "l.className = ''" red lime "class=on"

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
