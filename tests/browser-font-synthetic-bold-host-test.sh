#!/bin/sh
# Checks the bold drawn from a font without one (the Japanese glyphs): heavier than the regular glyphs, with edges no
# softer than theirs, and with no ink cut off at the glyph's box.
# Last line: browser-font-synthetic-bold-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-synthetic-bold-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-font-synthetic-bold-host-test
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-synthetic-bold.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>bold</title>
<style>body{margin:0;background:#fff;color:#000}p{position:absolute;margin:0;line-height:100px;white-space:nowrap}</style>
<script>
[13, 16, 20, 24, 32, 48, 72].forEach((size, row) => {
	document.write(`<p style="left:20px;top:${row * 100}px;font-size:${size}px">日計田囲</p>`);
	document.write(`<p style="left:420px;top:${row * 100}px;font-size:${size}px;font-weight:bold">日計田囲</p>`);
});
</script>
PAGE
timeout 60 "$browser" --render --settle-ms=300 --output="$work/page.ppm" --width=800 --height=700 "$work/page.html" > "$work/out" 2>&1
if /usr/bin/python3 -I - "$work/page.ppm" <<'PY'
import sys
from PIL import Image
image = Image.open(sys.argv[1]).convert('L')
failed = 0
for row, size in enumerate([13, 16, 20, 24, 32, 48, 72]):
    def read(left):
        part = image.crop((left, row * 100, left + 400, row * 100 + 100))
        data = part.tobytes()
        ink = sum(255 - v for v in data) / 255.0
        soft = sum(1 for v in data if 40 < v < 215)
        return ink, soft, part.point(lambda v: 255 if v < 128 else 0).getbbox()
    ink, soft, box = read(0)
    bold_ink, bold_soft, bold_box = read(400)
    # Heavier by a tenth at least; no more pixels between black and white than a quarter over the regular's; as large at least.
    good = ink > 0 and bold_ink > ink * 1.1 and bold_soft <= soft * 1.25
    good = good and bold_box is not None and bold_box[2] - bold_box[0] > box[2] - box[0] and bold_box[3] - bold_box[1] >= box[3] - box[1]
    print('%s %dpx: ink %.0f to %.0f, soft %d to %d, box %s to %s' % ('ok' if good else 'FAIL', size, ink, bold_ink, soft, bold_soft, box, bold_box))
    failed |= not good
sys.exit(failed)
PY
then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
