#!/bin/sh
# Checks where a drop-down's arrow and label are: the arrow by the frame's side
# whatever the padding, at the left when right to left, the label by text-align.
# Last line: browser-select-arrow-side-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-select-arrow-side-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-select-arrow-side}
name=browser-select-arrow-side-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 -I - "$work" "$browser" <<'PY'
import subprocess
import sys

work, browser = sys.argv[1:3]

# The style of a select 200 by 40 pixels, and the middles of its arrow (across, down) and of its label (across; None is not looked at).
cases = [
    ('', 191, 20, None),
    ('padding: 6px 30px 6px 8px', 191, 20, None),
    ('padding: 0 20px; border-width: 5px', 187, 20, None),
    ('padding: 20px 0 0', 191, 20, None),
    ('direction: rtl', 9, 20, None),
    ('direction: rtl; padding: 6px 30px 6px 8px', 9, 20, None),
    ('text-align: center', 191, 20, 94),
    ('text-align: center; padding-right: 60px', 191, 20, 64),
    ('direction: rtl; text-align: center', 9, 20, 106),
]
page = '<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 0; } select { font: 14px sans-serif; box-sizing: border-box; width: 200px; height: 40px; position: absolute; left: 0; margin: 0; padding: 0; border: 1px solid #ccc; color: #000; background: #fff; }</style>'
for index, case in enumerate(cases):
    page += '<select style="top: %dpx; %s"><option>HHH</select>' % (index * 50, case[0])
with open(work + '/page.html', 'w', encoding='utf-8') as file:
    file.write(page)
subprocess.run([browser, '--run', '--width=300', '--height=500', '--settle-ms=300', '--output=' + work + '/page.ppm', work + '/page.html'],
               timeout=60, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
with open(work + '/page.ppm', 'rb') as file:
    data = file.read().split(b'\n', 3)
width = int(data[1].split()[0])


def dark(left, right, top):
    """The dark pixels of the select at top between two columns."""
    return [(x, y) for y in range(40) for x in range(left, right) if data[3][3 * ((top + y) * width + x)] < 120]


wrong = 0
for index, (style, across, down, label) in enumerate(cases):
    arrow = dark(max(across - 7, 0), across + 7, index * 50)
    got = None
    if arrow:
        xs = [x for x, _ in arrow]
        ys = [y for _, y in arrow]
        got = ((min(xs) + max(xs) + 1) / 2, (min(ys) + max(ys) + 1) / 2)
    if got is None or abs(got[0] - across) > 1.5 or abs(got[1] - down) > 1.5:
        print('WRONG arrow', style, got, (across, down))
        wrong = 1
    text = [x for x, _ in dark(0, 200, index * 50) if abs(x - across) > 8]
    if label is not None and (not text or abs((min(text) + max(text) + 1) / 2 - label) > 1.5):
        print('WRONG label', style, text and (min(text), max(text)), label)
        wrong = 1
sys.exit(wrong)
PY
if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
