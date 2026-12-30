#!/bin/sh
# Checks what a table that clips its overflow (or is paint-contained) leaves
# of its content: the padding box of a plain table, and the border box of the
# whole for one with captions or with collapsed borders (as Chromium does).
# Last line: browser-table-clip-caption-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-clip-caption-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-table-clip-caption}
name=browser-table-clip-caption-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!doctype html>
<meta charset="utf-8">
<style>
body { margin: 0; background: #fff; }
table { position: absolute; top: 60px; width: 100px; border: 10px solid #ccc; border-spacing: 0; }
td, caption { position: relative; padding: 0; }
td { height: 40px; }
caption { height: 20px; }
i { position: absolute; left: -50px; top: -50px; width: 400px; height: 400px; background: #f00; }
</style>
<table style="left: 0; overflow: hidden"><tr><td><i></i></table>
<table style="left: 120px; overflow: hidden"><caption></caption><tr><td><i></i></table>
<table style="left: 240px; contain: paint"><caption></caption><tr><td><i></i></table>
<table style="left: 360px; overflow: clip"><caption style="caption-side: bottom"></caption><tr><td><i></i></table>
<table style="left: 480px; overflow: hidden; border-collapse: collapse"><tr><td><i></i></table>
HTML

timeout 60 "$browser" --render --output="$work/page.ppm" --width=600 --height=240 "$work/test.html" > "$work/run.txt" 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

# The rectangle of red in each 120-pixel column.
if /usr/bin/python3 -I - "$work/page.ppm" <<'PY'
import sys

WIDTH, HEIGHT = 600, 240
data = open(sys.argv[1], 'rb').read()[-WIDTH * HEIGHT * 3:]
failed = 0
for column, (label, want) in enumerate((
	('plain', (10, 70, 90, 110)),
	('caption hidden', (0, 60, 100, 140)),
	('caption contained', (0, 60, 100, 140)),
	('caption below', (0, 60, 100, 140)),
	('collapsed', (0, 60, 100, None)))):
	found = [(x, y) for y in range(HEIGHT) for x in range(120)
		if data[(y * WIDTH + column * 120 + x) * 3:][:3] == b'\xff\x00\x00']
	xs = [x for x, _ in found]
	ys = [y for _, y in found]
	got = (min(xs), min(ys), max(xs) + 1, max(ys) + 1) if found else (0, 0, 0, 0)
	if want[3] is None:
		want = want[:3] + (got[3],)
	if got != want:
		print('FAIL', label, got, want)
		failed = 1
sys.exit(failed)
PY
then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
