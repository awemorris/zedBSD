#!/bin/sh
# Checks that a border with rounded corners is smooth: each pixel its curves
# cross takes the color by the share they cover, in the CPU renderer and, where
# Mesa's software Vulkan (lavapipe) is, in the GPU renderer alike.
# Last line: browser-rounded-border-smooth-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-rounded-border-smooth-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-rounded-border-smooth}
name=browser-rounded-border-smooth-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/home" || exit 1

/usr/bin/python3 -I - "$work" "$browser" "$root/userland/desktop/fonts" <<'PY'
import math
import os
import subprocess
import sys

work, browser, fonts = sys.argv[1:4]
WHITE = (255, 255, 255)

# The border box (width, height), its radii (across, down), its border's width and color with its alpha, and the background color inside.
CASES = [
    (120, 40, 20, 20, 1, (0, 0, 0), 1.0, None), (120, 40, 20, 20, 2, (11, 87, 208), 1.0, None), (60, 60, 30, 30, 3, (200, 0, 0), 1.0, None),
    (120, 60, 8, 8, 1, (0, 0, 0), 1.0, None), (120, 60, 40, 20, 4, (0, 0, 0), 1.0, None), (100, 60, 12, 12, 1, (0, 0, 0), 0.4, None),
    (100, 60, 16, 16, 2, (0, 0, 0), 1.0, (0, 200, 0)), (60, 60, 6, 6, 10, (0, 0, 0), 1.0, None),
]
CELL = 140


def inside(x, y, width, height, across, down):
    """Whether a point is in a rounded rectangle at the origin."""
    if not (0 <= x < width and 0 <= y < height):
        return False
    if across <= 0 or down <= 0:
        return True
    dx = max(across - x, x - (width - across), 0) / across
    dy = max(down - y, y - (height - down), 0) / down
    return dx * dx + dy * dy <= 1


def share(x, y, width, height, across, down):
    """The share of a pixel a rounded rectangle covers, by 8 by 8 points."""
    return sum(inside(x + (i + 0.5) / 8, y + (j + 0.5) / 8, width, height, across, down) for i in range(8) for j in range(8)) / 64


page = '<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 0; background: #fff; } div { position: absolute; box-sizing: border-box; }</style>'
for index, (width, height, across, down, border, color, alpha, ground) in enumerate(CASES):
    page += '<div style="left: %dpx; top: %dpx; width: %dpx; height: %dpx; border: %dpx solid rgba(%d, %d, %d, %g); border-radius: %dpx / %dpx; background: %s"></div>' % (
        (index % 4 * CELL, index // 4 * CELL, width, height, border) + color + (alpha, across, down, 'rgb(%d, %d, %d)' % ground if ground else 'none'))
with open(work + '/page.html', 'w', encoding='utf-8') as file:
    file.write(page)


def look(path):
    """How far each case's pixels are from the shares of its curves: the worst, the mean over the cut pixels, and how many there are."""
    with open(path, 'rb') as file:
        data = file.read().split(b'\n', 3)
    across_page = int(data[1].split()[0])
    wrong = 0
    for index, (width, height, across, down, border, color, alpha, ground) in enumerate(CASES):
        worst = total = count = 0
        for y in range(height):
            for x in range(width):
                outer = share(x, y, width, height, across, down)
                inner = share(x - border, y - border, width - 2 * border, height - 2 * border, across - border, down - border)
                ring = max(outer - inner, 0)
                if ring in (0, 1) and outer in (0, 1):
                    continue
                want = []
                for channel in range(3):
                    under = WHITE[channel] + (ground[channel] - WHITE[channel]) * outer if ground else 255
                    want.append(under + (color[channel] - under) * ring * alpha)
                at = 3 * ((index // 4 * CELL + y) * across_page + index % 4 * CELL + x)
                far = max(abs(data[3][at + channel] - want[channel]) for channel in range(3))
                worst = max(worst, far)
                total += far
                count += 1
        if os.environ.get('SHOW'):
            print(index, 'worst %d mean %.1f of %d' % (worst, total / count, count))
        if worst > 130 or total / count > 32:
            print('WRONG', os.path.basename(path), 'case', index, 'worst %d mean %.1f of %d' % (worst, total / count, count))
            wrong = 1
    return wrong


if browser.endswith('.ppm'):
    sys.exit(look(browser))
wrong = 0
environment = dict(os.environ, XDG_DATA_HOME=work + '/home', XDG_CONFIG_HOME=work + '/home', XDG_CACHE_HOME=work + '/home')
size = ['--width=560', '--height=280']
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
