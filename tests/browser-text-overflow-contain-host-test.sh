#!/bin/sh
# Checks text-overflow: ellipsis with paint containment (contain: paint,
# contain: strict, content-visibility: auto), while preserving overflow: visible,
# contain: layout, and text-overflow: clip.
# Last line: browser-text-overflow-contain-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-text-overflow-contain-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-text-overflow-contain}
name=browser-text-overflow-contain-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 - "$browser" "$work" "$name" <<'PY'
import os, subprocess, sys

browser, work, test_name = sys.argv[1:4]
W, H = 200, 50
failed = 0

def render_ppm(case_name, extra_css):
    html_path = os.path.join(work, case_name + ".html")
    ppm_path = os.path.join(work, case_name + ".ppm")
    if os.path.exists(ppm_path):
        os.remove(ppm_path)
    with open(html_path, "w") as f:
        f.write(
            '<!DOCTYPE html><meta charset="utf-8">'
            '<style>'
            'html,body{margin:0;padding:0;background:#fff;color:#000}'
            '#box{width:80px;height:30px;font:16px/30px sans-serif;white-space:nowrap;'
            + extra_css + '}'
            '</style>'
            '<div id="box">WWWWWWWWWWWWWWWW</div>'
        )
    subprocess.run(
        [browser, "--render", "--output=" + ppm_path, "--width=%d" % W, "--height=%d" % H, html_path],
        cwd=work, capture_output=True, timeout=60
    )
    with open(ppm_path, "rb") as f:
        return f.read().split(b"\n", 3)[3]

def check(label, ok, detail=""):
    global failed
    if ok:
        print("PASS %s" % label)
    else:
        print("FAIL %s: %s" % (label, detail))
        failed = 1

ref_ellipsis = render_ppm("ref-ellipsis", "overflow:hidden;text-overflow:ellipsis")
ref_clip = render_ppm("ref-clip", "overflow:hidden;text-overflow:clip")
ref_visible = render_ppm("ref-visible", "overflow:visible;text-overflow:clip")

check("ref-differs", ref_ellipsis != ref_clip, "ellipsis ref and clip ref must differ")

# 1. contain: paint + text-overflow: ellipsis must render the ellipsis.
d_paint = render_ppm("contain-paint-ellipsis", "contain:paint;text-overflow:ellipsis")
check("contain-paint-ellipsis", d_paint == ref_ellipsis, "did not match overflow:hidden ellipsis ref")

# 2. contain: strict + text-overflow: ellipsis must render the ellipsis.
d_strict = render_ppm("contain-strict-ellipsis", "contain:strict;text-overflow:ellipsis")
check("contain-strict-ellipsis", d_strict == ref_ellipsis, "did not match overflow:hidden ellipsis ref")

# 3. content-visibility: auto + text-overflow: ellipsis must render the ellipsis.
d_cv = render_ppm("cv-auto-ellipsis", "content-visibility:auto;text-overflow:ellipsis")
check("cv-auto-ellipsis", d_cv == ref_ellipsis, "did not match overflow:hidden ellipsis ref")

# 4. Regression: overflow: visible alone does not render an ellipsis.
d_vis = render_ppm("overflow-visible-ellipsis", "overflow:visible;text-overflow:ellipsis")
check("overflow-visible-no-ellipsis", d_vis == ref_visible, "overflow:visible changed")

# 5. Regression: contain: layout alone does not clip or render an ellipsis.
d_layout = render_ppm("contain-layout-ellipsis", "contain:layout;text-overflow:ellipsis")
check("contain-layout-no-ellipsis", d_layout == ref_visible, "contain:layout changed")

# 6. Regression: contain: paint + text-overflow: clip does not render an ellipsis.
d_paint_clip = render_ppm("contain-paint-clip", "contain:paint;text-overflow:clip")
check("contain-paint-clip", d_paint_clip == ref_clip, "contain:paint clip did not match clip ref")

if failed == 0:
    print("%s: PASS" % test_name)
    sys.exit(0)
print("%s: FAIL" % test_name)
sys.exit(1)
PY
