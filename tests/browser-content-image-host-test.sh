#!/bin/sh
# Checks an element whose content is a picture (content: url()) on the Linux
# host: its box has the picture's size and none of its children, it paints the
# part of a sprite its place shows, and a control keeps what it is.
# Last line: browser-content-image-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-content-image-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-content-image}
name=browser-content-image-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# A sprite of three squares: red, green and blue.
cat > "$work/sprite.svg" <<'SVG'
<svg xmlns="http://www.w3.org/2000/svg" width="60" height="20" viewBox="0 0 60 20"><path fill="#c00" d="M0 0h20v20H0z"/><path fill="#0a0" d="M20 0h20v20H20z"/><path fill="#00c" d="M40 0h20v20H40z"/></svg>
SVG

# The boxes' sizes.
cat > "$work/size.html" <<'HTML'
<!DOCTYPE html><style>:root{--p:url(sprite.svg)} div,span,p,img,button{display:inline-block;margin:0}</style>
<div id=url style="content:url(sprite.svg)">a<b>b</b></div>
<div id=var style="content:var(--p)">a</div>
<div id=alt style="content:url(sprite.svg) / 'text'">a</div>
<div id=wide style="content:url(sprite.svg);width:120px">a</div>
<div id=missing style="content:url(missing.svg)">a</div>
<div id=out style="content:url(sprite.svg);position:absolute">a</div>
<script>
onload = function () {
	var url = document.getElementById('url'), b = url.firstElementChild, i, e, r, ids = ['url', 'var', 'alt', 'wide', 'missing', 'out'];
	function show(id) { r = document.getElementById(id).getBoundingClientRect(); console.log(id + ' ' + r.width + 'x' + r.height); }
	for (i = 0; i < ids.length; i++) show(ids[i]);
	console.log('child ' + b.getBoundingClientRect().width);
	url.style.content = 'normal';
	console.log('normal child ' + (b.getBoundingClientRect().width > 0));
	url.style.content = 'url(sprite.svg)';
	show('url');
	e = document.createElement('button'); e.textContent = 'a'; document.body.appendChild(e);
	r = e.getBoundingClientRect().width; e.style.content = 'url(sprite.svg)';
	console.log('button kept ' + (e.getBoundingClientRect().width === r));
};
</script>
HTML
cat > "$work/size.want" <<'TEXT'
url 60x20
var 60x20
alt 60x20
wide 120x40
missing 0x0
out 60x20
child 0
normal child true
url 60x20
button kept true
TEXT
timeout 60 "$browser" --run "$work/size.html" 2>&1 | sed 's/^console: //' | sed '/^$/d' > "$work/size.out"
if diff "$work/size.want" "$work/size.out"; then echo "PASS size"; else echo "FAIL size"; status=1; fi

# What is painted: the middle square alone, in a box that hides the rest.
cat > "$work/paint.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0;background:#fff} .i{position:relative;width:20px;height:20px;overflow:hidden}
.i div{position:absolute;left:-20px;top:0;width:60px;height:20px;content:url(sprite.svg)}</style><div class=i><div>&nbsp;</div></div>
HTML
timeout 60 "$browser" --render --output="$work/paint.ppm" --width=100 --height=40 "$work/paint.html" || status=1
if /usr/bin/python3 -I - "$work/paint.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
pixels = data[len(data) - 100 * 40 * 3:]
at = lambda x, y: tuple(pixels[(y * 100 + x) * 3:(y * 100 + x) * 3 + 3])
sys.exit(0 if at(10, 10) == (0, 170, 0) and at(30, 10) == (255, 255, 255) else 1)
PY
then echo "PASS paint"; else echo "FAIL paint"; status=1; fi

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
