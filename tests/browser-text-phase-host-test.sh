#!/bin/sh
# The glyphs of a line are placed on quarters of a pixel, unless BROWSER_TEXT_PHASE is 0: the same letter a quarter of a
# pixel further right paints its darkness a quarter further right.  With it 0 glyphs stand on whole pixels, and a page
# whose pens are on whole pixels is painted the same either way.
# Last line: browser-text-phase-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-phase-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-text-phase}
name=browser-text-phase-host-test
mkdir -p "$work" || exit 1
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

/usr/bin/python3 -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
WIDTH, HEIGHT = 120, 200
LEFTS = (10, 10.25, 10.5, 10.75, 11)
failed = 0


def check(name, good, got=''):
    global failed
    print('%s %s %s' % ('PASS' if good else 'FAIL', name, got))
    failed += not good


def draw(page, phase):
    environment = dict(os.environ)
    environment.pop('BROWSER_TEXT_PHASE', None)
    if phase is not None:
        environment['BROWSER_TEXT_PHASE'] = phase
    picture = '%s.%s.ppm' % (page, phase)
    subprocess.run([browser, '--run', '--settle-ms=200', '--width=%d' % WIDTH, '--height=%d' % HEIGHT, '--output=' + picture, page],
                   timeout=60, capture_output=True, env=environment)
    return open(picture, 'rb').read()[-WIDTH * HEIGHT * 3:]


def place(name, boxes):
    page = '%s/%s.html' % (work, name)
    with open(page, 'w') as out:
        out.write('<!doctype html><meta charset=utf-8><body style="margin:0;font:16px sans-serif;color:#000;background:#fff">')
        for left, top, text in boxes:
            out.write('<div style="position:absolute;left:%spx;top:%dpx">%s</div>' % (left, top, text))
    return page


def darkness(pixels, row):
    top = 30 * row
    return [[255 - pixels[(y * WIDTH + x) * 3] for x in range(40)] for y in range(top, top + 30)]


def centroid(columns):
    total = sum(map(sum, columns))
    return sum(value * (x + 0.5) for line in columns for x, value in enumerate(line)) / total if total else -1.0


letters = place('letters', [(left, 30 * row, 'l') for row, left in enumerate(LEFTS)])
on = draw(letters, '1')
rows = [darkness(on, row) for row in range(len(LEFTS))]
middles = [centroid(one) for one in rows]
steps = [middles[row + 1] - middles[row] for row in range(3)]
check('quarters', all(0.17 <= step <= 0.33 for step in steps), ['%.3f' % step for step in steps])
check('a whole pixel further', [line[1:] for line in rows[4]] == [line[:-1] for line in rows[0]], '%.3f' % (middles[4] - middles[0]))

off = draw(letters, '0')
unset = draw(letters, None)
check('unset is on', unset == on)
ends = [centroid(darkness(off, row)) for row in range(len(LEFTS))]
check('off on whole pixels', all(abs(end - ends[0] - round(end - ends[0])) < 0.01 for end in ends), ['%.3f' % (end - ends[0]) for end in ends])

whole = place('whole', [(10 + 20 * column, 30 * row + 3, one) for row, text in enumerate(('alWj', 'e.g.'))
                        for column, one in enumerate(text)])
check('whole pixels', draw(whole, '1') == draw(whole, '0'))
sys.exit(failed != 0)
PY
if [ $? -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; exit 1; fi
