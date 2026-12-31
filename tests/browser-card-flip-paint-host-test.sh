#!/bin/sh
# Checks that a card turned over shows its back once its transition is done:
# the two faces hide their backs, and the card that holds them keeps their
# depth, so the middle of the card has the color of the back.
# Last line: browser-card-flip-paint-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-card-flip-paint-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-card-flip-paint}
name=browser-card-flip-paint-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>body { margin: 0; background: white } .s { position: relative; width: 200px; height: 100px; perspective: 600px }
.c { width: 100%; height: 100%; position: relative; transform-style: preserve-3d; transition: transform .4s }
.f { position: absolute; inset: 0; backface-visibility: hidden; background: red }
.b { transform: rotateY(180deg); background: lime }</style>
<div class="s"><div class="c" id="c"><div class="f"></div><div class="f b"></div></div></div>
<script>onload = function () { requestAnimationFrame(function () { document.getElementById("c").style.transform = "rotateY(180deg)"; }); };</script>
HTML

# The card's middle pixel after the turn.
timeout 30 "$browser" --run --settle-ms=1000 --output="$work/out.ppm" "file://$work/page.html" > "$work/log" 2>&1
/usr/bin/python3 -I - "$work/out.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
head = data.split(None, 4)
width, pixels = int(head[1]), data[len(data) - int(head[1]) * int(head[2]) * 3:]
at = (50 * width + 100) * 3
color = tuple(pixels[at:at + 3])
if color != (0, 255, 0):
    print('WRONG', color)
    sys.exit(1)
PY
if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
