#!/bin/sh
# Checks SVG clip-rule presentation attribute and inline style per CSS Masking 1
# section 6.2: clip-rule governs <clipPath> geometry (initial nonzero, inherited
# from <clipPath> and <use>), fill-rule is ignored inside <clipPath>, and
# clip-rule has no effect on normal shapes or inside <mask>.
# Last line: browser-svg-clip-rule-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-clip-rule-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-svg-clip-rule}
name=browser-svg-clip-rule-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 - "$browser" "$work" "$name" <<'PY'
import os, subprocess, sys

browser, work, test_name = sys.argv[1:4]
W, H = 100, 100
failed = 0

# Two concentric clockwise squares: outer 0..100, inner 25..75.
# Winding at (10,10) = 1 (inside under both nonzero and evenodd).
# Winding at (50,50) = 2 (inside under nonzero, hole under evenodd).
RING_D = "M0,0 L100,0 L100,100 L0,100 Z M25,25 L75,25 L75,75 L25,75 Z"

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

def is_white(rgb):
    return rgb[0] > 240 and rgb[1] > 240 and rgb[2] > 240

def check(label, ok, detail=""):
    global failed
    if ok:
        print("PASS %s" % label)
    else:
        print("FAIL %s: %s" % (label, detail))
        failed = 1

# 1. clip-rule="evenodd" on shape inside <clipPath> punches a hole in the center.
d = render_ppm("clip-evenodd",
    '<defs><clipPath id="cp"><path clip-rule="evenodd" d="' + RING_D + '"/></clipPath></defs>'
    '<rect width="100" height="100" fill="red" clip-path="url(#cp)"/>')
check("clip-evenodd-edge", is_red(pixel(d, 10, 10)), "got %s" % (pixel(d, 10, 10),))
check("clip-evenodd-hole", is_white(pixel(d, 50, 50)), "got %s" % (pixel(d, 50, 50),))

# 2. fill-rule="evenodd" inside <clipPath> is ignored (clip-rule defaults to nonzero).
d = render_ppm("clip-fill-rule-ignored",
    '<defs><clipPath id="cp"><path fill-rule="evenodd" d="' + RING_D + '"/></clipPath></defs>'
    '<rect width="100" height="100" fill="red" clip-path="url(#cp)"/>')
check("clip-fill-rule-ignored", is_red(pixel(d, 50, 50)), "got %s" % (pixel(d, 50, 50),))

# 3. clip-rule="evenodd" on <clipPath> is inherited by its child shape.
d = render_ppm("clip-inherit-clippath",
    '<defs><clipPath id="cp" clip-rule="evenodd"><path d="' + RING_D + '"/></clipPath></defs>'
    '<rect width="100" height="100" fill="red" clip-path="url(#cp)"/>')
check("clip-inherit-clippath", is_white(pixel(d, 50, 50)), "got %s" % (pixel(d, 50, 50),))

# 4. clip-rule="evenodd" on <use> inside <clipPath> is inherited by referenced shape.
d = render_ppm("clip-inherit-use",
    '<defs><path id="p" d="' + RING_D + '"/>'
    '<clipPath id="cp"><use clip-rule="evenodd" href="#p"/></clipPath></defs>'
    '<rect width="100" height="100" fill="red" clip-path="url(#cp)"/>')
check("clip-inherit-use", is_white(pixel(d, 50, 50)), "got %s" % (pixel(d, 50, 50),))

# 5. Child clip-rule="nonzero" overrides inherited clip-rule="evenodd".
d = render_ppm("clip-override-nonzero",
    '<defs><clipPath id="cp" clip-rule="evenodd"><path clip-rule="nonzero" d="' + RING_D + '"/></clipPath></defs>'
    '<rect width="100" height="100" fill="red" clip-path="url(#cp)"/>')
check("clip-override-nonzero", is_red(pixel(d, 50, 50)), "got %s" % (pixel(d, 50, 50),))

# 6. Regression: normal shape ignores clip-rule="evenodd" (uses fill-rule=nonzero).
d = render_ppm("normal-ignores-clip-rule",
    '<path clip-rule="evenodd" fill="red" d="' + RING_D + '"/>')
check("normal-ignores-clip-rule", is_red(pixel(d, 50, 50)), "got %s" % (pixel(d, 50, 50),))

# 7. Regression: <mask> ignores clip-rule="evenodd" and still honors fill-rule="evenodd".
d = render_ppm("mask-ignores-clip-rule",
    '<defs><mask id="m"><path clip-rule="evenodd" fill="white" d="' + RING_D + '"/></mask></defs>'
    '<rect width="100" height="100" fill="red" mask="url(#m)"/>')
check("mask-ignores-clip-rule", is_red(pixel(d, 50, 50)), "got %s" % (pixel(d, 50, 50),))

d = render_ppm("mask-honors-fill-rule",
    '<defs><mask id="m"><path fill-rule="evenodd" fill="white" d="' + RING_D + '"/></mask></defs>'
    '<rect width="100" height="100" fill="red" mask="url(#m)"/>')
check("mask-honors-fill-rule", is_white(pixel(d, 50, 50)), "got %s" % (pixel(d, 50, 50),))

if failed == 0:
    print("%s: PASS" % test_name)
    sys.exit(0)
print("%s: FAIL" % test_name)
sys.exit(1)
PY
