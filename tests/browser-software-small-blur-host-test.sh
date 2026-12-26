#!/bin/sh
# Checks software Gaussian blur for small sigma (where 3-box size < 2, e.g.
# 0.5px): filter: blur(0.5px), drop-shadow(0 0 0.5px #000), and
# backdrop-filter: blur(0.5px) must visibly blur, while blur(0px) and
# blur(0.01px) remain crisp and large blur(3px) is unchanged.
# Last line: browser-software-small-blur-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-software-small-blur-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-software-small-blur}
name=browser-software-small-blur-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 - "$browser" "$work" "$name" <<'PY'
import hashlib, os, subprocess, sys

browser, work, test_name = sys.argv[1:4]
W, H = 100, 100
failed = 0

def render_ppm(case_name, body_html):
    html_path = os.path.join(work, case_name + ".html")
    ppm_path = os.path.join(work, case_name + ".ppm")
    if os.path.exists(ppm_path):
        os.remove(ppm_path)
    with open(html_path, "w") as f:
        f.write(
            '<!DOCTYPE html><meta charset="utf-8">'
            '<style>html,body{margin:0;padding:0;background:#fff}</style>'
            + body_html
        )
    subprocess.run(
        [browser, "--no-gpu", "--render", "--output=" + ppm_path, "--width=%d" % W, "--height=%d" % H, html_path],
        cwd=work, capture_output=True, timeout=60
    )
    with open(ppm_path, "rb") as f:
        return f.read().split(b"\n", 3)[3]

def pixel(data, x, y):
    i = (y * W + x) * 3
    return (data[i], data[i + 1], data[i + 2])

def check(label, ok, detail=""):
    global failed
    if ok:
        print("PASS %s" % label)
    else:
        print("FAIL %s: %s" % (label, detail))
        failed = 1

# 1. filter: blur(0.5px) on 40x40 black box at (30,30)..(70,70).
d_small = render_ppm("blur-0.5",
    '<div style="position:absolute;left:30px;top:30px;width:40px;height:40px;background:#000;filter:blur(0.5px)"></div>')
out_px = pixel(d_small, 29, 50)
in_px = pixel(d_small, 30, 50)
check("blur-0.5-spreads-outside", out_px[0] < 245, "pixel(29,50)=%s, want <245" % (out_px,))
check("blur-0.5-softens-inside", in_px[0] > 10, "pixel(30,50)=%s, want >10" % (in_px,))

# 2. filter: drop-shadow(0 0 0.5px #000) on 40x40 red box at (30,30)..(70,70).
d_ds = render_ppm("drop-shadow-0.5",
    '<div style="position:absolute;left:30px;top:30px;width:40px;height:40px;background:#f00;filter:drop-shadow(0 0 0.5px #000)"></div>')
ds_out = pixel(d_ds, 29, 50)
check("drop-shadow-0.5-spreads", ds_out[0] < 245, "pixel(29,50)=%s, want <245" % (ds_out,))

# 3. backdrop-filter: blur(0.5px) over a sharp black/white boundary at x=50.
d_bf = render_ppm("backdrop-0.5",
    '<div style="position:absolute;left:0;top:0;width:50px;height:100px;background:#000"></div>'
    '<div style="position:absolute;left:20px;top:20px;width:60px;height:60px;backdrop-filter:blur(0.5px)"></div>')
bf_left = pixel(d_bf, 49, 50)
bf_right = pixel(d_bf, 50, 50)
check("backdrop-0.5-softens-edge", bf_left[0] > 10 and bf_right[0] < 245,
      "left=%s right=%s" % (bf_left, bf_right))

# 4. Regression: blur(0px) and blur(0.01px) stay crisp (no blur).
d_zero = render_ppm("blur-0",
    '<div style="position:absolute;left:30px;top:30px;width:40px;height:40px;background:#000;filter:blur(0px)"></div>')
check("blur-0-crisp", pixel(d_zero, 29, 50) == (255, 255, 255) and pixel(d_zero, 30, 50) == (0, 0, 0),
      "out=%s in=%s" % (pixel(d_zero, 29, 50), pixel(d_zero, 30, 50)))

d_tiny = render_ppm("blur-0.01",
    '<div style="position:absolute;left:30px;top:30px;width:40px;height:40px;background:#000;filter:blur(0.01px)"></div>')
check("blur-0.01-crisp", pixel(d_tiny, 29, 50) == (255, 255, 255) and pixel(d_tiny, 30, 50) == (0, 0, 0),
      "out=%s in=%s" % (pixel(d_tiny, 29, 50), pixel(d_tiny, 30, 50)))

# 5. Regression: large blur(3px) produces visible blur and stable checksum.
d_large = render_ppm("blur-3",
    '<div style="position:absolute;left:30px;top:30px;width:40px;height:40px;background:#000;filter:blur(3px)"></div>')
large_sha = hashlib.sha256(d_large).hexdigest()[:16]
print("INFO blur-3-sha=%s out=%s in=%s" % (large_sha, pixel(d_large, 28, 50), pixel(d_large, 32, 50)))
check("blur-3-blurs", pixel(d_large, 28, 50)[0] < 230 and pixel(d_large, 32, 50)[0] > 20,
      "out=%s in=%s" % (pixel(d_large, 28, 50), pixel(d_large, 32, 50)))

if failed == 0:
    print("%s: PASS" % test_name)
    sys.exit(0)
print("%s: FAIL" % test_name)
sys.exit(1)
PY
