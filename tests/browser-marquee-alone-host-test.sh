#!/bin/sh
# Checks that a marquee moves in a page where nothing else asks for frames: one
# in the document as it loads, one added later and one that is shown later.
# Last line: browser-marquee-alone-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-marquee-alone-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-marquee-alone}
name=browser-marquee-alone-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

head='<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 0; } span { display: inline-block; width: 60px; height: 40px; background: #c00; }</style>'
echo "$head<marquee><span></span></marquee>" > "$work/loaded.html"
echo "$head<body><script>setTimeout(() => { document.body.innerHTML = '<marquee><span></span></marquee>'; }, 100);</script>" > "$work/added.html"
echo "$head<marquee style='display:none'><span></span></marquee><script>setTimeout(() => { document.querySelector('marquee').style.display = ''; }, 100);</script>" > "$work/shown.html"

failed=0
for page in loaded added shown; do
	for mode in "" "--threads"; do
		for time in 500 1500; do
			timeout 60 "$browser" --run $mode --width=400 --height=100 --settle-ms=$time --output="$work/$time.ppm" "$work/$page.html" > "$work/out.txt" 2>&1
		done
		/usr/bin/python3 -I - "$work/500.ppm" "$work/1500.ppm" "$page $mode" <<'PY' || failed=1
import sys
places = []
for path in sys.argv[1:3]:
    with open(path, 'rb') as file:
        data = file.read().split(b'\n', 3)
    width = int(data[1].split()[0])
    row = data[3][20 * width * 3:21 * width * 3]
    places.append(next((x for x in range(width) if row[3 * x] > 150 and row[3 * x + 1] < 80), None))
# About 70 pixels to the left in a second.
if None in places or not 40 < places[0] - places[1] < 100:
    print('WRONG', sys.argv[3], places)
    sys.exit(1)
PY
	done
done
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
