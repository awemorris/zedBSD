#!/bin/sh
# Checks that the fields of a date input stand next to each other: its date is
# drawn about as wide as the same characters in a text field, whatever room the
# widest text of each field takes.
# Last line: browser-date-field-pack-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-date-field-pack-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-date-field-pack}
name=browser-date-field-pack-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body { margin: 0; background: white } input { display: block; box-sizing: border-box; width: 600px; height: 100px; border: 0; padding: 0; margin: 0; font: 40px sans-serif; color: black; background: white } ::-webkit-calendar-picker-indicator { display: none }</style>
<input type="date" value="2026-12-30">
<input type="text" value="12/30/2026">
HTML

# The width of the ink of each row.
timeout 30 "$browser" --run --settle-ms=300 --width=600 --height=300 --output="$work/out.ppm" "file://$work/page.html" > "$work/log" 2>&1
${PYTHON:-/usr/bin/python3} -I - "$work/out.ppm" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
_, size, _, pixels = data.split(b"\n", 3)
width, height = map(int, size.split())
inks = []
for top in (0, 100):
    columns = [x for x in range(width) if any(pixels[(y * width + x) * 3 + 1] < 128 for y in range(top + 5, top + 95))]
    inks.append(columns[-1] - columns[0] + 1 if columns else 0)
print("ink", *inks)
sys.exit(0 if inks[1] > 100 and 0 <= inks[0] - inks[1] <= 12 else 1)
PY
if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
