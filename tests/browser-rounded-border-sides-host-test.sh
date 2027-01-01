#!/bin/sh
# Checks a border with rounded corners whose sides differ in width or color:
# each pixel its curves cross takes the color by the share they cover, the
# sides meet on the line from the outer to the inner corner, and a side
# without a width tapers off in the corner, in the CPU renderer and, where
# Mesa's software Vulkan (lavapipe) is, in the GPU renderer alike.
# Last line: browser-rounded-border-sides-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-rounded-border-sides-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-rounded-border-sides}
name=browser-rounded-border-sides-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/home" || exit 1

/usr/bin/python3 -I - "$work" "$browser" "$root/userland/desktop/fonts" <<'PY'
import os
import subprocess
import sys

work, browser, fonts = sys.argv[1:4]
WHITE = (255, 255, 255)

RED, GREEN, BLUE, GOLD, NONE = (200, 0, 0), (0, 160, 0), (0, 0, 200), (200, 130, 0), None

# The border box (width, height), its radius, the sides' widths and their colors (top, right, bottom, left; None: transparent).
CASES = [
    (80, 56, 16, (2, 8, 2, 8), (GREEN, GREEN, GREEN, GREEN)), (80, 56, 14, (0, 0, 4, 0), (BLUE, BLUE, BLUE, BLUE)),
    (80, 56, 14, (5, 0, 0, 5), (BLUE, BLUE, BLUE, BLUE)), (80, 56, 18, (6, 6, 6, 6), (RED, GREEN, BLUE, GOLD)),
    (56, 56, 28, (4, 4, 4, 4), (BLUE, NONE, NONE, NONE)), (56, 56, 28, (4, 4, 4, 4), (BLUE, GOLD, GOLD, GOLD)),
    (80, 56, 24, (0, 10, 20, 4), (RED, GREEN, BLUE, GOLD)), (80, 56, 28, (28, 40, 28, 40), (RED, GREEN, BLUE, GOLD)),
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


page = '<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 0; background: #fff; } div { position: absolute; box-sizing: border-box; border: 0 solid; }</style>'
for index, (width, height, radius, widths, colors) in enumerate(CASES):
    page += '<div style="left: %dpx; top: %dpx; width: %dpx; height: %dpx; border-radius: %dpx; border-width: %s; border-color: %s"></div>' % (
        index % 4 * CELL + MARGIN, index // 4 * CELL + MARGIN, width, height, radius, ' '.join('%dpx' % side for side in widths),
        ' '.join('rgb(%d, %d, %d)' % color if color else 'transparent' for color in colors))
with open(work + '/page.html', 'w', encoding='utf-8') as file:
    file.write(page)


def hole_share(x, y, width, height, radius, widths):
    """The share of a pixel the padding box covers, each corner's radii the border box's less the sides' widths."""
    hits = 0
    for j in range(8):
        for i in range(8):
            px = x + (i + 0.5) / 8
            py = y + (j + 0.5) / 8
            if not (widths[3] <= px < width - widths[1] and widths[0] <= py < height - widths[2]):
                continue
            left = px < width / 2
            top = py < height / 2
            across = radius - widths[3 if left else 1]
            down = radius - widths[0 if top else 2]
            if across > 0 and down > 0:
                dx = max(radius - px if left else px - (width - radius), 0) / across
                dy = max(radius - py if top else py - (height - radius), 0) / down
                if dx * dx + dy * dy > 1:
                    continue
            hits += 1
    return hits / 64


def sides_at(x, y, width, height, widths):
    """The side a pixel belongs to, of the left, the right and the one across its half of the box: the one whose width it is the smallest part in of; None near a line where two meet."""
    depths = (y + 0.5, width - x - 0.5, height - y - 0.5, x + 0.5)
    sides = (0, 1, 3) if y < height / 2 else (1, 2, 3)
    parts = sorted((depths[side] / widths[side], side) for side in sides if widths[side] > 0)
    if not parts:
        return 0
    if len(parts) > 1 and abs(parts[0][0] - parts[1][0]) * min(widths[parts[0][1]], widths[parts[1][1]]) < 2:
        return None
    return parts[0][1]


def look(path):
    """How far each case's pixels are from the shares of its curves: the worst, and the mean over the pixels a curve cuts."""
    with open(path, 'rb') as file:
        data = file.read().split(b'\n', 3)
    across_page = int(data[1].split()[0])
    wrong = 0
    for index, (width, height, radius, widths, colors) in enumerate(CASES):
        worst = total = count = 0
        for row in range(height):
            for column in range(width):
                outer = share(column, row, 0, 0, width, height, radius)
                inner = hole_share(column, row, width, height, radius, widths)
                ring = max(outer - inner, 0)
                side = sides_at(column, row, width, height, widths)
                if side is None and len(set(colors)) > 1:
                    continue
                color = colors[side or 0]
                if color is None:
                    color = WHITE
                at = 3 * ((index // 4 * CELL + MARGIN + row) * across_page + index % 4 * CELL + MARGIN + column)
                far = max(abs(data[3][at + channel] - (255 + (color[channel] - 255) * ring)) for channel in range(3))
                worst = max(worst, far)
                if 0 < outer < 1 or 0 < inner < 1:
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
