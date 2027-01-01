#!/bin/sh
# Checks that a box shadow without blur around rounded corners is smooth:
# each pixel its curves cross takes the color by the share they cover, outside
# the box and up to it, in the CPU renderer and, where Mesa's software Vulkan
# (lavapipe) is, in the GPU renderer alike.
# Last line: browser-rounded-shadow-smooth-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-rounded-shadow-smooth-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-rounded-shadow-smooth}
name=browser-rounded-shadow-smooth-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/home" || exit 1

/usr/bin/python3 -I - "$work" "$browser" "$root/userland/desktop/fonts" <<'PY'
import os
import subprocess
import sys

work, browser, fonts = sys.argv[1:4]
WHITE = (255, 255, 255)

# The box (width, height), its radius, the shadow's offset (x, y) and spread, its color with its alpha, and the box's background color.
CASES = [
    (80, 50, 16, 0, 0, 1, (0, 0, 0), 1.0, None), (80, 50, 16, 0, 0, 4, (0, 102, 204), 1.0, None),
    (80, 50, 16, 6, 6, 0, (0, 0, 0), 1.0, None), (50, 50, 25, 0, 0, 3, (200, 0, 0), 1.0, None),
    (80, 50, 16, 0, 0, 3, (0, 0, 0), 1.0, (230, 230, 230)), (80, 50, 12, 4, 4, 2, (0, 0, 0), 0.5, (0, 200, 0)),
    (80, 50, 20, 5, 0, -2, (0, 0, 0), 1.0, None), (50, 50, 25, 0, 6, 0, (0, 0, 200), 1.0, (255, 255, 0)),
]
CELL = 120
MARGIN = 20


def share(x, y, left, top, right, bottom, radius):
    """The share of a pixel a rounded rectangle covers, by 8 by 8 points."""
    hits = 0
    for j in range(8):
        for i in range(8):
            px = x + (i + 0.5) / 8
            py = y + (j + 0.5) / 8
            if not (left <= px < right and top <= py < bottom):
                continue
            dx = max(left + radius - px, px - (right - radius), 0)
            dy = max(top + radius - py, py - (bottom - radius), 0)
            hits += dx * dx + dy * dy <= radius * radius
    return hits / 64


page = '<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 0; background: #fff; } div { position: absolute; }</style>'
for index, (width, height, radius, x, y, spread, color, alpha, ground) in enumerate(CASES):
    page += '<div style="left: %dpx; top: %dpx; width: %dpx; height: %dpx; border-radius: %dpx; box-shadow: %dpx %dpx 0 %dpx rgba(%d, %d, %d, %g); background: %s"></div>' % (
        (index % 4 * CELL + MARGIN, index // 4 * CELL + MARGIN, width, height, radius, x, y, spread) + color + (alpha, 'rgb(%d, %d, %d)' % ground if ground else 'none'))
with open(work + '/page.html', 'w', encoding='utf-8') as file:
    file.write(page)


def look(path):
    """How far each case's pixels are from the shares of its curves: the worst, and the mean over the pixels a curve cuts."""
    with open(path, 'rb') as file:
        data = file.read().split(b'\n', 3)
    across_page = int(data[1].split()[0])
    wrong = 0
    for index, (width, height, radius, x, y, spread, color, alpha, ground) in enumerate(CASES):
        worst = total = count = 0
        for row in range(-MARGIN, CELL - MARGIN):
            for column in range(-MARGIN, CELL - MARGIN):
                moved = share(column, row, x - spread, y - spread, width + x + spread, height + y + spread, radius + spread)
                box = share(column, row, 0, 0, width, height, radius)
                shown = moved if ground else max(moved - box, 0)
                want = []
                for channel in range(3):
                    under = 255 + (color[channel] - 255) * shown * alpha
                    want.append(under + (ground[channel] - under) * box if ground else under)
                at = 3 * ((index // 4 * CELL + MARGIN + row) * across_page + index % 4 * CELL + MARGIN + column)
                far = max(abs(data[3][at + channel] - want[channel]) for channel in range(3))
                worst = max(worst, far)
                if 0 < moved < 1 or 0 < box < 1:
                    total += far
                    count += 1
        if os.environ.get('SHOW'):
            print(index, 'worst %d mean %.1f of %d' % (worst, total / count, count))
        if worst > WORST or total / count > MEAN:
            print('WRONG', os.path.basename(path), 'case', index, 'worst %d mean %.1f of %d' % (worst, total / count, count))
            wrong = 1
    return wrong


# What the formula of a curve's share may be off the area by.
WORST = 60
MEAN = 8
wrong = 0
environment = dict(os.environ, XDG_DATA_HOME=work + '/home', XDG_CONFIG_HOME=work + '/home', XDG_CACHE_HOME=work + '/home')
size = ['--width=480', '--height=240']
subprocess.run([browser, '--render', '--output=' + work + '/cpu.ppm', '--font=' + fonts + '/mahora/Mahora-Regular.ttf'] + size + [work + '/page.html'],
               timeout=60, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=environment)
wrong |= look(work + '/cpu.ppm')

# The GPU renderer, without the machine's own GPU.
icd = '/usr/share/vulkan/icd.d/lvp_icd.json'
if os.path.exists(icd):
    environment.update(VK_ICD_FILENAMES=icd, VK_DRIVER_FILES=icd)
    subprocess.run([browser, '--render-gpu', '--output=' + work + '/gpu.ppm', '--font=' + fonts + '/mahora/Mahora-Regular.ttf'] + size + [work + '/page.html'],
                   timeout=100, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, env=environment)
    wrong |= look(work + '/gpu.ppm')
    with open(work + '/cpu.ppm', 'rb') as first, open(work + '/gpu.ppm', 'rb') as second:
        far = max(abs(a - b) for a, b in zip(first.read()[15:], second.read()[15:]))
    if far > 2:
        print('WRONG the renderers differ by', far)
        wrong = 1
sys.exit(wrong)
PY
if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
