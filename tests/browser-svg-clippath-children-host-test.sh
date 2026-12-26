#!/bin/sh
# Checks SVG <clipPath> valid children per CSS Masking 1: basic shapes, <text>,
# and <use> directly referencing them clip; <g> and <use> referencing <g> (or
# another <use>) are ignored; <mask> containing <g> still works.
# Last line: browser-svg-clippath-children-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-clippath-children-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-clippath-children}
name=browser-svg-clippath-children-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 - "$browser" "$work" "$name" <<'PY'
import os, subprocess, sys

browser, work, test_name = sys.argv[1:4]
W, H = 100, 100
failed = 0

def render_ppm(case_name, svg_body):
    html_path = os.path.join(work, case_name + ".html")
    ppm_path = os.path.join(work, case_name + ".ppm")
    if os.path.exists(ppm_path):
        os.remove(ppm_path)
    with open(html_path, "w") as f:
        f.write(
            '<!DOCTYPE html><meta charset="utf-8">'
            '<style>html,body{margin:0;padding:0;background:#fff}svg{display:block}</style>'
            '<svg width="100" height="100" xmlns="http://www.w3.org/2000/svg">'
            + svg_body + '</svg>'
        )
    subprocess.run(
        [browser, "--render", "--output=" + ppm_path, "--width=%d" % W, "--height=%d" % H, html_path],
        cwd=work, capture_output=True, timeout=60
    )
    with open(ppm_path, "rb") as f:
        return f.read().split(b"\n", 3)[3]

def pixel(data, x, y):
    i = (y * W + x) * 3
    return (data[i], data[i + 1], data[i + 2])

def is_red(rgb):
    return rgb[0] > 200 and rgb[1] < 50 and rgb[2] < 50

def count_red(data):
    n = 0
    for i in range(0, len(data), 3):
        if data[i] > 200 and data[i + 1] < 50 and data[i + 2] < 50:
            n += 1
    return n

def check(label, ok, detail=""):
    global failed
    if ok:
        print("PASS %s" % label)
    else:
        print("FAIL %s: %s" % (label, detail))
        failed = 1

# 1. <clipPath> with <g> must be ignored (0 red pixels).
d = render_ppm("clip-g",
    '<defs><clipPath id="cp"><g><rect width="100" height="100"/></g></clipPath></defs>'
    '<rect width="100" height="100" fill="red" clip-path="url(#cp)"/>')
r = count_red(d)
check("clip-g-ignored", r == 0, "red_pixels=%d, want 0" % r)

# 2. <clipPath> with <use> referencing <g> must be ignored (0 red pixels).
d = render_ppm("clip-use-g",
    '<defs><g id="grp"><rect width="100" height="100"/></g>'
    '<clipPath id="cp"><use href="#grp"/></clipPath></defs>'
    '<rect width="100" height="100" fill="red" clip-path="url(#cp)"/>')
r = count_red(d)
check("clip-use-g-ignored", r == 0, "red_pixels=%d, want 0" % r)

# 3. <clipPath> with <use> referencing another <use> (indirect) must be ignored.
d = render_ppm("clip-use-use",
    '<defs><rect id="r1" width="100" height="100"/><use id="u1" href="#r1"/>'
    '<clipPath id="cp"><use href="#u1"/></clipPath></defs>'
    '<rect width="100" height="100" fill="red" clip-path="url(#cp)"/>')
r = count_red(d)
check("clip-use-use-ignored", r == 0, "red_pixels=%d, want 0" % r)

# 4. Regression: direct shape <rect> inside <clipPath> clips to 50x50.
d = render_ppm("clip-rect",
    '<defs><clipPath id="cp"><rect x="0" y="0" width="50" height="50"/></clipPath></defs>'
    '<rect width="100" height="100" fill="red" clip-path="url(#cp)"/>')
check("clip-rect-in", is_red(pixel(d, 25, 25)), "got %s" % (pixel(d, 25, 25),))
check("clip-rect-out", not is_red(pixel(d, 75, 75)), "got %s" % (pixel(d, 75, 75),))

# 5. Regression: <use> directly referencing <rect> inside <clipPath> clips to 50x50.
d = render_ppm("clip-use-rect",
    '<defs><rect id="r1" x="0" y="0" width="50" height="50"/>'
    '<clipPath id="cp"><use href="#r1"/></clipPath></defs>'
    '<rect width="100" height="100" fill="red" clip-path="url(#cp)"/>')
check("clip-use-rect-in", is_red(pixel(d, 25, 25)), "got %s" % (pixel(d, 25, 25),))
check("clip-use-rect-out", not is_red(pixel(d, 75, 75)), "got %s" % (pixel(d, 75, 75),))

# 6. Regression: <text> directly inside <clipPath> clips (draws red glyphs).
d = render_ppm("clip-text",
    '<defs><clipPath id="cp"><text x="10" y="70" font-size="60">H</text></clipPath></defs>'
    '<rect width="100" height="100" fill="red" clip-path="url(#cp)"/>')
r = count_red(d)
check("clip-text-draws", r > 50, "red_pixels=%d" % r)

# 7. Regression: <use> directly referencing <text> inside <clipPath> clips.
d = render_ppm("clip-use-text",
    '<defs><text id="t1" x="10" y="70" font-size="60">H</text>'
    '<clipPath id="cp"><use href="#t1"/></clipPath></defs>'
    '<rect width="100" height="100" fill="red" clip-path="url(#cp)"/>')
r = count_red(d)
check("clip-use-text-draws", r > 50, "red_pixels=%d" % r)

# 8. Regression: <mask> containing <g> still works.
d = render_ppm("mask-g",
    '<defs><mask id="m"><g><rect x="0" y="0" width="50" height="50" fill="white"/></g></mask></defs>'
    '<rect width="100" height="100" fill="red" mask="url(#m)"/>')
check("mask-g-in", is_red(pixel(d, 25, 25)), "got %s" % (pixel(d, 25, 25),))
check("mask-g-out", not is_red(pixel(d, 75, 75)), "got %s" % (pixel(d, 75, 75),))

if failed == 0:
    print("%s: PASS" % test_name)
    sys.exit(0)
print("%s: FAIL" % test_name)
sys.exit(1)
PY
